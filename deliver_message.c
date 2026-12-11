#define _POSIX_C_SOURCE 200809L
#include "deliver_message.h"
#include "smtp_deadline.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static const char *find_header_end(const char *message)
{
    /* A message may end after its headers without an empty separator line. */
    const char *line = message;
    while (*line) {
        if (*line == '\n')
            return line;
        const char *end = strchr(line, '\n');
        if (!end)
            return NULL;

        if (*line == ' ' || *line == '\t') {
            if (line == message)
                return NULL;
        } else {
            const char *colon = memchr(line, ':', end - line);
            if (!colon || colon == line)
                return NULL;
            for (const unsigned char *byte = (const unsigned char *)line;
                 byte < (const unsigned char *)colon; byte++) {
                if (*byte < 33 || *byte > 126)
                    return NULL;
            }
        }
        line = end + 1;
    }
    return line;
}

static const char *field_end(const char *field, const char *header_end)
{
    const char *last = field;
    do {
        const char *end = memchr(last, '\n', header_end - last);
        last = end ? end + 1 : header_end;
    } while (last < header_end && (*last == ' ' || *last == '\t'));
    return last;
}

static int write_fields(FILE *out, const struct smtp_state *state,
                        const char *message, const char *header_end)
{
    int has_reply_to = 0;
    for (const char *field = message; field < header_end; field = field_end(field, header_end)) {
        if (strncasecmp(field, "Reply-To:", 9) == 0)
            has_reply_to = 1;
    }

    int rewritten = 0;
    for (const char *field = message; field < header_end;) {
        const char *end = field_end(field, header_end);
        if (!rewritten && strncasecmp(field, "From:", 5) == 0) {
            const char *value = field + 5;
            size_t length = end - value;
            if (fprintf(out, "X-Originally-From:%.*sX-Envelope-From: <%s>\n"
                             "X-SpamTrak-Tag: %s\nX-SpamTrak-RemoteIp: %s\n",
                        (int)length, value, state->szFrom, state->szTo, state->szRemoteIp) < 0)
                return -1;
#ifdef RBL
            if (fprintf(out, "X-SpamTrak-RBL-Result: %d\n", state->nRblResult) < 0)
                return -1;
#endif
            if (!has_reply_to && strcmp(state->szHost, "streetfx.com.au") != 0 &&
                fprintf(out, "Reply-To:%.*s", (int)length, value) < 0)
                return -1;
            if (fprintf(out, "From: \"[%s]\" <%s>\n", state->szTo, state->szTo) < 0)
                return -1;
            rewritten = 1;
        } else if (fwrite(field, 1, end - field, out) != (size_t)(end - field)) {
            return -1;
        }
        field = end;
    }
    return 0;
}

static int write_body(FILE *out, const char *body)
{
    for (const char *line = body; *line;) {
        const char *content = line + strspn(line, ">");
        if (strncmp(content, "From ", 5) == 0 && fputc('>', out) == EOF)
            return -1;
        const char *end = strchr(line, '\n');
        size_t length = end ? (size_t)(end + 1 - line) : strlen(line);
        if (fwrite(line, 1, length, out) != length)
            return -1;
        if (!end && fputc('\n', out) == EOF)
            return -1;
        line += length;
    }
    return fputc('\n', out) == EOF ? -1 : 0;
}

static int write_message(FILE *out, const struct smtp_state *state)
{
    time_t now = time(NULL);
    struct tm local;
    char mbox_date[64], trace_date[64];
    if (!localtime_r(&now, &local) ||
        !strftime(mbox_date, sizeof(mbox_date), "%a %b %d %H:%M:%S %Y", &local) ||
        !strftime(trace_date, sizeof(trace_date), "%a, %d %b %Y %H:%M:%S %z", &local))
        return -1;

    if (fprintf(out, "From %s %s\nReceived: from %s (%s [%s])\n"
                     " \tby localhost\n \tfor <%s>; %s\n",
                *state->szFrom ? state->szFrom : "Unknown", mbox_date,
                state->szRemoteIp, state->szRemoteIp, state->szRemoteIp,
                state->szTo, trace_date) < 0)
        return -1;

    const char *message = state->szMessage ? state->szMessage : "";
    const char *header_end = find_header_end(message);
    const char *body = message;
    if (header_end) {
        if (write_fields(out, state, message, header_end) != 0)
            return -1;
        body = *header_end == '\n' ? header_end + 1 : header_end;
    }
    if (fputc('\n', out) == EOF)
        return -1;
    return write_body(out, body);
}

