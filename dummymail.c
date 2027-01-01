
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <signal.h>

#include <pth.h>
#include "conf.h"
#include "smtp_session.h"
#include "smtp_deadline.h"
#include "smtp.h"
#include "smtp_transport.h"
#include "mail_checks.h"

#define GREETING "220 mail Service Ready\r\n"
#define BUSY "421 Too many connections, please try again later\r\n"
#ifndef SMTP_CONNECTION_LIMIT
#define SMTP_CONNECTION_LIMIT 512
#endif
#ifndef SMTP_EVICTION_GRACE_SECONDS
#define SMTP_EVICTION_GRACE_SECONDS 60
#endif
#ifndef SMTP_IPV4_PREFIX
#define SMTP_IPV4_PREFIX 16
#endif
#ifndef SMTP_IPV6_PREFIX
#define SMTP_IPV6_PREFIX 64
#endif
#ifndef SMTP_BUSY_TIMEOUT_US
#define SMTP_BUSY_TIMEOUT_US 100000
#endif
#ifndef SMTP_SOURCE_LIMIT
#define SMTP_SOURCE_LIMIT 8
#endif
#ifndef SMTP_LOAD_LIMIT
#define SMTP_LOAD_LIMIT 5
#endif
#define MAX_LINE 4096
#ifndef SMTP_IDLE_SECONDS
#define SMTP_IDLE_SECONDS 300
#endif
#ifndef SMTP_SESSION_SECONDS
#define SMTP_SESSION_SECONDS 1800
#endif
#ifndef SMTP_TRANSACTION_SECONDS
#define SMTP_TRANSACTION_SECONDS 600
#endif
static int threads;
static struct mail_checks checks;

_Static_assert(SMTP_CONNECTION_LIMIT > 0 && SMTP_CONNECTION_LIMIT <= FD_SETSIZE,
               "invalid SMTP_CONNECTION_LIMIT");
_Static_assert(SMTP_SOURCE_LIMIT > 0 && SMTP_EVICTION_GRACE_SECONDS >= 0,
               "invalid SMTP source limit or eviction grace");
_Static_assert(SMTP_IPV4_PREFIX >= 0 && SMTP_IPV4_PREFIX <= 32 &&
               SMTP_IPV6_PREFIX >= 0 && SMTP_IPV6_PREFIX <= 128, "invalid source prefix");

struct source_key {
	sa_family_t family;
	unsigned char prefix[16];
};

/* One slot per fiber, shared by all listeners. Family zero marks a free slot. */
struct session_slot {
	struct source_key source;
	struct timespec opened;
	struct smtp_deadline deadline;
	int fd;
	bool delivered;
	enum { STARTING, SERVING, REPLACING } status;
};
static struct session_slot sessions[SMTP_CONNECTION_LIMIT];

static int source_key(const struct sockaddr_storage *peer, struct source_key *key)
{
	const unsigned char *bytes;
	unsigned bits = SMTP_IPV4_PREFIX;
	key->family = AF_INET;
	if (peer->ss_family == AF_INET) {
		bytes = (const unsigned char *)&((const struct sockaddr_in *)peer)->sin_addr;
	} else if (peer->ss_family == AF_INET6) {
		const struct in6_addr *ip = &((const struct sockaddr_in6 *)peer)->sin6_addr;
		if (IN6_IS_ADDR_V4MAPPED(ip)) {
			bytes = ip->s6_addr + 12;
		} else {
			key->family = AF_INET6;
			bits = SMTP_IPV6_PREFIX;
			bytes = ip->s6_addr;
		}
	} else {
		return -1;
	}
	memcpy(key->prefix, bytes, bits / 8);
	if (bits % 8)
		key->prefix[bits / 8] = bytes[bits / 8] & (0xff << (8 - bits % 8));
	return 0;
}

static bool earlier(struct timespec a, struct timespec b)
{
	return a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
}

static struct session_slot *reserve_session(int fd, const struct sockaddr_storage *peer)
{
	struct source_key key = {0};
	struct timespec now;
	if (source_key(peer, &key) || clock_gettime(CLOCK_MONOTONIC, &now))
		return NULL;

