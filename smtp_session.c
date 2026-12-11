#define _GNU_SOURCE
#include "smtp_session.h"

#include <errno.h>
#include <grp.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

int smtp_drop_privileges(uid_t user, gid_t group)
{
	const int started_root = geteuid() == 0;
	uid_t real_user, effective_user, saved_user;
	gid_t real_group, effective_group, saved_group;

	if (started_root) {
		int groups;

		if (user == 0 || group == 0 || user == (uid_t)-1 || group == (gid_t)-1) {
			errno = EINVAL;
			return -1;
		}

		if (setgroups(0, NULL) < 0 ||
		    setresgid(group, group, group) < 0 ||
		    setresuid(user, user, user) < 0)
			return -1;

		groups = getgroups(0, NULL);
		if (groups < 0)
			return -1;
		if (groups != 0) {
			errno = EPERM;
			return -1;
		}
	} else {
		user = getuid();
		group = getgid();
	}

	if (getresuid(&real_user, &effective_user, &saved_user) < 0 ||
	    getresgid(&real_group, &effective_group, &saved_group) < 0)
		return -1;

	if (!user || !group ||
	    real_user != user || effective_user != user || saved_user != user ||
	    real_group != group || effective_group != group || saved_group != group) {
		errno = EPERM;
		return -1;
	}

	return 0;
}

int smtp_peer_address(int fd, char *address, size_t capacity)
{
	struct sockaddr_storage peer;
	socklen_t peer_length = sizeof(peer);
	socklen_t address_length = capacity < NI_MAXHOST ? (socklen_t)capacity : NI_MAXHOST;
	int result;

	if (!address || !capacity) {
		errno = EINVAL;
		return -1;
	}

	if (getpeername(fd, (struct sockaddr *)&peer, &peer_length) < 0)
		return -1;

	if (peer.ss_family != AF_INET && peer.ss_family != AF_INET6) {
		errno = EAFNOSUPPORT;
		return -1;
	}

	result = getnameinfo((struct sockaddr *)&peer, peer_length, address, address_length,
	                     NULL, 0, NI_NUMERICHOST);
	if (result == 0)
		return 0;

	if (result != EAI_SYSTEM)
		errno = result == EAI_OVERFLOW ? ENOSPC : EINVAL;

	return -1;
}
