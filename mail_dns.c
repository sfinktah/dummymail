#include "mail_dns.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#define PACKET_LIMIT 16384
#define ALIAS_LIMIT 8
#define QUERY_LIMIT 128

/* Called once at startup. No NSS or blocking resolver calls in the fibers. */
int dns_server_init(struct dns_server *server, const char *host, const char *port)
{
    char line[512], address[78];
    if (!host) {
        FILE *file = fopen("/etc/resolv.conf", "r");
        if (!file)
            return -1;
        while (fgets(line, sizeof(line), file)) {
            if (sscanf(line, " nameserver %77s", address) == 1) {
                host = address;
                break;
            }
        }
        fclose(file);
    }
    if (!host || !port || !*port || strlen(port) > 5 ||
        port[strspn(port, "0123456789")] || atoi(port) < 1 || atoi(port) > 65535)
        return -1;
    const struct addrinfo hints = {
        .ai_family = AF_UNSPEC, .ai_socktype = SOCK_DGRAM,
        .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV
    };
    struct addrinfo *peer;
    if (getaddrinfo(host, port, &hints, &peer) != 0)
        return -1;
    server->length = peer->ai_addrlen;
    memcpy(&server->address, peer->ai_addr, peer->ai_addrlen);
    freeaddrinfo(peer);
    return 0;
}

int dns_begin(struct mail_dns *dns, const struct dns_server *server,
              const struct smtp_deadline *smtp, unsigned seconds)
{
    *dns = (struct mail_dns){.server = server, .smtp = smtp};
    return smtp_deadline_init(&dns->budget, seconds);
}

bool dns_expired(const struct mail_dns *dns)
{
    struct timespec remaining;
    return smtp_deadline_remaining(&dns->budget, &remaining) <= 0 ||
        (dns->smtp && smtp_deadline_remaining(dns->smtp, &remaining) <= 0);
}

static int elapsed(void *arg)
{
    return dns_expired(arg);
}

static int ready(int fd, bool writing, pth_event_t timer)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    return pth_select_ev(fd + 1, writing ? NULL : &set, writing ? &set : NULL,
                         NULL, NULL, timer) == 1;
}

static int transfer(int fd, unsigned char *p, size_t size, bool writing, pth_event_t timer)
{
    while (size) {
        if (!ready(fd, writing, timer))
            return -1;
        ssize_t n = writing ? send(fd, p, size, MSG_NOSIGNAL) : recv(fd, p, size, 0);
        if (n <= 0)
            return -1;
        p += n;
        size -= n;
    }
    return 0;
}

/* Both transports connect to the configured numeric peer. Linux MSG_TRUNC
   exposes the full datagram length, even if the local buffer was smaller. */
static int exchange(struct mail_dns *dns, unsigned char *query, size_t size,
                    unsigned char *packet, bool tcp)
{
    const struct dns_server *server = dns->server;
    if (dns_expired(dns))
        return -1;
    int kind = tcp ? SOCK_STREAM : SOCK_DGRAM;
    int fd = socket(server->address.ss_family, kind | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    int result = -1;
    pth_event_t timer = pth_event(PTH_EVENT_FUNC, elapsed, dns, pth_time(0, 50000));
    if (fd >= FD_SETSIZE || !timer)
        goto done;
    if (connect(fd, (const struct sockaddr *)&server->address, server->length)) {
        int error;
        socklen_t len = sizeof(error);
        if (errno != EINPROGRESS || !ready(fd, true, timer) ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) || error)
            goto done;
    }
    if (tcp) {
        unsigned char prefix[2];
        ns_put16(size, prefix);
        if (transfer(fd, prefix, 2, true, timer) || transfer(fd, query, size, true, timer) ||
            transfer(fd, prefix, 2, false, timer))
            goto done;
        unsigned length = ns_get16(prefix);
        if (length <= PACKET_LIMIT && !transfer(fd, packet, length, false, timer))
            result = length;
    } else if (send(fd, query, size, MSG_NOSIGNAL) == (ssize_t)size && ready(fd, false, timer)) {
        ssize_t n = recv(fd, packet, PACKET_LIMIT, MSG_TRUNC);
        if (n > 0 && n <= PACKET_LIMIT)
            result = n;
    }
done:
    if (timer)
        pth_event_free(timer, PTH_FREE_ALL);
    close(fd);
    return dns_expired(dns) ? -1 : result;
}

bool dns_name_valid(const char *name)
{
    if (!name || !*name || strlen(name) > 253)
        return false;
    unsigned label = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p == '.') {
            if (!label)
                return false;
            label = 0;
        } else if (++label > 63 || !(isalnum(*p) || *p == '-' || *p == '_')) {
            return false;
        }
    }
    return label != 0;
}

static bool matches(const unsigned char *q, size_t size, const unsigned char *p, size_t n)
{
    return size >= NS_HFIXEDSZ + 5 && size <= NS_HFIXEDSZ + NS_MAXCDNAME + 4 &&
        n >= size && n <= PACKET_LIMIT && ns_get16(p) == ns_get16(q) &&
        (p[2] & 0xf8) == 0x80 && !(p[3] & 0x40) && ns_get16(p + 4) == 1 &&
        !memcmp(p + NS_HFIXEDSZ, q + NS_HFIXEDSZ, size - NS_HFIXEDSZ);
}