	struct timespec cutoff = now;
	cutoff.tv_sec -= SMTP_EVICTION_GRACE_SECONDS;
	struct session_slot *available = NULL, *oldest = NULL, *local = NULL;
	int count = 0;
	for (int i = 0; i < SMTP_CONNECTION_LIMIT; i++) {
		struct session_slot *slot = &sessions[i];
		if (!slot->source.family) {
			available = slot;
			continue;
		}
		bool same = slot->source.family == key.family &&
		    !memcmp(slot->source.prefix, key.prefix, sizeof(key.prefix));
		if (same)
			count++;
		if (slot->status != SERVING || slot->delivered || earlier(cutoff, slot->opened))
			continue;
		if (!oldest || earlier(slot->opened, oldest->opened))
			oldest = slot;
		if (same && (!local || earlier(slot->opened, local->opened)))
			local = slot;
	}

	/* At the source cap only a replacement in that same prefix can help. */
	struct session_slot *slot = count >= SMTP_SOURCE_LIMIT ? local :
	                            (available ? available : oldest);
	if (!slot)
		return NULL;
	if (slot->source.family) {
		/* Wake socket waits and expire any handler wait. The owning fiber
		   closes its own fd and frees the message before taking the new fd. */
		slot->status = REPLACING;
		slot->deadline.session_end = now;
		shutdown(slot->fd, SHUT_RDWR);
	} else {
		slot->status = STARTING;
		threads++;
	}
	slot->fd = fd;
	slot->source = key;
	slot->opened = now;
	return slot;
}

static void release_session(struct session_slot *slot)
{
	close(slot->fd);
	slot->source.family = 0;
	threads--;
}

static uint64_t messages, connections;
static pth_attr_t handler_attributes;

static void basic_init(void)
{
	unsigned long required = FD_SETSIZE;
	struct rlimit rlim;

	if (getrlimit(RLIMIT_NOFILE, &rlim) == 0) {
		if (rlim.rlim_max < required)
			rlim.rlim_max = required;
		if (rlim.rlim_cur < required)
			rlim.rlim_cur = required;
		if (setrlimit(RLIMIT_NOFILE, &rlim) != 0)
			perror("setrlimit");
	} else {
		perror("getrlimit");
	}

}

static void serve_session(struct session_slot *slot)
{
	pth_event_t timeout = NULL;
	struct smtp_deadline *deadline = &slot->deadline;
	struct smtp_state state = {.deadline = deadline, .checks = &checks, .nRblResult = -1};
	char caLine[MAX_LINE];
	struct smtp_reader reader = {0};
	int fd = slot->fd;
	char remote[NI_MAXHOST];
	if (smtp_peer_address(fd, remote, sizeof(remote)) != 0)
		goto done;
	state.szRemoteIp = remote;
	connections++;

	if (smtp_deadline_init(deadline, SMTP_SESSION_SECONDS) != 0)
		goto done;
	timeout = smtp_deadline_event(deadline);
	if (!timeout)
		goto done;

#if SMTP_LOAD_LIMIT > 0
	double load[3];
	if (getloadavg(load, sizeof(load) / sizeof(load[0])) >= 2 && load[1] > SMTP_LOAD_LIMIT) {
		if (smtp_deadline_begin_idle(deadline, 1) == 0)
			(void)smtp_write_all(fd, BUSY, sizeof(BUSY) - 1, timeout);
		goto done;
	}
#endif

	printf("Connection Received: %16s\n", state.szRemoteIp);
	mail_checks_peer(&state);

	if (smtp_write_all(fd, GREETING, sizeof(GREETING) - 1, timeout) != 0)
		goto done;

	for (;;) {
		if (smtp_deadline_begin_idle(deadline, SMTP_IDLE_SECONDS) != 0)
			break;

		size_t length;
		enum smtp_line_result result =
			smtp_read_line(&reader, fd, caLine, sizeof(caLine), &length, timeout);
		smtp_deadline_end_idle(deadline);

		const char *output;
		if (result == SMTP_LINE_OK) {
			output = smtp_process_line(&state, caLine, length, mail_checks_deliver);
			if (state.nState == SMTP_MAIL_FROM &&
			    smtp_deadline_begin_transaction(deadline, SMTP_TRANSACTION_SECONDS) != 0)
				break;
			if (state.nState == SMTP_HELO || state.nState == SMTP_RSET ||
			    (state.phase == SMTP_AWAIT_MAIL && state.nState != SMTP_DOT))
				smtp_deadline_end_transaction(deadline);
			if (state.nState == SMTP_DOT && output && strncmp(output, "250 ", 4) == 0) {
				slot->delivered = true;
				messages++;
			}
		} else if (result == SMTP_LINE_INVALID || result == SMTP_LINE_TOO_LONG) {
			if (state.phase == SMTP_RECEIVING_DATA) {
				smtp_discard_data(&state, result == SMTP_LINE_TOO_LONG ?
				                  SMTP_DATA_TOO_LARGE : SMTP_DATA_BAD_LINE);
				continue;
			}
			output = "500 5.5.2 Invalid or oversized command line\r\n";
		} else {
			break;
		}

		if (output && smtp_write_all(fd, output, strlen(output), timeout) != 0)
			break;
		if (result == SMTP_LINE_OK && state.nState == SMTP_DOT)
			smtp_deadline_end_transaction(deadline);
		if (state.nState == SMTP_QUIT)
			break;
	}

done:
	if (timeout)
		pth_event_free(timeout, PTH_FREE_ALL);
	smtp_reset_message(&state);
}

