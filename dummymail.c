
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
#include "deliver_message.h"
#ifdef RBL
#include "rbl.h"
#endif

#define GREETING "220 mail Service Ready\r\n"
#define BUSY "421 Too many connections, please try again later\r\n"
#define MAX_THREADS FD_SETSIZE 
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
static uint64_t messages, connections;

int basic_init()
{
	unsigned long required = FD_SETSIZE;
	struct rlimit rlim;

	getrlimit(RLIMIT_NOFILE, &rlim);
	printf("Maximum filehandles was set to soft:%i hard:%i\n", (int)(rlim.rlim_max), (int)(rlim.rlim_cur));

	if (rlim.rlim_max < required)
		rlim.rlim_max = required;
	if (rlim.rlim_cur < required)
		rlim.rlim_cur = required;

	if (setrlimit(RLIMIT_NOFILE, &rlim) != 0)
		perror("setrlimit");

	getrlimit(RLIMIT_NOFILE, &rlim);
	printf("Now set to %i/%i\n", (int)(rlim.rlim_max), (int)rlim.rlim_cur);

#ifdef RBL
	printf("Resolving barracudanetworks...\n");
	rbl_init(NULL);                                                                                                                                                                                                                                    
#endif

	return 0;
}

static void *smtpd_handler(void *_arg)
{
	double load[3];
	pth_event_t timeout = NULL;
	struct smtp_deadline deadline;
	struct smtp_state state = {.deadline = &deadline};
	char caLine[MAX_LINE];
	struct smtp_reader reader = {0};
	int fd = (int)(intptr_t)_arg;
	char remote[NI_MAXHOST];
	threads++;
	if (smtp_peer_address(fd, remote, sizeof(remote)) != 0) {
		close(fd);
		threads--;
		return NULL;
	}
	state.szRemoteIp = remote;
	connections++;

	getloadavg(load, 10);
	if (load[1] > 5) {
		smtp_write_all(fd, BUSY, sizeof(BUSY) - 1, NULL);
		close(fd);

		threads --;                                                                                                                                                
		return NULL;
	}

	printf("Connection Received: %16s %d\n", state.szRemoteIp, state.nRblResult);
#ifdef RBL
	state.nRblResult = rbl_check_ip(remote);
	printf("RBL says: %i\n", state.nRblResult);
#endif

	if (smtp_deadline_init(&deadline, SMTP_SESSION_SECONDS) != 0)
		goto done;
	timeout = smtp_deadline_event(&deadline);
	if (!timeout || smtp_write_all(fd, GREETING, sizeof(GREETING) - 1, timeout) != 0)
		goto done;

	for (;;) {
		if (smtp_deadline_begin_idle(&deadline, SMTP_IDLE_SECONDS) != 0)
			break;

		size_t length;
		enum smtp_line_result result =
			smtp_read_line(&reader, fd, caLine, sizeof(caLine), &length, timeout);
		smtp_deadline_end_idle(&deadline);

		const char *output;
		if (result == SMTP_LINE_OK) {
			output = smtp_process_line(&state, caLine, length, deliver_message);
			if (state.nState == SMTP_MAIL_FROM &&
			    smtp_deadline_begin_transaction(&deadline, SMTP_TRANSACTION_SECONDS) != 0)
				break;
			if (state.nState == SMTP_HELO || state.nState == SMTP_RSET ||
			    (state.phase == SMTP_AWAIT_MAIL && state.nState != SMTP_DOT))
				smtp_deadline_end_transaction(&deadline);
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
		if (result == SMTP_LINE_OK && state.nState == SMTP_DOT &&
		    output && strncmp(output, "250 ", 4) == 0)
			messages++;
		if (result == SMTP_LINE_OK && state.nState == SMTP_DOT)
			smtp_deadline_end_transaction(&deadline);
		if (state.nState == SMTP_QUIT)
			break;
	}

done:
	if (timeout)
		pth_event_free(timeout, PTH_FREE_ALL);

#ifdef MEGADEBUG
	printf("[%s] Ending Session\n", state.szRemoteIp);
#endif

	smtp_reset_message(&state);


	close(fd);
	threads --;
	return NULL;
}


struct listener {
	int fd;
	struct listener *next;
};

static int bind_listener(const struct Address *address, void *context)
{
	struct listener **listeners = context;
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
		if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0 &&
		    (ip->ai_family != AF_INET6 ||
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
	struct listener *listener = malloc(sizeof(*listener));
	if (!listener) {
		close(fd);
		return -1;
	}
	*listener = (struct listener){.fd = fd, .next = *listeners};
	*listeners = listener;
	return 0;
}

static void close_listeners(struct listener *list)
{
	while (list) {
		struct listener *next = list->next;
		close(list->fd);
		free(list);
		list = next;
	}
}

static void *generic_accept(void *argument)
{
	int listener = (int)(intptr_t)argument;
	pth_attr_t attr = pth_attr_new();
	if (!attr)
		return NULL;
	pth_attr_set(attr, PTH_ATTR_NAME, "smtpd_handler");
	pth_attr_set(attr, PTH_ATTR_STACK_SIZE, 64 * 1024);
	pth_attr_set(attr, PTH_ATTR_JOINABLE, FALSE);

	for (;;) {
		int fd = pth_accept(listener, NULL, NULL);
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
		if (threads >= MAX_THREADS) {
			/* An overloaded listener cannot wait for the peer to read a reply. */
			(void)send(fd, BUSY, sizeof(BUSY) - 1, MSG_DONTWAIT | MSG_NOSIGNAL);
			close(fd);
			continue;
		}
		if (!pth_spawn(attr, smtpd_handler, (void *)(intptr_t)fd))
			close(fd);
	}
}
int main(int argc, char *argv[])
{
	const char *config_argument = NULL;
	const char *spool = "/var/spool/virtual";
	int option;
	while ((option = getopt(argc, argv, "c:s:")) != -1) {
		switch (option) {
			case 'c': config_argument = optarg; break;
			case 's': spool = optarg; break;
			default: return EXIT_FAILURE;
		}
	}
	if (optind != argc) {
		fprintf(stderr, "Usage: %s [-c config] [-s spool]\n", argv[0]);
		return EXIT_FAILURE;
	}

	char *config = config_argument ? strdup(config_argument) : find_config_file(argv[0]);
	if (!config) {
		perror("dummymail configuration");
		return EXIT_FAILURE;
	}
	basic_init();
	struct listener *listeners = NULL;
	int status = for_each_listener(config, bind_listener, &listeners);
	free(config);
	if (status != 0 || !listeners) {
		fprintf(stderr, "Failed to configure SMTP listeners\n");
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
	if (!attributes) {
		perror("listener attributes");
		goto failed;
	}
	pth_attr_set(attributes, PTH_ATTR_NAME, "generic_accept");
	pth_attr_set(attributes, PTH_ATTR_JOINABLE, FALSE);
	for (struct listener *listener = listeners; listener; listener = listener->next) {
		if (listen(listener->fd, 10) != 0 ||
		    !pth_spawn(attributes, generic_accept, (void *)(intptr_t)listener->fd)) {
			perror("start SMTP listener");
			pth_attr_destroy(attributes);
			goto failed;
		}
	}
	pth_attr_destroy(attributes);

	for (;;) {
		pth_sleep(60);
		printf("%" PRIu64 ",%" PRIu64 ",'threads: %d (pth: %ld) messages: %" PRIu64
		       " connections: %" PRIu64 "'\n",
		       connections, messages, threads, pth_ctrl(PTH_CTRL_GETTHREADS), messages, connections);
		fflush(stdout);
	}

failed:
	close_listeners(listeners);
	return EXIT_FAILURE;
}