static int extract(ns_msg *msg, const ns_rr *rr, char *dest, size_t left)
{
    const unsigned char *p = ns_rr_rdata(*rr), *end = p + ns_rr_rdlen(*rr);
    int type = ns_rr_type(*rr);
    if (!left || p == end)
        return -1;
    if (type == ns_t_txt) {
        size_t used = 0;
        while (p < end) {
            unsigned len = *p++;
            if (len > (size_t)(end - p) || len >= left - used || memchr(p, 0, len))
                return -1;
            memcpy(dest + used, p, len);
            used += len;
            p += len;
        }
        dest[used] = 0;
    } else if (type == ns_t_a || type == ns_t_aaaa) {
        if (end - p != (type == ns_t_a ? 4 : 16) ||
            !inet_ntop(type == ns_t_a ? AF_INET : AF_INET6, p, dest, left))
            return -1;
    } else {
        if (type == ns_t_mx) {
            if (end - p < 3)
                return -1;
            p += 2;
        }
        if (ns_name_uncompress(ns_msg_base(*msg), ns_msg_end(*msg), p, dest, left) != end - p ||
            !(dns_name_valid(dest) || (type == ns_t_mx && !strcmp(dest, "."))))
            return -1;
    }
    return 0;
}

int dns_parse(const unsigned char *query, size_t size, const unsigned char *packet,
              size_t length, struct dns_answer *out)
{
    ns_msg msg;
    ns_rr rr;
    if (!matches(query, size, packet, length) || (packet[2] & 2) ||
        ns_initparse(packet, length, &msg) || ns_parserr(&msg, ns_s_qd, 0, &rr) ||
        ns_rr_class(rr) != ns_c_in || !dns_name_valid(ns_rr_name(rr)))
        return DNS_ERROR;
    int type = ns_rr_type(rr), rcode = packet[3] & 15;
    if (rcode != ns_r_noerror && rcode != ns_r_nxdomain)
        return DNS_ERROR;
    *out = (struct dns_answer){0};
    char owner[254];
    strcpy(owner, ns_rr_name(rr));
    int count = ns_msg_count(msg, ns_s_an);
    if (count > 128)
        return DNS_ERROR;
    for (int section = ns_s_ns; section <= ns_s_ar; section++) {
        for (int i = 0; i < ns_msg_count(msg, section); i++) {
            if (ns_parserr(&msg, section, i, &rr))
                return DNS_ERROR;
            if (section == ns_s_ns && ns_rr_type(rr) == ns_t_soa && ns_rr_class(rr) == ns_c_in) {
                const unsigned char *p = ns_rr_rdata(rr), *end = p + ns_rr_rdlen(rr);
                char name[NS_MAXDNAME];
                for (int j = 0; j < 2; j++) {
                    int n = ns_name_uncompress(packet, packet + length, p, name, sizeof(name));
                    if (n < 1 || n > end - p)
                        return DNS_ERROR;
                    p += n;
                }
                if (end - p != 20)
                    return DNS_ERROR;
                out->soa = true;
            }
        }
    }

    /* Follow only the chain rooted at the original question. Never use glue
       or an unrelated answer as authentication evidence. */
    for (int depth = 0; depth <= ALIAS_LIMIT; depth++) {
        bool alias = false;
        size_t used = 0;
        for (int i = 0; i < count; i++) {
            if (ns_parserr(&msg, ns_s_an, i, &rr) || ns_rr_class(rr) != ns_c_in)
                return DNS_ERROR;
            if (strcasecmp(owner, ns_rr_name(rr)))
                continue;
            if (ns_rr_type(rr) == ns_t_cname) {
                if (alias || out->count || extract(&msg, &rr, out->alias, sizeof(out->alias)))
                    return DNS_ERROR;
                alias = true;
            } else if ((int)ns_rr_type(rr) == type) {
                if (alias || rcode || out->count == 64 ||
                    extract(&msg, &rr, out->data + used, sizeof(out->data) - used))
                    return DNS_ERROR;
                out->value[out->count++] = out->data + used;
                used += strlen(out->data + used) + 1;
            } else if (ns_rr_type(rr) != ns_t_rrsig) {
                return DNS_ERROR;
            }
        }
        if (out->count)
            return DNS_OK;
        if (!alias) {
            if (count && !depth)
                return DNS_ERROR;
            return depth && !out->soa && !rcode ? DNS_ALIAS : DNS_EMPTY;
        }
        strcpy(owner, out->alias);
    }
    return DNS_ERROR;
}

int dns_lookup(struct mail_dns *dns, const char *name, int type, struct dns_answer *out)
{
    if (!dns_name_valid(name) || dns_expired(dns) ||
        (type != ns_t_txt && type != ns_t_a && type != ns_t_aaaa &&
         type != ns_t_mx && type != ns_t_ptr))
        return DNS_ERROR;
    char target[254];
    strcpy(target, name);
    unsigned char *packet = malloc(PACKET_LIMIT);
    if (!packet)
        return DNS_ERROR;
    int result = DNS_ERROR;
    for (int i = 0; i <= ALIAS_LIMIT && ++dns->queries <= QUERY_LIMIT; i++) {
        unsigned char q[NS_HFIXEDSZ + NS_MAXCDNAME + 4] = {[2] = 1, [5] = 1};
        int n = ns_name_compress(target, q + NS_HFIXEDSZ, NS_MAXCDNAME, NULL, NULL);
        if (n < 1 || getrandom(q, 2, GRND_NONBLOCK) != 2)
            break;
        size_t size = NS_HFIXEDSZ + n + 4;
        ns_put16(type, q + size - 4);
        ns_put16(ns_c_in, q + size - 2);
        n = exchange(dns, q, size, packet, false);
        if (n > 0 && matches(q, size, packet, n) && (packet[2] & 2))
            n = exchange(dns, q, size, packet, true);
        if (n < 0)
            break;
        result = dns_parse(q, size, packet, n, out);
        if (result != DNS_ALIAS) {
            if (i && result != DNS_ERROR && !*out->alias)
                strcpy(out->alias, target);
            break;
        }
        strcpy(target, out->alias);
        result = DNS_ERROR;
    }
    free(packet);
    return result;
}
