#define _POSIX_C_SOURCE 200809L
#include "deliver_message.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void create_file(const char *path, const char *contents)
{
    FILE *file = fopen(path, "w");
    assert(file);
    assert(fputs(contents, file) >= 0);
    assert(fclose(file) == 0);
}

static void read_file(const char *path, char *output, size_t capacity)
{
    FILE *file = fopen(path, "r");
    assert(file);
    size_t length = fread(output, 1, capacity - 1, file);
    assert(feof(file));
    output[length] = '\0';
    assert(fclose(file) == 0);
}

static void expect_failure(const struct smtp_state *state, const char *reason)
{
    FILE *log = tmpfile();
    assert(log);
    int stderr_fd = dup(STDERR_FILENO);
    assert(stderr_fd >= 0 && fflush(stderr) == 0);
    assert(dup2(fileno(log), STDERR_FILENO) == STDERR_FILENO);
    assert(deliver_message(state) == -1);
    assert(fflush(stderr) == 0);
    assert(dup2(stderr_fd, STDERR_FILENO) == STDERR_FILENO);
    assert(close(stderr_fd) == 0);

    char output[1024];
    rewind(log);
    size_t length = fread(output, 1, sizeof(output) - 1, log);
    assert(feof(log));
    output[length] = '\0';
    assert(strstr(output, state->szTo));
    assert(strstr(output, reason));
    assert(fclose(log) == 0);
}

int main(void)
{
    char spool[] = "/tmp/dummymail-alias-XXXXXX";
    char outside[] = "/tmp/dummymail-outside-XXXXXX";
    assert(mkdtemp(spool) && mkdtemp(outside));
    assert(chdir(spool) == 0);
    assert(mkdir("spamtrak.org", 0700) == 0);
    assert(mkdir("mail", 0700) == 0);
    create_file("mail/sfinktah", "");
    char absolute_mailbox[128];
    assert(snprintf(absolute_mailbox, sizeof(absolute_mailbox), "%s/mail/sfinktah", spool) > 0);
    assert(symlink(absolute_mailbox, "sfinktah") == 0);
    assert(symlink("../sfinktah", "spamtrak.org/sfinktah") == 0);

    struct smtp_state state = {
        .szFrom = "sender@example.test",
        .szTo = "sfinktah@dummymail.spamtrak.org",
        .szHost = "spamtrak.org", .szUser = "sfinktah", .szRemoteIp = "127.0.0.1",
        .szMessage = "Subject: Alias test\n\nDirect alias delivered.\n"
    };
    assert(deliver_message(&state) == 0);
    char output[2048];
    read_file("mail/sfinktah", output, sizeof(output));
    assert(strstr(output, "Direct alias delivered.\n"));
    assert(strstr(output, "for <sfinktah@dummymail.spamtrak.org>"));

    assert(symlink("../missing", "spamtrak.org/dangling") == 0);
    strcpy(state.szUser, "dangling");
    expect_failure(&state, "resolve mailbox alias");

    create_file("mail/handler", "#!/bin/sh\nexit 0\n");
    assert(chmod("mail/handler", 0700) == 0);
    assert(symlink("../mail/handler", "spamtrak.org/executable") == 0);
    strcpy(state.szUser, "executable");
    expect_failure(&state, "mailbox target is not a regular non-executable file");

    char outside_mailbox[128];
    assert(snprintf(outside_mailbox, sizeof(outside_mailbox), "%s/mailbox", outside) > 0);
    create_file(outside_mailbox, "outside fixture\n");
    assert(symlink(outside_mailbox, "spamtrak.org/outside") == 0);
    strcpy(state.szUser, "outside");
    expect_failure(&state, "mailbox alias target is outside the mail spools");
    read_file(outside_mailbox, output, sizeof(output));
    assert(strcmp(output, "outside fixture\n") == 0);

    assert(unlink("spamtrak.org/outside") == 0);
    assert(unlink("spamtrak.org/executable") == 0);
    assert(unlink("spamtrak.org/dangling") == 0);
    assert(unlink("spamtrak.org/sfinktah") == 0);
    assert(unlink("sfinktah") == 0);
    assert(unlink("mail/sfinktah") == 0);
    assert(unlink("mail/handler") == 0);
    assert(rmdir("mail") == 0);
    assert(rmdir("spamtrak.org") == 0);
    assert(chdir("/") == 0);
    assert(rmdir(spool) == 0);
    assert(unlink(outside_mailbox) == 0);
    assert(rmdir(outside) == 0);
    return 0;
}
