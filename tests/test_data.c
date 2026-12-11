#include "smtp.h"

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

static bool fail_allocation;
static unsigned int failed_allocations;

void *__real_realloc(void *pointer, size_t size);

void *__wrap_realloc(void *pointer, size_t size)
{
    if (fail_allocation) {
        ++failed_allocations;
        errno = ENOMEM;
        return NULL;
    }
    return __real_realloc(pointer, size);
}

static int capture_delivery(const struct smtp_state *state)
{
    assert(strcmp(state->szMessage, ".first\n\nsecond\n") == 0);
    assert(state->nMessageLen == sizeof(".first\n\nsecond\n") - 1);
    assert(state->message_wire_length == state->nMessageLen + 3);
    return 0;
}

static int capture_full_delivery(const struct smtp_state *state)
{
    assert(state->message_wire_length == SMTP_MAX_MESSAGE_SIZE);
    assert(state->nMessageLen == SMTP_MAX_MESSAGE_SIZE - SMTP_MAX_MESSAGE_SIZE / 512);
    assert(state->szMessage[0] == 'x');
    assert(state->szMessage[state->nMessageLen - 1] == '\n');
    assert(state->szMessage[state->nMessageLen] == '\0');
    return 0;
}

static int unexpected_delivery(const struct smtp_state *state)
{
    (void)state;
    assert(!"rejected DATA must never reach delivery");
    return -1;
}

static void expect_final_reply(struct smtp_state *state, const char *code, smtp_delivery_fn deliver)
{
    char dot[] = ".";
    const char *reply = smtp_process_line(state, dot, 1, deliver);
    assert(reply && strncmp(reply, code, 3) == 0);
    assert(state->phase == SMTP_AWAIT_MAIL);
    assert(state->message_error == SMTP_DATA_OK);
    assert(state->nMessageLen == 0);
    assert(state->message_wire_length == 0);
    assert(state->message_capacity == 0);
    assert(!state->szMessage);
}

static void test_text_and_wire_accounting(void)
{
    struct smtp_state state = {.phase = SMTP_RECEIVING_DATA};
    char first[] = "..first";
    char blank[] = "";
    char second[] = "second";
    assert(!smtp_process_line(&state, first, sizeof(first) - 1, capture_delivery));
    assert(state.message_wire_length == 8);
    assert(!smtp_process_line(&state, blank, 0, capture_delivery));
    assert(state.message_wire_length == 10);
    assert(!smtp_process_line(&state, second, sizeof(second) - 1, capture_delivery));
    assert(state.message_wire_length == 18);
    expect_final_reply(&state, "250", capture_delivery);
}

static void fill_records(struct smtp_state *state, size_t records)
{
    char line[511];
    memset(line, 'x', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    unsigned int growth_operations = 0;
    for (size_t i = 0; i < records; ++i) {
        size_t capacity = state->message_capacity;
        assert(!smtp_process_line(state, line, sizeof(line) - 1, unexpected_delivery));
        assert(state->message_error == SMTP_DATA_OK);
        if (state->message_capacity > capacity)
            ++growth_operations;
    }
    assert(state->message_wire_length == records * 512);
    assert(state->message_capacity <= SMTP_MAX_MESSAGE_SIZE);
    assert(growth_operations <= 12);
}

static void test_exact_size_limit(void)
{
    struct smtp_state state = {.phase = SMTP_RECEIVING_DATA};
    fill_records(&state, SMTP_MAX_MESSAGE_SIZE / 512);
    expect_final_reply(&state, "250", capture_full_delivery);
}

static void test_excess_size_is_rejected(void)
{
    struct smtp_state state = {.phase = SMTP_RECEIVING_DATA};
    fill_records(&state, SMTP_MAX_MESSAGE_SIZE / 512 - 1);

    char last[510];
    memset(last, 'y', sizeof(last) - 1);
    last[sizeof(last) - 1] = '\0';
    assert(!smtp_process_line(&state, last, sizeof(last) - 1, unexpected_delivery));
    assert(state.message_wire_length == SMTP_MAX_MESSAGE_SIZE - 1);

    char blank[] = "";
    assert(!smtp_process_line(&state, blank, 0, unexpected_delivery));
    assert(state.message_error == SMTP_DATA_TOO_LARGE);
    assert(!state.szMessage);
    assert(state.phase == SMTP_RECEIVING_DATA);
    expect_final_reply(&state, "552", unexpected_delivery);
}

static void test_invalid_line_drains_until_end(void)
{
    struct smtp_state state = {.phase = SMTP_RECEIVING_DATA};
    char line[] = "mail content";
    assert(!smtp_process_line(&state, line, sizeof(line) - 1, unexpected_delivery));
    assert(state.szMessage);

    smtp_discard_data(&state, SMTP_DATA_BAD_LINE);
    smtp_discard_data(&state, SMTP_DATA_TOO_LARGE);
    assert(state.message_error == SMTP_DATA_BAD_LINE);
    assert(state.phase == SMTP_RECEIVING_DATA);
    assert(!state.szMessage);
    assert(!smtp_process_line(&state, line, sizeof(line) - 1, unexpected_delivery));
    assert(!state.szMessage);
    expect_final_reply(&state, "554", unexpected_delivery);
}

static void test_growth_failure_drains_until_end(void)
{
    struct smtp_state state = {.phase = SMTP_RECEIVING_DATA};
    char line[801];
    memset(line, 'x', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    assert(!smtp_process_line(&state, line, sizeof(line) - 1, unexpected_delivery));
    assert(state.szMessage);
    assert(state.message_capacity < 2 * sizeof(line) + 1);

    fail_allocation = true;
    assert(!smtp_process_line(&state, line, sizeof(line) - 1, unexpected_delivery));
    fail_allocation = false;
    assert(failed_allocations == 1);
    assert(state.message_error == SMTP_DATA_TEMPORARY_FAILURE);
    assert(state.phase == SMTP_RECEIVING_DATA);
    assert(!state.szMessage);
    assert(!smtp_process_line(&state, line, sizeof(line) - 1, unexpected_delivery));
    assert(!state.szMessage);
    expect_final_reply(&state, "451", unexpected_delivery);
}

int main(void)
{
    test_text_and_wire_accounting();
    test_exact_size_limit();
    test_excess_size_is_rejected();
    test_invalid_line_drains_until_end();
    test_growth_failure_drains_until_end();
    return 0;
}
