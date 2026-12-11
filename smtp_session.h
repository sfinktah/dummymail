#ifndef DUMMYMAIL_SMTP_SESSION_H
#define DUMMYMAIL_SMTP_SESSION_H

#include <stddef.h>
#include <sys/types.h>

int smtp_drop_privileges(uid_t user, gid_t group);
int smtp_peer_address(int fd, char *address, size_t capacity);

#endif
