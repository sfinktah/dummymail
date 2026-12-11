#include "socket.h"
#include "pth_compat.h"

#ifdef FLOG
extern FILE *flog;
#endif

static int resolve_ipv4(const char *host, int port, struct sockaddr_in *address)
{
	struct addrinfo hints = {
		.ai_family = AF_INET,
		.ai_socktype = SOCK_STREAM
	};
	struct addrinfo *result;
	int error = getaddrinfo(host, NULL, &hints, &result);

	if (error) {
		fprintf(stderr, "getaddrinfo %s: %s\n", host, gai_strerror(error));
		return -1;
	}

	memcpy(address, result->ai_addr, sizeof(*address));
	address->sin_port = htons(port);
	freeaddrinfo(result);
	return 0;
}

int connect_socket(const char *host, int port, const char *source)
{
	struct sockaddr_in here = { .sin_family = AF_INET };
	struct sockaddr_in there;
	int sock;

	if (port < 1 || port > 65535) {
		errno = EINVAL;
		return -1;
	}

	if ((source && resolve_ipv4(source, 0, &here) < 0) ||
	    resolve_ipv4(host, port, &there) < 0)
		return -1;

	sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock < 0)
		return -1;

	if (bind(sock, (struct sockaddr *)&here, sizeof(here)) < 0 ||
	    pth_connect(sock, (struct sockaddr *)&there, sizeof(there)) < 0) {
		int error = errno;
		close(sock);
		errno = error;
		return -1;
	}

	return sock;
}

int socket_send_all(int fd, const void *buffer, size_t length)
{
	const char *remaining = buffer;

	while (length > 0) {
		ssize_t written = pth_send(fd, remaining, length, MSG_NOSIGNAL);

		if (written < 0 && errno == EINTR)
			continue;

		if (written <= 0) {
			if (written == 0)
				errno = EPIPE;
			return -1;
		}

		remaining += written;
		length -= written;
	}

	return 0;
}

int xfer_data(int s1, int s2)
{
	char buffer[PACKET_BUFFER_SIZE];
	ssize_t count;

	do {
		count = pth_recv(s1, buffer, sizeof(buffer), 0);
	} while (count < 0 && errno == EINTR);

	if (count <= 0 || socket_send_all(s2, buffer, count) < 0)
		return -1;

#ifdef DUMP_OUTPUT
	fwrite(buffer, 1, count, stdout);
#endif
#ifdef FLOG
	if (flog)
		fwrite(buffer, 1, count, flog);
#endif

	return (int)count;
}

int link_sockets(int s1, int s2)
{
	int status = -1;
	int highest = s1 > s2 ? s1 : s2;

	if (s1 < 0 || s2 < 0 || highest >= FD_SETSIZE) {
		errno = EINVAL;
		goto close_sockets;
	}

	for (;;) {
		fd_set readset;
		struct timeval timeout = { .tv_sec = IDLE_TIMEOUT };
		int ready;

		FD_ZERO(&readset);
		FD_SET(s1, &readset);
		FD_SET(s2, &readset);

		ready = pth_select(highest + 1, &readset, NULL, NULL, &timeout);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (ready == 0) {
			status = 0;
			break;
		}

		if ((FD_ISSET(s1, &readset) && xfer_data(s1, s2) < 0) ||
		    (FD_ISSET(s2, &readset) && xfer_data(s2, s1) < 0))
			break;
	}

close_sockets:
	{
		int error = errno;

		if (s1 >= 0)
			close(s1);
		if (s2 >= 0 && s2 != s1)
			close(s2);
		errno = error;
	}
	return status;
}
