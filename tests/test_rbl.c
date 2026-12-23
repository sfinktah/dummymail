#include "rbl.h"
#include <arpa/inet.h>
#include <assert.h>
#include <pth.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const unsigned char question[] =
    "\1" "2" "\1" "0" "\1" "0" "\3" "127" "\1b\020barracudacentral\3org\0\0\1\0\1";
static const unsigned char answer[] = {
    0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 127, 0, 0, 2
};

static void *respond(void *arg)
{
    int fd = *(int *)arg;
    struct sockaddr_in client;
    socklen_t size = sizeof(client);
    unsigned char query[512], reply[512];
    ssize_t n = pth_recvfrom(fd, query, sizeof(query), 0,
                             (struct sockaddr *)&client, &size);
    assert(n == 12 + sizeof(question) - 1);
    assert(!memcmp(query + 12, question, sizeof(question) - 1));
    memcpy(reply, query, n);
    reply[2] = 0x81;
    reply[7] = 1;
    memcpy(reply + n, answer, sizeof(answer));
    size_t total = n + sizeof(answer);
    assert(rbl_parse_reply(query, n, reply, total) == 0);
    for (size_t i = 0; i < total; i++)
        assert(rbl_parse_reply(query, n, reply, i) == -1);
    size_t fields[] = {0, 2, 5, 7, 12, n - 1, n + 1, n + 3, n + 5, n + 11};
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
        reply[fields[i]] ^= 0xff;
        assert(rbl_parse_reply(query, n, reply, total) == -1);
        reply[fields[i]] ^= 0xff;
    }
    unsigned char negative[512];
    memcpy(negative, query, n);
    negative[2] = 0x81;
    negative[3] = 3;
    negative[9] = 1;
    const unsigned char soa[36] = {
        0xc0, 12, 0, 6, 0, 1, 0, 0, 0, 60, 0, 24, 0xc0, 12, 0xc0, 12
    };
    memcpy(negative + n, soa, sizeof(soa));
    assert(rbl_parse_reply(query, n, negative, n + sizeof(soa)) == 6);
    negative[n + 11]--;
    assert(rbl_parse_reply(query, n, negative, n + sizeof(soa) - 1) == -1);

    /* A datagram from another port must not complete the lookup. */
    int other = socket(AF_INET, SOCK_DGRAM, 0);
    assert(other >= 0);
    assert(sendto(other, "x", 1, 0, (struct sockaddr *)&client, size) == 1);
    close(other);
    pth_usleep(20000);
    assert(sendto(fd, reply, total, 0, (struct sockaddr *)&client, size) == (ssize_t)total);
    return NULL;
}

int main(void)
{
    assert(pth_init());
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in server = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(server);
    assert(fd >= 0 && bind(fd, (struct sockaddr *)&server, size) == 0);
    assert(getsockname(fd, (struct sockaddr *)&server, &size) == 0);
    char port[6];
    snprintf(port, sizeof(port), "%u", ntohs(server.sin_port));
    pth_t responder = pth_spawn(PTH_ATTR_DEFAULT, respond, &fd);
    assert(responder);
    assert(rbl_lookup("127.0.0.2", "127.0.0.1", port) == 0);
    assert(pth_join(responder, NULL));
    assert(rbl_lookup("127.0.0.2", "127.0.0.1", port) == -1);
    close(fd);
    assert(pth_kill());
    return 0;
}
