#ifndef DUMMYMAIL_CONF_H
#define DUMMYMAIL_CONF_H

#include <netinet/in.h>
#include <pth.h>

struct Address {
	char ip[INET6_ADDRSTRLEN];
	int port;
};

char *find_config_file(const char *argv0);
int for_each_listener(const char *filename, int (*visit)(const struct Address *, void *), void *context);
int do_parse_conf_file(pth_attr_t attr, const char *argv0);

#endif
