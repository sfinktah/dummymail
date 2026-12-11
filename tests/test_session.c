#define _GNU_SOURCE
#include "smtp_session.h"

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <grp.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define TEST_USER ((uid_t)65534)
#define TEST_GROUP ((gid_t)65534)

static void assert_identity(uid_t user, gid_t group)
{
	uid_t real_user, effective_user, saved_user;
	gid_t real_group, effective_group, saved_group;

	assert(getresuid(&real_user, &effective_user, &saved_user) == 0);
	assert(getresgid(&real_group, &effective_group, &saved_group) == 0);
	assert(real_user == user && effective_user == user && saved_user == user);
	assert(real_group == group && effective_group == group && saved_group == group);
}

static void run_isolated(void (*test)(void))
{
	pid_t child = fork();
	int status;

	assert(child >= 0);
	if (!child) {
		test();
		_exit(0);
	}

	assert(waitpid(child, &status, 0) == child);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void check_privilege_drop(void)
{
	const gid_t groups[] = { 0, TEST_GROUP };

	assert(smtp_drop_privileges(0, TEST_GROUP) == -1 && errno == EINVAL);
	assert(smtp_drop_privileges(TEST_USER, 0) == -1 && errno == EINVAL);
	assert(setgroups(sizeof(groups) / sizeof(groups[0]), groups) == 0);
	assert(smtp_drop_privileges(TEST_USER, TEST_GROUP) == 0);
	assert_identity(TEST_USER, TEST_GROUP);
	assert(getgroups(0, NULL) == 0);
}

static void check_saved_identity(void)
{
	assert(setresgid(TEST_GROUP, TEST_GROUP, TEST_GROUP) == 0);
	assert(setresuid(TEST_USER, TEST_USER, 0) == 0);
	assert(smtp_drop_privileges(TEST_USER, TEST_GROUP) == -1 && errno == EPERM);
}

static void check_mismatched_group(void)
{
	assert(setresgid(TEST_GROUP, TEST_GROUP, 0) == 0);
	assert(setresuid(TEST_USER, TEST_USER, TEST_USER) == 0);
	assert(smtp_drop_privileges(TEST_USER, TEST_GROUP) == -1 && errno == EPERM);
}

static void check_plain_user(void)
{
	const uid_t user = getuid();
	const gid_t group = getgid();

	assert(smtp_drop_privileges(TEST_USER, TEST_GROUP) == 0);
	assert_identity(user, group);
}

static void check_peer(int family, struct sockaddr *loopback, socklen_t length, const char *numeric)
{
	struct sockaddr_storage bound;
	socklen_t bound_length = sizeof(bound);
	int listener = socket(family, SOCK_STREAM, 0);
	int client, peer;
	char name[NI_MAXHOST];
	char short_name[1];

	assert(listener >= 0);
	assert(bind(listener, loopback, length) == 0);
	assert(listen(listener, 1) == 0);
	assert(getsockname(listener, (struct sockaddr *)&bound, &bound_length) == 0);

	client = socket(family, SOCK_STREAM, 0);
	assert(client >= 0);
	assert(connect(client, (struct sockaddr *)&bound, bound_length) == 0);
	peer = accept(listener, NULL, NULL);
	assert(peer >= 0);

	assert(smtp_peer_address(peer, name, sizeof(name)) == 0);
	assert(strcmp(name, numeric) == 0);
	assert(smtp_peer_address(peer, short_name, sizeof(short_name)) == -1 && errno == ENOSPC);
	assert(smtp_peer_address(peer, name, 0) == -1 && errno == EINVAL);

	assert(close(peer) == 0);
	assert(close(client) == 0);
	assert(close(listener) == 0);
}

int main(void)
{
	struct sockaddr_in ipv4 = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK)
	};
	struct sockaddr_in6 ipv6 = {
		.sin6_family = AF_INET6,
		.sin6_addr = IN6ADDR_LOOPBACK_INIT
	};

	if (geteuid() == 0) {
		run_isolated(check_privilege_drop);
		run_isolated(check_saved_identity);
		run_isolated(check_mismatched_group);
		puts("Checked actual root credential changes and saved identity rejection.");
	} else {
		run_isolated(check_plain_user);
		puts("Checked ordinary unprivileged credentials.");
	}

	check_peer(AF_INET, (struct sockaddr *)&ipv4, sizeof(ipv4), "127.0.0.1");
	check_peer(AF_INET6, (struct sockaddr *)&ipv6, sizeof(ipv6), "::1");
	puts("Checked IPv4 and IPv6 peer addresses.");
	return 0;
}
