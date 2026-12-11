#include "smtp_transport.h"

#include <assert.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void make_pair(int fd[2])
{
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
}

static void close_pair(const int fd[2])
{
    assert(close(fd[0]) == 0);
    assert(close(fd[1]) == 0);
}

static void put(const int fd[2], const char *text, size_t length)
{
    assert(write(fd[1], text, length) == (ssize_t)length);
}

static void test_complete_lines(void)
{
    int fd[2];
    make_pair(fd);
    struct smtp_reader reader = {0};
    char line[8];
    size_t length;
    const char input[] = "first\r\nsecond\n\r\n";
    put(fd, input, sizeof(input) - 1);
    assert(shutdown(fd[1], SHUT_WR) == 0);

    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_OK);
    assert(length == 5 && strcmp(line, "first") == 0);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_OK);
    assert(length == 6 && strcmp(line, "second") == 0);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_OK);
    assert(length == 0 && line[0] == '\0');
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_EOF);
    close_pair(fd);
}

static void test_delimiter_at_chunk_boundary(void)
{
    int fd[2];
    make_pair(fd);
    struct smtp_reader reader = {0};
    char input[sizeof(reader.pending) + 1];
    char line[sizeof(reader.pending)];
    size_t length;

    memset(input, 'a', sizeof(input) - 2);
    input[sizeof(input) - 2] = '\r';
    input[sizeof(input) - 1] = '\n';
    put(fd, input, sizeof(input));

    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_OK);
    assert(length == sizeof(line) - 1);
    assert(memcmp(input, line, length) == 0);
    assert(line[length] == '\0');
    close_pair(fd);
}

static void test_lines_outside_reader_contract(void)
{
    int fd[2];
    make_pair(fd);
    struct smtp_reader reader = {0};
    char line[5];
    size_t length;
    const char input[] = "abcde\r\nq\0r\nq\rr\nnext\r\nlast";
    put(fd, input, sizeof(input) - 1);
    assert(shutdown(fd[1], SHUT_WR) == 0);

    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) ==
        SMTP_LINE_TOO_LONG);
    assert(length == 0 && line[0] == '\0');
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) ==
        SMTP_LINE_INVALID);
    assert(length == 0 && line[0] == '\0');
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) ==
        SMTP_LINE_INVALID);
    assert(length == 0 && line[0] == '\0');
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) ==
        SMTP_LINE_OK);
    assert(length == 4 && strcmp(line, "next") == 0);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) ==
        SMTP_LINE_INCOMPLETE);
    assert(length == 0 && line[0] == '\0');
    close_pair(fd);
}

static void test_line_timeout(void)
{
    int fd[2];
    make_pair(fd);
    struct smtp_reader reader = {0};
    char line[8];
    size_t length;
    pth_event_t timeout = pth_event(PTH_EVENT_TIME, pth_timeout(0, 20000));
    assert(timeout);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, timeout) ==
        SMTP_LINE_TIMEOUT);
    assert(length == 0);
    pth_event_free(timeout, PTH_FREE_THIS);
    close_pair(fd);
}

static void test_ready_socket_timeout(void)
{
    int fd[2];
    make_pair(fd);
    struct smtp_reader reader = {0};
    char line[8];
    size_t length;
    const char input[] = "first\r\nnext\r\n";
    put(fd, input, sizeof(input) - 1);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, NULL) == SMTP_LINE_OK);
    assert(reader.next < reader.end);

    pth_event_t timeout = pth_event(PTH_EVENT_TIME, pth_timeout(0, 0));
    assert(timeout);
    assert(smtp_read_line(&reader, fd[0], line, sizeof(line), &length, timeout) ==
        SMTP_LINE_TIMEOUT);
    assert(smtp_write_all(fd[0], "reply\r\n", 7, timeout) == -1);
    assert(errno == ETIMEDOUT);
    pth_event_free(timeout, PTH_FREE_THIS);
    close_pair(fd);
}

struct write_case {
    int fd;
    const char *expected;
    size_t length;
};

static void *read_reply(void *arg)
{
    struct write_case *test = arg;
    char buffer[521];
    size_t received = 0;

    while (received < test->length) {
        ssize_t count = pth_read(test->fd, buffer, sizeof(buffer));
        assert(count > 0 && (size_t)count <= test->length - received);
        assert(memcmp(buffer, test->expected + received, (size_t)count) == 0);
        received += (size_t)count;
    }
    assert(pth_read(test->fd, buffer, sizeof(buffer)) == 0);
    return NULL;
}

static void test_complete_write(void)
{
    int fd[2];
    make_pair(fd);
    int send_buffer = 4096;
    assert(setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &send_buffer,
        sizeof(send_buffer)) == 0);
    static char payload[128 * 1024];
    for (size_t i = 0; i < sizeof(payload); i++)
        payload[i] = (char)(i % 251);

    struct write_case test = {fd[1], payload, sizeof(payload)};
    pth_t observer = pth_spawn(PTH_ATTR_DEFAULT, read_reply, &test);
    assert(observer);
    pth_event_t timeout = pth_event(PTH_EVENT_TIME, pth_timeout(3, 0));
    assert(timeout);
    assert(smtp_write_all(fd[0], payload, sizeof(payload), timeout) == 0);
    assert(shutdown(fd[0], SHUT_WR) == 0);
    assert(pth_join(observer, NULL));
    pth_event_free(timeout, PTH_FREE_THIS);
    close_pair(fd);
}

static void test_disconnected_write(void)
{
    int fd[2];
    make_pair(fd);
    assert(close(fd[1]) == 0);
    assert(smtp_write_all(fd[0], "reply\r\n", 7, NULL) == -1);
    assert(errno == EPIPE);
    assert(close(fd[0]) == 0);
}

int main(void)
{
    assert(pth_init());
    test_complete_lines();
    test_delimiter_at_chunk_boundary();
    test_lines_outside_reader_contract();
    test_line_timeout();
    test_ready_socket_timeout();
    test_complete_write();
    test_disconnected_write();
    return 0;
}
