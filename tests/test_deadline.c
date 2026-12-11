#include "smtp_deadline.h"
#include "smtp_transport.h"

#include <assert.h>
#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>

static void test_minimum_of_deadlines(void)
{
    struct smtp_deadline deadline;
    struct timespec remaining;

    assert(smtp_deadline_init(&deadline, 60) == 0);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
    assert(remaining.tv_sec >= 59);
    assert(smtp_deadline_begin_transaction(&deadline, 10) == 0);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
    assert(remaining.tv_sec <= 10);
    assert(smtp_deadline_begin_idle(&deadline, 2) == 0);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
    assert(remaining.tv_sec <= 2);

    smtp_deadline_end_idle(&deadline);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
    assert(remaining.tv_sec >= 9 && remaining.tv_sec <= 10);
    smtp_deadline_end_transaction(&deadline);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
    assert(remaining.tv_sec >= 59);
}

static void test_absolute_deadline_is_not_extended(void)
{
    struct smtp_deadline deadline;
    struct timespec remaining;

    assert(smtp_deadline_init(&deadline, 0) == 0);
    assert(smtp_deadline_begin_transaction(&deadline, 60) == 0);
    assert(smtp_deadline_begin_idle(&deadline, 60) == 0);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 0);
    assert(remaining.tv_sec == 0 && remaining.tv_nsec == 0);

    assert(smtp_deadline_init(&deadline, 60) == 0);
    assert(smtp_deadline_begin_transaction(&deadline, 0) == 0);
    assert(smtp_deadline_begin_idle(&deadline, 60) == 0);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 0);
    smtp_deadline_end_transaction(&deadline);
    assert(smtp_deadline_remaining(&deadline, &remaining) == 1);
}

static void test_event_wakes_scheduler(void)
{
    struct smtp_deadline deadline;
    assert(smtp_deadline_init(&deadline, 1) == 0);
    pth_event_t event = smtp_deadline_event(&deadline);
    assert(event);

    assert(pth_wait(event) == 1);
    assert(pth_event_status(event) == PTH_STATUS_OCCURRED);
    struct timespec remaining;
    assert(smtp_deadline_remaining(&deadline, &remaining) == 0);
    pth_event_free(event, PTH_FREE_THIS);
}

static void test_deadline_checks_already_buffered_input_and_ready_output(void)
{
    struct smtp_deadline deadline;
    assert(smtp_deadline_init(&deadline, 60) == 0);
    pth_event_t event = smtp_deadline_event(&deadline);
    assert(event);

    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    const char input[] = "first\r\nsecond\r\n";
    assert(write(sockets[1], input, sizeof(input) - 1) == (ssize_t)(sizeof(input) - 1));
    char line[16];
    size_t length;
    struct smtp_reader reader = {0};
    assert(smtp_read_line(&reader, sockets[0], line, sizeof(line), &length, event) ==
        SMTP_LINE_OK);
    assert(reader.next < reader.end);

    assert(smtp_deadline_begin_transaction(&deadline, 0) == 0);
    assert(smtp_read_line(&reader, sockets[0], line, sizeof(line), &length, event) ==
        SMTP_LINE_TIMEOUT);
    assert(pth_event_status(event) == PTH_STATUS_PENDING);
    assert(smtp_write_all(sockets[0], "reply\r\n", 7, event) == -1);
    assert(errno == ETIMEDOUT);
    assert(pth_event_status(event) == PTH_STATUS_PENDING);
    pth_event_free(event, PTH_FREE_THIS);
    assert(close(sockets[0]) == 0);
    assert(close(sockets[1]) == 0);
}

static void test_deadline_interrupts_blocked_reply(void)
{
    struct smtp_deadline deadline;
    assert(smtp_deadline_init(&deadline, 1) == 0);
    pth_event_t event = smtp_deadline_event(&deadline);
    assert(event);

    int sockets[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    int send_buffer = 4096;
    assert(setsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF, &send_buffer,
        sizeof(send_buffer)) == 0);
    static const char payload[128 * 1024] = {0};
    assert(smtp_write_all(sockets[0], payload, sizeof(payload), event) == -1);
    assert(errno == ETIMEDOUT);
    assert(pth_event_status(event) == PTH_STATUS_OCCURRED);
    pth_event_free(event, PTH_FREE_THIS);
    assert(close(sockets[0]) == 0);
    assert(close(sockets[1]) == 0);
}

int main(void)
{
    assert(pth_init());
    test_minimum_of_deadlines();
    test_absolute_deadline_is_not_extended();
    test_event_wakes_scheduler();
    test_deadline_checks_already_buffered_input_and_ready_output();
    test_deadline_interrupts_blocked_reply();
    return 0;
}
