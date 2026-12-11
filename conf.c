#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "conf.h"

#define MAX_LINE_LENGTH 1024
#define DEFAULT_PORT 25
#define INCOMING "/var/spool/virtual"

void *generic_accept(void *argument);

static int parse_port(const char *text)
{
	char *end;
	long value;

	if (*text < '0' || *text > '9')
		return -1;

	errno = 0;
	value = strtol(text, &end, 10);
	if (errno || *end || value < 1 || value > 65535)
		return -1;

	return (int)value;
}

static int parse_address(char *token, struct Address *address)
{
	char *host = token;
	char *last_colon = strrchr(token, ':');
	char *port = NULL;
	size_t host_length;

	if (token[0] == '[') {
		struct in6_addr literal;
		char *end = strchr(token + 1, ']');

		if (!end || (end[1] && end[1] != ':'))
			return -1;

		host = token + 1;
		if (end[1] == ':')
			port = end + 2;
		*end = '\0';
		if (inet_pton(AF_INET6, host, &literal) != 1)
			return -1;
	} else if (last_colon && last_colon == strchr(token, ':')) {
		*last_colon = '\0';
		port = last_colon + 1;
	} else if (last_colon && last_colon[-1] != ':') {
		struct in6_addr literal;

		/* Retain the unbracketed IPv6-plus-port syntax in shipped settings. */
		*last_colon = '\0';
		if (inet_pton(AF_INET6, host, &literal) == 1 && parse_port(last_colon + 1) > 0)
			port = last_colon + 1;
		else
			*last_colon = ':';
	}

	host_length = strlen(host);
	if (host_length == 0 || host_length >= sizeof(address->ip))
		return -1;

	address->port = port ? parse_port(port) : DEFAULT_PORT;
	if (address->port < 0)
		return -1;

	memcpy(address->ip, host, host_length + 1);
	return 0;
}

int for_each_listener(const char *filename, int (*visit)(const struct Address *, void *), void *context)
{
	FILE *file = fopen(filename, "r");
	char line[MAX_LINE_LENGTH];
	unsigned long line_number = 0;
	int status = 0;

	if (!file)
		return -1;

	while (fgets(line, sizeof(line), file)) {
		char *saveptr;
		char *directive;
		char *token;
		char *tail;
		struct Address address;

		++line_number;
		if (!strchr(line, '\n') && !feof(file)) {
			fprintf(stderr, "%s:%lu: configuration line too long\n", filename, line_number);
			status = -1;
			errno = EINVAL;
			break;
		}

		directive = strtok_r(line, " \t\r\n", &saveptr);
		if (!directive || strcmp(directive, "Listen") != 0)
			continue;

		token = strtok_r(NULL, " \t\r\n", &saveptr);
		tail = strtok_r(NULL, " \t\r\n", &saveptr);
		if (!token || (tail && tail[0] != '#') || parse_address(token, &address) < 0) {
			fprintf(stderr, "%s:%lu: invalid Listen address or port\n", filename, line_number);
			status = -1;
			errno = EINVAL;
			break;
		}

		if (visit(&address, context) < 0) {
			status = -1;
			break;
		}
	}

	if (status == 0 && ferror(file))
		status = -1;

	if (status < 0) {
		int error = errno;
		fclose(file);
		errno = error;
		return -1;
	}

	return fclose(file);
}

char *find_config_file(const char *argv0)
{
	const char *separator = strrchr(argv0, '/');
	const char name[] = "dummymail.conf";
	size_t directory_length = separator ? (size_t)(separator - argv0) + 1 : 0;
	char *adjacent = malloc(directory_length + sizeof(name));
	char *absolute;
	int error;

	if (!adjacent)
		return NULL;

	memcpy(adjacent, argv0, directory_length);
	memcpy(adjacent + directory_length, name, sizeof(name));
	absolute = realpath(adjacent, NULL);
	error = errno;
	free(adjacent);
	if (absolute)
		return absolute;

	if (error == ENOENT || error == ENOTDIR)
		return realpath("/etc/dummymail.conf", NULL);

	errno = error;
	return NULL;
}

static void *run_listener(void *argument)
{
	struct Address address = *(struct Address *)argument;

	free(argument);
	return generic_accept(&address);
}

static int spawn_listener(const struct Address *address, void *context)
{
	pth_attr_t attr = context;
	struct Address *copy = malloc(sizeof(*copy));

	if (!copy)
		return -1;

	*copy = *address;
	if (!pth_spawn(attr, run_listener, copy)) {
		free(copy);
		return -1;
	}

	pth_yield(NULL);
	return 0;
}

int do_parse_conf_file(pth_attr_t attr, const char *argv0)
{
	char *path = find_config_file(argv0);
	int status;

	if (!path) {
		perror("dummymail.conf");
		exit(4);
	}

	if (chdir(INCOMING) < 0) {
		perror("chdir");
		free(path);
		exit(3);
	}

	status = for_each_listener(path, spawn_listener, attr);
	free(path);
	return status;
}
