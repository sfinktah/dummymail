#define _POSIX_C_SOURCE 200809L
#include "deliver_message.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int calls;
static int outcome;
static const char *expected_sender;
static const char *expected_content;

static int capture_delivery(const struct smtp_state *state)
{
    ++calls;
    assert(strcmp(state->szFrom, expected_sender) == 0);
    assert(strcmp(state->szTo, "recipient@example.test") == 0);
    assert(strcmp(state->szMessage, expected_content) == 0);
    return outcome;
}

static const char *send_line(struct smtp_state *state, const char *line, smtp_delivery_fn deliver)
{
    char buffer[256];
    assert(strlen(line) < sizeof(buffer));
    strcpy(buffer, line);
    return smtp_process_line(state, buffer, strlen(buffer), deliver);
}

static void expect_reply(struct smtp_state *state, const char *line,
                         const char *code, smtp_delivery_fn deliver)
{
    const char *reply = send_line(state, line, deliver);
    assert(reply && strncmp(reply, code, 3) == 0);
}

static void write_fixture(const char *path, const char *contents)
{
    FILE *file = fopen(path, "w");
    assert(file);
    assert(fputs(contents, file) >= 0);
    assert(fclose(file) == 0);
}

static void read_fixture(const char *path, char *contents, size_t capacity)
{
    FILE *file = fopen(path, "r");
    assert(file);
    const size_t length = fread(contents, 1, capacity - 1, file);
    assert(feof(file));
    contents[length] = '\0';
    assert(fclose(file) == 0);
}

static void check_transactions(void)
{
    struct smtp_state state = {.szRemoteIp = "127.0.0.1"};
    expect_reply(&state, "EHLO localhost", "250", capture_delivery);
    expect_reply(&state, "DATA", "503", capture_delivery);
    expect_reply(&state, "MAIL FROM:<first@example.test>", "250", capture_delivery);
    expect_reply(&state, "MAIL FROM:<second@example.test>", "250", capture_delivery);
    expect_reply(&state, "RCPT TO:<recipient@example.test>", "250", capture_delivery);
    expect_reply(&state, "DATA", "354", capture_delivery);
    assert(!send_line(&state, "Subject: first", capture_delivery));
    assert(!send_line(&state, "", capture_delivery));
    assert(!send_line(&state, "..greeting", capture_delivery));
    assert(calls == 0);
    expected_sender = "second@example.test";
    expected_content = "Subject: first\n\n.greeting\n";
    expect_reply(&state, ".", "250", capture_delivery);
    assert(calls == 1);
    assert(state.phase == SMTP_AWAIT_MAIL);
    assert(!state.szMessage && !state.szFrom && !state.szTo && !state.nMessageLen);

    expect_reply(&state, "MAIL FROM:<reset@example.test>", "250", capture_delivery);
    expect_reply(&state, "RCPT TO:<recipient@example.test>", "250", capture_delivery);
    expect_reply(&state, "RSET", "250", capture_delivery);
    expect_reply(&state, "DATA", "503", capture_delivery);
    expect_reply(&state, "MAIL FROM:<>", "250", capture_delivery);
    expect_reply(&state, "RCPT TO:<recipient@example.test>", "250", capture_delivery);
    expect_reply(&state, "DATA", "354", capture_delivery);
    assert(!send_line(&state, "second message", capture_delivery));
    expected_sender = "";
    expected_content = "second message\n";
    outcome = -1;
    expect_reply(&state, ".", "451", capture_delivery);
    assert(calls == 2);
    assert(state.phase == SMTP_AWAIT_MAIL);
    assert(!state.szMessage && !state.szFrom && !state.szTo && !state.nMessageLen);
    smtp_reset_message(&state);
}

