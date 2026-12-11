#define _POSIX_C_SOURCE 200809L
#include "deliver_message.h"
#include "smtp_deadline.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>

int main(void)
{
    char spool[] = "/tmp/dummymail-handler-XXXXXX";
    assert(mkdtemp(spool));
    assert(chdir(spool) == 0);
    assert(mkdir("example.test", 0700) == 0);
    FILE *program = fopen("example.test/slow", "w");
    assert(program);
    assert(fputs("#!/bin/sh\nsleep 30\n", program) >= 0);
    assert(fclose(program) == 0);
    assert(chmod("example.test/slow", 0700) == 0);

    assert(pth_init());
    struct smtp_deadline deadline;
    assert(smtp_deadline_init(&deadline, 3) == 0);
    assert(smtp_deadline_begin_transaction(&deadline, 1) == 0);
    const struct smtp_state state = {
        .szFrom = "sender@example.test", .szTo = "slow@example.test",
        .szUser = "slow", .szHost = "example.test", .szRemoteIp = "::1",
        .szMessage = "Subject: deadline test\n\nA message.\n", .deadline = &deadline
    };

    struct timespec before, after;
    assert(clock_gettime(CLOCK_MONOTONIC, &before) == 0);
    assert(deliver_message(&state) < 0);
    assert(clock_gettime(CLOCK_MONOTONIC, &after) == 0);
    assert(after.tv_sec - before.tv_sec < 4);
    struct timespec remaining;
    assert(smtp_deadline_remaining(&deadline, &remaining) == 0);
    assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    assert(pth_kill());
    assert(unlink("example.test/slow") == 0);
    assert(rmdir("example.test") == 0);
    assert(chdir("/") == 0);
    assert(rmdir(spool) == 0);
    return 0;
}
