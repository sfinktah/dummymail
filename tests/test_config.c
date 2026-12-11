#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "conf.h"

/* The tests use the synchronous config entry point without starting the daemon. */
void *generic_accept(void *argument)
{
	(void)argument;
	abort();
}

struct capture {
	struct Address addresses[4];
	size_t used;
};

static int save_address(const struct Address *address, void *argument)
{
	struct capture *capture = argument;

	assert(capture->used < sizeof(capture->addresses) / sizeof(capture->addresses[0]));
	capture->addresses[capture->used++] = *address;
	return 0;
}

static void write_config(const char *path, const char *contents)
{
	FILE *file = fopen(path, "w");

	assert(file);
	assert(fputs(contents, file) >= 0);
	assert(fclose(file) == 0);
}

int main(void)
{
	char directory[] = "/tmp/dummymail-config.XXXXXX";
	char executable[128];
	char configuration[128];
	struct capture capture = {0};
	char *resolved;

	assert(mkdtemp(directory));
	assert(snprintf(executable, sizeof(executable), "%s/dummymail", directory) > 0);
	assert(snprintf(configuration, sizeof(configuration), "%s/dummymail.conf", directory) > 0);

	write_config(configuration,
	             "# Sample settings\n"
	             "Listen 127.0.0.1:2525\n"
	             "  Listen [::1]:2526 # IPv6\n"
	             "Listen 2001:db8::1:2527\n"
	             "Listen ::1");
	resolved = find_config_file(executable);
	assert(resolved && strcmp(resolved, configuration) == 0);
	assert(for_each_listener(resolved, save_address, &capture) == 0);
	assert(capture.used == 4);
	assert(strcmp(capture.addresses[0].ip, "127.0.0.1") == 0);
	assert(capture.addresses[0].port == 2525);
	assert(strcmp(capture.addresses[1].ip, "::1") == 0);
	assert(capture.addresses[1].port == 2526);
	assert(strcmp(capture.addresses[2].ip, "2001:db8::1") == 0);
	assert(capture.addresses[2].port == 2527);
	assert(strcmp(capture.addresses[3].ip, "::1") == 0);
	assert(capture.addresses[3].port == 25);
	free(resolved);

	capture.used = 0;
	write_config(configuration, "Listen 127.0.0.1:invalid\n");
	assert(for_each_listener(configuration, save_address, &capture) == -1);
	assert(errno == EINVAL && capture.used == 0);
	write_config(configuration, "Listen service-with-a-long-name.example.test.internal\n");
	assert(for_each_listener(configuration, save_address, &capture) == -1);
	assert(errno == EINVAL && capture.used == 0);

	assert(unlink(configuration) == 0);
	assert(rmdir(directory) == 0);
	return 0;
}
