#include "transact_udp.h"

#include <netdb.h>
#include <pth.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef RBL_TIMEOUT_SECONDS
#define RBL_TIMEOUT_SECONDS 20
#endif

int transact_udp(const char *host, const char *port,
                 const unsigned char *query, size_t length,
                 unsigned char *reply, size_t capacity)
{
    /* The RBL server was resolved at startup. Never do DNS in a session. */
    const struct addrinfo hints = {
        .ai_family = AF_UNSPEC, .ai_socktype = SOCK_DGRAM,
        .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV
    };
    struct addrinfo *peer;
    if (getaddrinfo(host, port, &hints, &peer) != 0)
        return -1;

    int fd = socket(peer->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    int result = -1;
    /* A connected UDP socket only receives from this address and port. */
    if (fd >= 0 && fd < FD_SETSIZE &&
        connect(fd, peer->ai_addr, peer->ai_addrlen) == 0) {
        pth_event_t timeout = pth_event(PTH_EVENT_TIME, pth_timeout(RBL_TIMEOUT_SECONDS, 0));
        if (timeout) {
            if (pth_send_ev(fd, query, length, 0, timeout) == (ssize_t)length) {
                /* Linux MSG_TRUNC reports the original datagram length. */
                ssize_t n = pth_recv_ev(fd, reply, capacity, MSG_TRUNC, timeout);
                if (n > 0 && (size_t)n <= capacity)
                    result = (int)n;
            }
            pth_event_free(timeout, PTH_FREE_ALL);
        }
    }
    if (fd >= 0)
        close(fd);
    freeaddrinfo(peer);
    return result;
}
