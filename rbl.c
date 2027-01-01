#include "rbl.h"

#include <arpa/inet.h>
#include <stdio.h>

static int result(int status, const struct dns_answer *answer)
{
    if (status == DNS_OK && !*answer->alias)
        return 0;
    if (status == DNS_EMPTY && answer->soa && !*answer->alias)
        return 6;
    return -1;
}

int rbl_parse_reply(const unsigned char *query, size_t size,
                    const unsigned char *packet, size_t length)
{
    if (size < 4 || size > 512 || ns_get16(query + size - 4) != ns_t_a)
        return -1;
    struct dns_answer answer;
    return result(dns_parse(query, size, packet, length, &answer), &answer);
}

int rbl_check(struct mail_dns *dns, const char *ip)
{
    unsigned char a[4];
    struct in6_addr v6;
    if (inet_pton(AF_INET, ip, a) != 1) {
        if (inet_pton(AF_INET6, ip, &v6) != 1 || !IN6_IS_ADDR_V4MAPPED(&v6))
            return -1;
        for (unsigned i = 0; i < 4; i++)
            a[i] = v6.s6_addr[12 + i];
    }
    char name[64];
    snprintf(name, sizeof(name), "%u.%u.%u.%u.b.barracudacentral.org", a[3], a[2], a[1], a[0]);
    struct dns_answer answer;
    int status = dns_lookup(dns, name, ns_t_a, &answer);
    return result(status, &answer);
}

int rbl_lookup(const char *ip, const char *host, const char *port)
{
    struct dns_server server;
    struct mail_dns dns;
    if (dns_server_init(&server, host, port) || dns_begin(&dns, &server, NULL, RBL_TIMEOUT_SECONDS))
        return -1;
    return rbl_check(&dns, ip);
}
