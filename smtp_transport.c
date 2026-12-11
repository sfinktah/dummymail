#include "smtp_transport.h"

#include <errno.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/time.h>

static int check_timeout(pth_event_t timeout)
{
    if (!timeout)
        return 0;

    pth_status_t status = pth_event_status(timeout);
    if (status == PTH_STATUS_OCCURRED) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (status == PTH_STATUS_FAILED) {
        errno = EIO;
        return -1;
    }

    /* A ready socket or buffered line may bypass Pth's event scheduler. */
    unsigned long type = pth_event_typeof(timeout);
    if (type & PTH_EVENT_FUNC) {
        int (*expired)(void *);
        void *argument;
        pth_time_t poll_interval;
        if (!pth_event_extract(timeout, &expired, &argument, &poll_interval)) {
            errno = EINVAL;
            return -1;
        }
        if (expired(argument)) {
            errno = ETIMEDOUT;
            return -1;
        }
    } else if (type & PTH_EVENT_TIME) {
        pth_time_t end, now;
        pth_event_extract(timeout, &end);
        if (gettimeofday(&now, NULL) < 0)
            return -1;
        if (now.tv_sec > end.tv_sec ||
            (now.tv_sec == end.tv_sec && now.tv_usec >= end.tv_usec)) {
            errno = ETIMEDOUT;
            return -1;
        }
    }
    return 0;
}

static ssize_t receive_chunk(int fd, char *buffer, size_t capacity,
    pth_event_t timeout)
{
    ssize_t received;
    do {
        if (check_timeout(timeout) < 0)
            return -1;
        received = pth_recv_ev(fd, buffer, capacity, 0, timeout);
    } while (received < 0 && errno == EINTR);
    int receive_error = errno;
    if (check_timeout(timeout) < 0)
        return -1;
    if (received < 0)
        errno = receive_error;
    return received;
}

enum smtp_line_result smtp_read_line(struct smtp_reader *reader, int fd,
    char *buffer, size_t capacity, size_t *length, pth_event_t timeout)
{
    enum smtp_line_result result = SMTP_LINE_OK;
    size_t used = 0;
    bool after_cr = false;
    bool has_input = false;

    *length = 0;
    if (!capacity) {
        errno = EINVAL;
        return SMTP_LINE_IO_ERROR;
    }
    buffer[0] = '\0';
    if (check_timeout(timeout) < 0)
        return errno == ETIMEDOUT ? SMTP_LINE_TIMEOUT : SMTP_LINE_IO_ERROR;

    for (;;) {
        if (reader->next == reader->end) {
            ssize_t received = receive_chunk(fd, reader->pending,
                sizeof(reader->pending), timeout);
            if (received < 0) {
                result = errno == ETIMEDOUT ? SMTP_LINE_TIMEOUT : SMTP_LINE_IO_ERROR;
                break;
            }
            if (received == 0) {
                result = has_input ? SMTP_LINE_INCOMPLETE : SMTP_LINE_EOF;
                break;
            }
            reader->next = 0;
            reader->end = (size_t)received;
        }

        unsigned char byte = reader->pending[reader->next++];
        if (byte == '\n')
            break;
        has_input = true;

        if (result != SMTP_LINE_OK)
            continue;
        if (after_cr || byte == '\0') {
            result = SMTP_LINE_INVALID;
        } else if (byte == '\r') {
            after_cr = true;
        } else if (used == capacity - 1) {
            result = SMTP_LINE_TOO_LONG;
        } else {
            buffer[used++] = (char)byte;
        }
    }

    if (result == SMTP_LINE_OK) {
        buffer[used] = '\0';
        *length = used;
    } else {
        buffer[0] = '\0';
    }
    return result;
}

int smtp_write_all(int fd, const void *buffer, size_t length, pth_event_t timeout)
{
    const char *pending = buffer;
    while (length) {
        if (check_timeout(timeout) < 0)
            return -1;
        ssize_t written = pth_send_ev(fd, pending, length, MSG_NOSIGNAL, timeout);
        int send_error = errno;
        if (check_timeout(timeout) < 0)
            return -1;
        if (written < 0) {
            errno = send_error;
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (written == 0) {
            errno = EPIPE;
            return -1;
        }
        pending += written;
        length -= (size_t)written;
    }
    return 0;
}