static void check_delivery(void)
{
    char output[4096];
    struct smtp_state state = {
        .szFrom = "sender@example.test", .szTo = "recipient@example.test",
        .szRemoteIp = "2001:db8::9", .szUser = "recipient", .szHost = "example.test"
    };
    state.szMessage = "Subject: original\n\nFrom: this is body text\nFrom envelope\n";
    assert(deliver_message(&state) == 0);
    read_fixture("example.test/recipient", output, sizeof(output));
    assert(strstr(output, "Subject: original\n\nFrom: this is body text\n>From envelope\n"));
    assert(!strstr(output, "X-Originally-From:"));
    assert(strstr(output, "2001:db8::9"));

    state.szMessage = "From: Alice\n <alice@example.test>\n"
        "Reply-To: existing@example.test\nSubject: second\n\nBody remains.\n";
    assert(deliver_message(&state) == 0);
    read_fixture("example.test/recipient", output, sizeof(output));
    assert(strstr(output, "X-Originally-From: Alice\n <alice@example.test>\n"));
    assert(strstr(output, "Reply-To: existing@example.test\n"));
    assert(!strstr(output, "Reply-To: Alice"));
    assert(strstr(output, "Subject: second\n\nBody remains.\n"));

    state.szMessage = "From: Original\n <sender@example.test>\nSubject: header only\n";
    assert(deliver_message(&state) == 0);
    read_fixture("example.test/recipient", output, sizeof(output));
    assert(strstr(output, "\nX-Originally-From: Original\n <sender@example.test>\n"));
    assert(strstr(output, "\nSubject: header only\n\n"));
    assert(!strstr(output, "\n\nFrom: Original"));

    state.szMessage = "From: body-like first line\nAnd an ordinary paragraph.\n\nSecond paragraph.\n";
    assert(deliver_message(&state) == 0);
    read_fixture("example.test/recipient", output, sizeof(output));
    assert(strstr(output, "\n\nFrom: body-like first line\nAnd an ordinary paragraph.\n\nSecond paragraph.\n"));

    assert(mkdir("example.test/unavailable", 0700) == 0);
    strcpy(state.szUser, "unavailable");
    assert(deliver_message(&state) == -1);
    assert(rmdir("example.test/unavailable") == 0);

    write_fixture("example.test/handler", "#!/bin/sh\ncat > capture\n");
    assert(chmod("example.test/handler", 0700) == 0);
    strcpy(state.szUser, "handler");
    state.szMessage = "\nBody remains.\n";
    assert(deliver_message(&state) == 0);
    read_fixture("capture", output, sizeof(output));
    assert(strstr(output, "Body remains.\n"));
    write_fixture("example.test/handler", "#!/bin/sh\nexit 1\n");
    assert(deliver_message(&state) == -1);
    assert(unlink("example.test/handler") == 0);
    assert(unlink("capture") == 0);
}

static void check_reply_to(void)
{
    static const struct {
        char *message;
        const char *expected;
    } cases[] = {
        {"reply-to: first@example.test\nSubject: before\nFrom: Alice <a@example.test>\n\nBody\n",
         "reply-to: first@example.test\n"},
        {"From: Alice <a@example.test>\nSubject: after\n"
         "Reply-to: Support Team\n\t<support@example.test>,\n backup@example.test\n\nBody\n",
         "Reply-to: Support Team\n\t<support@example.test>,\n backup@example.test\n"},
        {"Subject: middle\nREPLY-TO:upper@example.test\nFrom: Alice <a@example.test>\n\nBody\n",
         "REPLY-TO:upper@example.test\n"},
        {"From: Alice <a@example.test>\nSubject: header only\nrEpLy-To:\n <last@example.test>\n",
         "rEpLy-To:\n <last@example.test>\n"},
        /* A suffix, continuation or body line is not a Reply-To field. */
        {"From: Alice <a@example.test>\nX-Reply-To: unrelated@example.test\n"
         "Subject: folded\n Reply-To: continuation@example.test\n\nReply-to: body@example.test\n",
         "Reply-To: Alice <a@example.test>\n"}
    };
    struct smtp_state state = {
        .szFrom = "sender@example.test", .szTo = "recipient@example.test",
        .szRemoteIp = "127.0.0.1", .szUser = "recipient", .szHost = "example.test"
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        char output[4096];
        write_fixture("example.test/recipient", "");
        state.szMessage = cases[i].message;
        assert(deliver_message(&state) == 0);
        read_fixture("example.test/recipient", output, sizeof(output));
        const char *boundary = strstr(output, "\n\n");
        assert(boundary && strstr(output, "\nX-Originally-From: Alice <a@example.test>\n"));
        unsigned count = 0;
        for (const char *line = output; line < boundary; line = strchr(line, '\n') + 1) {
            if (strncasecmp(line, "Reply-To:", sizeof("Reply-To:") - 1) == 0) {
                assert(!strncmp(line, cases[i].expected, strlen(cases[i].expected)));
                count++;
            }
        }
        assert(count == 1);
    }
}

int main(void)
{
    char directory[] = "/tmp/dummymail-smtp-XXXXXX";
    assert(mkdtemp(directory));
    assert(chdir(directory) == 0);
    assert(mkdir("example.test", 0700) == 0);
    write_fixture("example.test/recipient", "");
    check_transactions();
    check_delivery();
    check_reply_to();
    assert(unlink("example.test/recipient") == 0);
    assert(rmdir("example.test") == 0);
    assert(chdir("/") == 0);
    assert(rmdir(directory) == 0);
    return 0;
}
