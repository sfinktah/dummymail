#define _GNU_SOURCE
#include "deliver_message.h"
#include "smtp_deadline.h"
#include "mail_checks.h"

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
        /* Public SMTP has no trusted internal hops. Only the receiver may
           assert Authentication-Results here. DKIM saw the complete original.
           Preserve ARC and previous Received-SPF trace fields below ours. */
        if ((state->checks && state->checks->rbl && !strncasecmp(field, "X-SpamTrak-RBL-Result:", 22)) ||
            ((state->spf_result || state->dkim) &&
             !strncasecmp(field, "Authentication-Results:", sizeof("Authentication-Results:") - 1)) ||
            (state->spf_result && !strncasecmp(field, "X-SpamTrak-SPF-Result:", 22)) ||
            (state->dkim && !strncasecmp(field, "X-SpamTrak-DKIM-Result:", 23))) {
            field = end;
            continue;
        }
        if (!rewritten && strncasecmp(field, "From:", 5) == 0) {
            const char *value = field + 5;
            size_t length = end - value;
            if (fprintf(out, "X-Originally-From:%.*sX-Envelope-From: <%s>\n"
                             "X-SpamTrak-Tag: %s\nX-SpamTrak-RemoteIp: %s\n",
                        (int)length, value, state->szFrom, state->szTo, state->szRemoteIp) < 0)
                return -1;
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

    if (mail_write_results(out, state))
        return -1;
    if (state->checks && state->checks->rbl &&
        fprintf(out, "X-SpamTrak-RBL-Result: %d\n", state->nRblResult) < 0)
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

static int delivery_error(const struct smtp_state *state, const char *operation, int error)
{
    fprintf(stderr, "dummymail: delivery for <%s> via %s/%s: %s: %s\n",
            state->szTo ? state->szTo : "unknown",
            state->szHost, state->szUser, operation, strerror(error ? error : EIO));
    return -1;
}

static int wait_for_handler(pid_t child, const struct smtp_state *state)
{
    int status;
    for (;;) {
        pid_t waited = waitpid(child, &status, state->deadline ? WNOHANG : 0);
        if (waited == child) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
                return 0;
            if (WIFEXITED(status)) {
                fprintf(stderr, "dummymail: delivery for <%s> via %s/%s: handler exited with status %d\n",
                        state->szTo, state->szHost, state->szUser, WEXITSTATUS(status));
            } else if (WIFSIGNALED(status)) {
                fprintf(stderr, "dummymail: delivery for <%s> via %s/%s: handler ended on signal %d\n",
                        state->szTo, state->szHost, state->szUser, WTERMSIG(status));
            }
            return -1;
        }
        if (waited < 0 && errno != EINTR)
            return delivery_error(state, "wait for delivery handler", errno);
        if (!delivery_can_continue(state)) {
            (void)kill(-child, SIGKILL);
            do {
                waited = waitpid(child, &status, 0);
            } while (waited < 0 && errno == EINTR);
            return delivery_error(state, "delivery handler deadline", ETIMEDOUT);
        }
        if (state->deadline)
            pth_nap(pth_time(0, 50000));
    }
}

#ifndef SMTP_HANDLER_LIMIT
#define SMTP_HANDLER_LIMIT 8
#endif

static int deliver_to_handler(const char *path, const struct smtp_state *state)
{
    FILE *input = tmpfile();
    if (!input)
        return delivery_error(state, "create handler input", errno);

    pid_t child;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int result = -1;

    errno = 0;
    if (write_message(input, state) != 0 || fflush(input) != 0 || fseek(input, 0, SEEK_SET) != 0) {
        delivery_error(state, "prepare handler input", errno);
        goto done;
    }
    if (!delivery_can_continue(state)) {
        delivery_error(state, "delivery handler deadline", ETIMEDOUT);
        goto done;
    }

    int error = posix_spawn_file_actions_init(&actions);
    if (error != 0) {
        delivery_error(state, "initialize delivery handler file actions", error);
        goto done;
    }
    error = posix_spawnattr_init(&attributes);
    if (error != 0) {
        delivery_error(state, "initialize delivery handler attributes", error);
        goto destroy_actions;
    }

    int fd = fileno(input);
    char *const argv[] = { (char *)path, NULL };
    if ((error = posix_spawn_file_actions_adddup2(&actions, fd, STDIN_FILENO)) == 0 &&
        (fd == STDIN_FILENO || (error = posix_spawn_file_actions_addclose(&actions, fd)) == 0) &&
        (error = posix_spawnattr_setpgroup(&attributes, 0)) == 0 &&
        (error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP)) == 0 &&
        (error = posix_spawn(&child, path, &actions, &attributes, argv, environ)) == 0) {
        result = wait_for_handler(child, state);
    } else {
        delivery_error(state, "start delivery handler", error);
    }

    posix_spawnattr_destroy(&attributes);
destroy_actions:
    posix_spawn_file_actions_destroy(&actions);
done:
    fclose(input);
    return result;
}

