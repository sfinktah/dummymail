#include "rbl.h"
#include "transact_udp.h"
#include "lazy_getaddr.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <pth.h>

#define DNS_HEADER 12
#define DNS_PACKET 512
static char *rbl_ip;

static unsigned read16(const unsigned char *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

/* Check the wire length without following compression pointers. */
static int skip_name(const unsigned char *packet, size_t length, size_t *offset)
{
    size_t start = *offset;
    while (*offset < length && *offset - start < 255) {
        unsigned label = packet[(*offset)++];
        if (!label)
            return 0;
        if ((label & 0xc0) == 0xc0) {
            if (*offset == length)
                return -1;
            unsigned target = ((label & 63) << 8) | packet[(*offset)++];
            return target >= DNS_HEADER && target < start ? 0 : -1;
        }
        if (label > 63 || label > length - *offset)
            return -1;
        *offset += label;
    }
    return -1;
}

/* query is the original, locally generated IN A question. */
int rbl_parse_reply(const unsigned char *query, size_t query_len,
                    const unsigned char *reply, size_t length)
{
    /* Require a standard, untruncated response with the reserved bit clear. */
    if (query_len < DNS_HEADER + 5 || length < query_len || length > DNS_PACKET ||
        read16(reply) != read16(query) || (reply[2] & 0xfa) != 0x80 ||
        (reply[3] & 0x40) || read16(reply + 4) != 1 ||
        memcmp(reply + DNS_HEADER, query + DNS_HEADER, query_len - DNS_HEADER))
        return -1;

    unsigned rcode = reply[3] & 15;
    unsigned answers = read16(reply + 6);
    unsigned authority = read16(reply + 8);
    unsigned records = answers + authority + read16(reply + 10);
    size_t pos = query_len;
    size_t name_len = query_len - DNS_HEADER - 4;
    int result = -1;
    for (unsigned i = 0; i < records; i++) {
        size_t owner = pos;
        if (skip_name(reply, length, &pos) || length - pos < 10)
            return -1;
        unsigned type = read16(reply + pos);
        unsigned class = read16(reply + pos + 2);
        unsigned size = read16(reply + pos + 8);
        pos += 10;
        if (size > length - pos)
            return -1;
        if (i < answers) {
            /* Accept only a direct answer, compressed to the question or literal. */
            if (rcode || type != 1 || class != 1 || size != 4 ||
                (read16(reply + owner) != 0xc00c &&
                 (pos - owner - 10 != name_len ||
                  memcmp(reply + owner, query + DNS_HEADER, name_len))))
                return -1;
            result = 0;
        } else if (!answers && i < answers + authority && class == 1 &&
                   type == 6 && (rcode == 3 || rcode == 0)) {
            size_t end = pos + size;
            size_t field = pos;
            if (skip_name(reply, end, &field) || skip_name(reply, end, &field) ||
                end - field != 20)
                return -1;
            /* Preserve the historical SOA result for negative lookups. */
            result = 6;
        }
        pos += size;
    }
    return pos == length ? result : -1;
}

int rbl_check_ip(const char *ip)
{
    return rbl_lookup(ip, rbl_ip ? rbl_ip : "203.12.176.130", "53");
}

int rbl_lookup(const char *ip, const char *host, const char *port)
{
    unsigned char addr[4];
    unsigned char query[64] = {[2] = 1, [5] = 1};
    unsigned char reply[DNS_PACKET];
    if (inet_pton(AF_INET, ip, addr) != 1 ||
        getrandom(query, 2, GRND_NONBLOCK) != 2)
        return -1;

    size_t pos = DNS_HEADER;
    for (int i = 3; i >= 0; i--) {
        int n = snprintf((char *)query + pos + 1, 4, "%u", (unsigned)addr[i]);
        if (n < 1 || n > 3)
            return -1;
        query[pos] = n;
        pos += n + 1;
    }
    static const unsigned char suffix[] = "\1b\20barracudacentral\3org\0\0\1\0\1";
    _Static_assert(DNS_HEADER + 4 * 4 + sizeof(suffix) <= sizeof(query), "query size");
    memcpy(query + pos, suffix, sizeof(suffix) - 1);
    pos += sizeof(suffix) - 1;

    int n = transact_udp(host, port, query, pos, reply, sizeof(reply));
    return n < 0 ? -1 : rbl_parse_reply(query, pos, reply, (size_t)n);
}

int rbl_init(char *server)
{
    if (server)
        rbl_ip = server;
    else if (lazy_getaddr("geons01.barracudacentral.org.", &rbl_ip)) {
        fprintf(stderr, "failed to resolve geons01.barracudacentral.org.\n");
        exit(1);
    }
    return 0;
}

#ifdef RBL_MAIN
int main(int argc, char **argv)
{
    rbl_init(NULL);
    if (!pth_init())
        return 1;
    printf("127.0.0.2: %d\n", rbl_check_ip("127.0.0.2"));
    for (int i = 1; i < argc; i++)
        printf("%s: %d\n", argv[i], rbl_check_ip(argv[i]));
    pth_kill();
}
#endif