static void *smtpd_handler(void *arg)
{
	struct session_slot *slot = arg;
	for (;;) {
		int fd = slot->fd;
		slot->status = SERVING;
		slot->delivered = false;
		serve_session(slot);
		if (slot->status != REPLACING)
			break;
		close(fd);
	}
	release_session(slot);
	return NULL;
}


struct listener {
	struct Address address;
	int fd;
	struct listener *next;
};

static int add_listener(const struct Address *address, void *context)
{
	struct listener **listeners = context;
	struct listener *listener = malloc(sizeof(*listener));
	if (!listener)
		return -1;
	*listener = (struct listener){.address = *address, .fd = -1, .next = *listeners};
	*listeners = listener;
	return 0;
}

static int has_ipv4_listener(const struct listener *list, int port)
{
	for (const struct listener *entry = list; entry; entry = entry->next) {
		if (entry->address.port == port && !strchr(entry->address.ip, ':'))
			return 1;
	}
	return 0;
}

static int bind_listener(struct listener *listener, const struct listener *list)
{
	const struct Address *address = &listener->address;
	char service[6];
	snprintf(service, sizeof(service), "%u", (unsigned)address->port);
	const struct addrinfo hints = {
		.ai_family = strchr(address->ip, ':') ? AF_INET6 : AF_INET,
		.ai_socktype = SOCK_STREAM,
		.ai_flags = AI_NUMERICSERV
	};
	struct addrinfo *resolved;
	int error = getaddrinfo(address->ip, service, &hints, &resolved);
	if (error != 0) {
		fprintf(stderr, "%s:%s: %s\n", address->ip, service, gai_strerror(error));
		errno = EADDRNOTAVAIL;
		return -1;
	}

	int fd = -1;
	int one = 1;
	for (const struct addrinfo *ip = resolved; ip; ip = ip->ai_next) {
		fd = socket(ip->ai_family, SOCK_STREAM | SOCK_CLOEXEC, ip->ai_protocol);
		if (fd < 0)
			continue;
		if (fd >= FD_SETSIZE) {
			close(fd);
			fd = -1;
			errno = EMFILE;
			break;
		}
		int split_wildcard = ip->ai_family == AF_INET6 &&
		    IN6_IS_ADDR_UNSPECIFIED(&((const struct sockaddr_in6 *)ip->ai_addr)->sin6_addr) &&
		    has_ipv4_listener(list, address->port);
		if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0 &&
		    (!split_wildcard ||
		     setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one)) == 0) &&
		    bind(fd, ip->ai_addr, ip->ai_addrlen) == 0)
			break;
		close(fd);
		fd = -1;
	}
	freeaddrinfo(resolved);
	if (fd < 0) {
		fprintf(stderr, "Could not bind %s:%s\n", address->ip, service);
		return -1;
	}
	listener->fd = fd;
	return 0;
}

static void release_listeners(struct listener *list, int close_sockets)
{
	while (list) {
		struct listener *next = list->next;
		if (close_sockets && list->fd >= 0)
			close(list->fd);
		free(list);
		list = next;
	}
}