static int write_mailbox(FILE *out, int directory, off_t previous_size,
                         int created_entry, const struct smtp_state *state)
{
    int fd = fileno(out);
    if (setvbuf(out, NULL, _IONBF, 0) != 0)
        return delivery_error(state, "configure mailbox stream", EIO);
    if (!delivery_can_continue(state))
        return delivery_error(state, "mailbox delivery deadline", ETIMEDOUT);

    const char *failure;
    int error;
    errno = 0;
    if (write_message(out, state) != 0 || fflush(out) != 0) {
        failure = "append to mailbox";
        error = errno;
    } else if (fsync(fd) != 0) {
        failure = "sync mailbox";
        error = errno;
    } else if (created_entry && fsync(directory) != 0) {
        failure = "sync mailbox directory";
        error = errno;
    } else if (!delivery_can_continue(state)) {
        failure = "mailbox delivery deadline";
        error = ETIMEDOUT;
    } else {
        return 0;
    }

    delivery_error(state, failure, error);
    if (ftruncate(fd, previous_size) != 0 || fsync(fd) != 0)
        delivery_error(state, "restore mailbox after failed append", errno);
    return -1;
}

static int append_to_mailbox(int directory, const char *mailbox, int create,
                             const struct smtp_state *state)
{
    int flags = O_WRONLY | O_APPEND | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
    int fd = openat(directory, mailbox, flags | (create ? O_CREAT : 0), 0600);
    if (fd < 0)
        return delivery_error(state, "open mailbox", errno);

    struct stat info;
    int result = -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        delivery_error(state, "lock mailbox", errno);
    } else if (fstat(fd, &info) != 0) {
        delivery_error(state, "inspect mailbox", errno);
    } else if (!S_ISREG(info.st_mode) || (info.st_mode & 0111)) {
        delivery_error(state, "mailbox target is not a regular non-executable file", EINVAL);
    } else {
        FILE *out = fdopen(fd, "a");
        if (!out) {
            delivery_error(state, "open mailbox stream", errno);
        } else {
            result = write_mailbox(out, directory, info.st_size, create, state);
            if (fclose(out) != 0)
                result = delivery_error(state, "close mailbox", errno);
            return result;
        }
    }
    close(fd);
    return result;
}

static int open_alias_parent(int directory, char **mailbox)
{
    char *component = *mailbox;
    char *slash;
    while ((slash = strchr(component, '/')) != NULL) {
        *slash = '\0';
        int next = openat(directory, component, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int error = errno;
        close(directory);
        if (next < 0) {
            errno = error;
            return -1;
        }
        directory = next;
        component = slash + 1;
    }
    *mailbox = component;
    return directory;
}

static int deliver_to_alias(const char *path, const struct smtp_state *state)
{
    char *target = realpath(path, NULL);
    if (!target)
        return delivery_error(state, "resolve mailbox alias", errno);

    const char *const spools[] = {".", "/var/mail", "/var/spool/mail"};
    int result = -1;
    for (size_t i = 0; i < sizeof(spools) / sizeof(spools[0]); i++) {
        char *root = realpath(spools[i], NULL);
        if (!root)
            continue;
        size_t size = strlen(root);
        if (strncmp(target, root, size) != 0 || target[size] != '/' || !target[size + 1]) {
            free(root);
            continue;
        }

        int directory = open(i == 0 ? "." : root, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int error = errno;
        free(root);
        if (directory >= 0) {
            char *mailbox = target + size + 1;
            /* Reopen beneath the allowed spool without following any new links. */
            directory = open_alias_parent(directory, &mailbox);
            error = errno;
            if (directory >= 0) {
                result = append_to_mailbox(directory, mailbox, 0, state);
                close(directory);
                free(target);
                return result;
            }
        }
        free(target);
        return delivery_error(state, "open mailbox alias directory", error);
    }

    free(target);
    return delivery_error(state, "mailbox alias target is outside the mail spools", EPERM);
}

int deliver_message(const struct smtp_state *state)
{
    if (!state->szFrom || !state->szTo || !state->szRemoteIp ||
        !state->szHost[0] || !state->szUser[0])
        return delivery_error(state, "missing envelope or mailbox", EINVAL);
    if (!delivery_can_continue(state))
        return delivery_error(state, "delivery deadline", ETIMEDOUT);

    int directory = open(state->szHost, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0)
        return delivery_error(state, "open virtual domain directory", errno);

    char path[2 * SMTP_RECIPIENT_MAX + 2];
    snprintf(path, sizeof(path), "%s/%s", state->szHost, state->szUser);
    struct stat info;
    int result;
    if (fstatat(directory, state->szUser, &info, AT_SYMLINK_NOFOLLOW) != 0) {
        int error = errno;
        if (error == ENOENT)
            result = append_to_mailbox(directory, state->szUser, 1, state);
        else
            result = delivery_error(state, "inspect delivery target", error);
    } else if (S_ISLNK(info.st_mode)) {
        result = deliver_to_alias(path, state);
    } else if (!S_ISREG(info.st_mode)) {
        result = delivery_error(state, "delivery target is not a regular file or mailbox alias", EINVAL);
    } else if (info.st_mode & 0111) {
        /* GNU Pth schedules cooperatively. Reserve before any yielding work. */
        static unsigned active_handlers;
        if (active_handlers >= SMTP_HANDLER_LIMIT) {
            result = delivery_error(state, "delivery handler limit", EAGAIN);
        } else {
            active_handlers++;
            result = deliver_to_handler(path, state);
            active_handlers--;
        }
    } else {
        result = append_to_mailbox(directory, state->szUser, 0, state);
    }
    close(directory);
    return result;
}