static int delivery_can_continue(const struct smtp_state *state)
{
    struct timespec remaining;
    return !state->deadline || smtp_deadline_remaining(state->deadline, &remaining) > 0;
}

static int wait_for_handler(pid_t child, const struct smtp_state *state)
{
    int status;
    for (;;) {
        pid_t waited = waitpid(child, &status, state->deadline ? WNOHANG : 0);
        if (waited == child)
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
        if (waited < 0 && errno != EINTR)
            return -1;
        if (!delivery_can_continue(state)) {
            (void)kill(-child, SIGKILL);
            do {
                waited = waitpid(child, &status, 0);
            } while (waited < 0 && errno == EINTR);
            return -1;
        }
        if (state->deadline)
            pth_nap(pth_time(0, 50000));
    }
}

static int deliver_to_handler(const char *path, const struct smtp_state *state)
{
    FILE *input = tmpfile();
    if (!input)
        return -1;

    pid_t child;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int result = -1;
    if (write_message(input, state) != 0 || fflush(input) != 0 ||
        fseek(input, 0, SEEK_SET) != 0 || !delivery_can_continue(state))
        goto done;
    if (posix_spawn_file_actions_init(&actions) != 0)
        goto done;
    if (posix_spawnattr_init(&attributes) != 0)
        goto destroy_actions;

    int fd = fileno(input);
    char *const argv[] = { (char *)path, NULL };
    if (posix_spawn_file_actions_adddup2(&actions, fd, STDIN_FILENO) == 0 &&
        (fd == STDIN_FILENO || posix_spawn_file_actions_addclose(&actions, fd) == 0) &&
        posix_spawnattr_setpgroup(&attributes, 0) == 0 &&
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP) == 0 &&
        posix_spawn(&child, path, &actions, &attributes, argv, environ) == 0)
        result = wait_for_handler(child, state);

    posix_spawnattr_destroy(&attributes);
destroy_actions:
    posix_spawn_file_actions_destroy(&actions);
done:
    fclose(input);
    return result;
}

static int append_to_mailbox(int directory, const struct smtp_state *state)
{
    int fd = openat(directory, state->szUser,
                    O_WRONLY | O_APPEND | O_CREAT | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;

    struct stat info;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0 || fstat(fd, &info) != 0 ||
        !S_ISREG(info.st_mode) || (info.st_mode & 0111)) {
        close(fd);
        return -1;
    }
    FILE *out = fdopen(fd, "a");
    if (!out) {
        close(fd);
        return -1;
    }

    int result = -1;
    if (setvbuf(out, NULL, _IONBF, 0) == 0) {
        if (delivery_can_continue(state) && write_message(out, state) == 0 &&
            fflush(out) == 0 && fsync(fd) == 0 && fsync(directory) == 0 &&
            delivery_can_continue(state)) {
            result = 0;
        } else {
            /* Keep the previous mailbox contents if this append failed. */
            if (ftruncate(fd, info.st_size) == 0)
                (void)fsync(fd);
        }
    }
    if (fclose(out) != 0)
        result = -1;
    return result;
}

int deliver_message(const struct smtp_state *state)
{
    if (!state->szFrom || !state->szTo || !state->szRemoteIp ||
        !state->szHost[0] || !state->szUser[0] || !delivery_can_continue(state))
        return -1;

    int directory = open(state->szHost, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0)
        return -1;

    struct stat info;
    int result;
    if (fstatat(directory, state->szUser, &info, AT_SYMLINK_NOFOLLOW) == 0 && (info.st_mode & 0111)) {
        char path[2 * SMTP_RECIPIENT_MAX + 2];
        snprintf(path, sizeof(path), "%s/%s", state->szHost, state->szUser);
        result = S_ISREG(info.st_mode) ? deliver_to_handler(path, state) : -1;
    } else {
        result = append_to_mailbox(directory, state);
    }
    close(directory);
    return result;
}