static void *generic_accept(void *argument)
{
	int listener = (int)(intptr_t)argument;

	for (;;) {
		struct sockaddr_storage peer;
		socklen_t size = sizeof(peer);
		int fd = pth_accept(listener, (struct sockaddr *)&peer, &size);
		if (fd < 0) {
			if (errno != EINTR) {
				perror("accept");
				pth_sleep(1);
			}
			continue;
		}
		if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fd >= FD_SETSIZE) {
			close(fd);
			continue;
		}
		struct session_slot *slot = reserve_session(fd, &peer);
		if (!slot) {
			pth_event_t timeout = pth_event(PTH_EVENT_TIME,
			    pth_timeout(SMTP_BUSY_TIMEOUT_US / 1000000, SMTP_BUSY_TIMEOUT_US % 1000000));
			if (timeout) {
				(void)smtp_write_all(fd, BUSY, sizeof(BUSY) - 1, timeout);
				pth_event_free(timeout, PTH_FREE_ALL);
			}
			close(fd);
			continue;
		}
		if (slot->status == STARTING && !pth_spawn(handler_attributes, smtpd_handler, slot))
			release_session(slot);
	}
	return NULL;
}

int main(int argc, char *argv[])
{
	const char *config_argument = NULL;
	const char *spool = "/var/spool/virtual";
	const char *resolver = NULL, *port = "53", *enabled = NULL;
	int option;
	while ((option = getopt(argc, argv, "c:s:a:n:p:")) != -1) {
		switch (option) {
			case 'c': config_argument = optarg; break;
			case 's': spool = optarg; break;
			case 'a': enabled = optarg; break;
			case 'n': resolver = optarg; break;
			case 'p': port = optarg; break;
			default: return EXIT_FAILURE;
		}
	}
	if (optind != argc || mail_checks_configure(&checks, enabled)) {
		fprintf(stderr, "Usage: %s [-c config] [-s spool] [-a rbl,spf,dkim|all|none] "
		                "[-n resolver-IP] [-p DNS-port]\n", argv[0]);
		return EXIT_FAILURE;
	}
	if ((checks.rbl || checks.spf || checks.dkim) &&
	    dns_server_init(&checks.server, resolver, port)) {
		fprintf(stderr, "Expected a numeric DNS server address and valid port\n");
		return EXIT_FAILURE;
	}

	char *config = config_argument ? strdup(config_argument) : find_config_file(argv[0]);
	if (!config) {
		perror("dummymail configuration");
		return EXIT_FAILURE;
	}
	basic_init();
	struct listener *listeners = NULL;
	int status = for_each_listener(config, add_listener, &listeners);
	free(config);
	if (status != 0 || !listeners) {
		fprintf(stderr, "Failed to configure SMTP listeners\n");
		goto failed;
	}

	for (struct listener *listener = listeners; listener; listener = listener->next) {
		if (bind_listener(listener, listeners) != 0)
			goto failed;
	}

	if (smtp_drop_privileges(8, 8) != 0) {
		perror("drop SMTP privileges");
		goto failed;
	}
	if (chdir(spool) != 0) {
		perror(spool);
		goto failed;
	}
	if (!pth_init()) {
		perror("pth_init");
		goto failed;
	}
	signal(SIGPIPE, SIG_IGN);

	pth_attr_t attributes = pth_attr_new();
	handler_attributes = pth_attr_new();
	if (!attributes || !handler_attributes ||
	    !pth_attr_set(attributes, PTH_ATTR_NAME, "generic_accept") ||
	    !pth_attr_set(attributes, PTH_ATTR_JOINABLE, FALSE) ||
	    !pth_attr_set(handler_attributes, PTH_ATTR_NAME, "smtpd_handler") ||
	    !pth_attr_set(handler_attributes, PTH_ATTR_STACK_SIZE, (checks.spf || checks.dkim ? 128 : 64) * 1024) ||
	    !pth_attr_set(handler_attributes, PTH_ATTR_JOINABLE, FALSE)) {
		if (attributes)
			pth_attr_destroy(attributes);
		perror("SMTP thread attributes");
		goto failed;
	}
	for (struct listener *listener = listeners; listener; listener = listener->next) {
		if (listen(listener->fd, 10) != 0 ||
		    !pth_spawn(attributes, generic_accept, (void *)(intptr_t)listener->fd)) {
			perror("start SMTP listener");
			pth_attr_destroy(attributes);
			goto failed;
		}
	}
	pth_attr_destroy(attributes);
	release_listeners(listeners, 0);

	for (;;) {
		pth_sleep(60);
		printf("%" PRIu64 ",%" PRIu64 ",'threads: %d (pth: %ld) messages: %" PRIu64
		       " connections: %" PRIu64 "'\n",
		       connections, messages, threads, pth_ctrl(PTH_CTRL_GETTHREADS), messages, connections);
		fflush(stdout);
	}

failed:
	if (handler_attributes)
		pth_attr_destroy(handler_attributes);
	release_listeners(listeners, 1);
	return EXIT_FAILURE;
}
