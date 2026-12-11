#include "smtp_deadline.h"

#define NANOSECONDS_PER_SECOND 1000000000L
#define DEADLINE_POLL_MICROSECONDS 50000L

static int end_after(struct timespec *end, unsigned int seconds)
{
    if (clock_gettime(CLOCK_MONOTONIC, end) < 0)
        return -1;
    end->tv_sec += seconds;
    return 0;
}

int smtp_deadline_init(struct smtp_deadline *deadline, unsigned int seconds)
{
    *deadline = (struct smtp_deadline){0};
    return end_after(&deadline->session_end, seconds);
}

int smtp_deadline_begin_transaction(struct smtp_deadline *deadline, unsigned int seconds)
{
    if (end_after(&deadline->transaction_end, seconds) < 0)
        return -1;
    deadline->transaction_active = true;
    return 0;
}

void smtp_deadline_end_transaction(struct smtp_deadline *deadline)
{
    deadline->transaction_active = false;
}

int smtp_deadline_begin_idle(struct smtp_deadline *deadline, unsigned int seconds)
{
    if (end_after(&deadline->idle_end, seconds) < 0)
        return -1;
    deadline->idle_active = true;
    return 0;
}

void smtp_deadline_end_idle(struct smtp_deadline *deadline)
{
    deadline->idle_active = false;
}

static bool before(struct timespec left, struct timespec right)
{
    return left.tv_sec < right.tv_sec ||
        (left.tv_sec == right.tv_sec && left.tv_nsec < right.tv_nsec);
}

int smtp_deadline_remaining(const struct smtp_deadline *deadline, struct timespec *remaining)
{
    struct timespec end = deadline->session_end;
    if (deadline->transaction_active && before(deadline->transaction_end, end))
        end = deadline->transaction_end;
    if (deadline->idle_active && before(deadline->idle_end, end))
        end = deadline->idle_end;

    struct timespec now;
    *remaining = (struct timespec){0};
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;
    if (!before(now, end))
        return 0;
    remaining->tv_sec = end.tv_sec - now.tv_sec;
    remaining->tv_nsec = end.tv_nsec - now.tv_nsec;
    if (remaining->tv_nsec < 0) {
        remaining->tv_sec--;
        remaining->tv_nsec += NANOSECONDS_PER_SECOND;
    }
    return 1;
}

static int deadline_elapsed(void *arg)
{
    struct timespec remaining;
    return smtp_deadline_remaining(arg, &remaining) <= 0;
}

pth_event_t smtp_deadline_event(struct smtp_deadline *deadline)
{
    return pth_event(PTH_EVENT_FUNC, deadline_elapsed, deadline,
        pth_time(0, DEADLINE_POLL_MICROSECONDS));
}
