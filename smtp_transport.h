#ifndef DUMMYMAIL_SMTP_TRANSPORT_H
#define DUMMYMAIL_SMTP_TRANSPORT_H

#include <stddef.h>
#include <pth.h>

struct smtp_reader {
    char pending[1024];
    size_t next;
    size_t end;
};

enum smtp_line_result {
    SMTP_LINE_OK,
    SMTP_LINE_EOF,
    SMTP_LINE_INVALID,
    SMTP_LINE_TOO_LONG,
    SMTP_LINE_INCOMPLETE,
    SMTP_LINE_TIMEOUT,
    SMTP_LINE_IO_ERROR
};

/*
 * Start with a zero-initialized reader for each connection. A complete line
 * ends at LF, with an optional preceding CR. The successful length excludes
 * that delimiter and the output is NUL-terminated. Invalid and oversized
 * lines are discarded through LF so the next read starts at a line boundary.
 * A timeout or I/O error makes the connection unusable.
 *
 * These functions borrow the optional Pth event. The caller owns it.
 */
enum smtp_line_result smtp_read_line(struct smtp_reader *reader, int fd,
    char *buffer, size_t capacity, size_t *length, pth_event_t timeout);

/* Send every byte unless a socket error or timeout makes progress impossible. */
int smtp_write_all(int fd, const void *buffer, size_t length, pth_event_t timeout);

#endif
