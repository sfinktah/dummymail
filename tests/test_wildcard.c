#define _POSIX_C_SOURCE 200809L

#include "smtp.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void check_route(const char *address, const char *domain, const char *mailbox)
{
    struct smtp_state state = {.phase = SMTP_AWAIT_RCPT};
    char line[SMTP_RECIPIENT_MAX + sizeof("RCPT TO:<>")];
    int length = snprintf(line, sizeof(line), "RCPT TO:<%s>", address);
    assert(length >= 0 && (size_t)length < sizeof(line));
    const char *reply = smtp_process_line(&state, line, length, NULL);
    if (domain) {
        assert(strncmp(reply, "250", 3) == 0);
        assert(strcmp(state.szTo, address) == 0);
        assert(strcmp(state.szHost, domain) == 0);
        assert(strcmp(state.szUser, mailbox) == 0);
    } else {
        assert(strncmp(reply, "550", 3) == 0);
        assert(state.szTo == NULL);
    }
    smtp_reset_message(&state);
}

int main(void)
{
    const char *domains[] = {"spamtrak.org", "isolated.spamtrak.org", "example.test"};
    const char *mailboxes[] = {
        "spamtrak.org/%", "spamtrak.org/sfinktah", "isolated.spamtrak.org/inbox",
        "example.test/%", "isolated.spamtrak.org/postmaster",
    };
    char spool[] = "/tmp/dummymail-wildcard-XXXXXX";
    int cwd = open(".", O_RDONLY | O_DIRECTORY);
    assert(cwd >= 0 && mkdtemp(spool) && chdir(spool) == 0);
    for (size_t i = 0; i < sizeof(domains) / sizeof(*domains); i++)
        assert(mkdir(domains[i], 0700) == 0);
    for (size_t i = 0; i < sizeof(mailboxes) / sizeof(*mailboxes); i++) {
        int fd = open(mailboxes[i], O_WRONLY | O_CREAT | O_EXCL, 0600);
        assert(fd >= 0 && close(fd) == 0);
    }

    check_route("sfinktah@spamtrak.org", "spamtrak.org", "sfinktah");
    check_route("sfinktah@dummymail.spamtrak.org", "spamtrak.org", "sfinktah");
    check_route("sfinktah@nested.branch.spamtrak.org", "spamtrak.org", "sfinktah");
    check_route("other@spamtrak.org", "spamtrak.org", "other");
    check_route("other@dummymail.spamtrak.org", "spamtrak.org", "other");
    check_route("inbox@isolated.spamtrak.org", "isolated.spamtrak.org", "inbox");
    check_route("other@isolated.spamtrak.org", NULL, NULL);
    check_route("other@example.test", "example.test", "other");
    check_route("other@branch.example.test", NULL, NULL);
    check_route("abuse@other.test", NULL, NULL);
    check_route("postmaster@isolated.spamtrak.org", "isolated.spamtrak.org", "postmaster");
    check_route("abuse@isolated.spamtrak.org", NULL, NULL);
    check_route("xmasterx@isolated.spamtrak.org", NULL, NULL);
    check_route("xabusex@isolated.spamtrak.org", NULL, NULL);
    check_route("abuse@branch.spamtrak.org", "spamtrak.org", "abuse");

    for (size_t i = 0; i < sizeof(mailboxes) / sizeof(*mailboxes); i++)
        assert(unlink(mailboxes[i]) == 0);
    for (size_t i = 0; i < sizeof(domains) / sizeof(*domains); i++)
        assert(rmdir(domains[i]) == 0);
    assert(fchdir(cwd) == 0 && close(cwd) == 0 && rmdir(spool) == 0);
    return 0;
}
