#ifndef DUMMYMAIL_SMTP_DEADLINE_H
#define DUMMYMAIL_SMTP_DEADLINE_H

#include <stdbool.h>
#include <time.h>
#include <pth.h>

struct smtp_deadline {
    struct timespec session_end;
    struct timespec transaction_end;
    struct timespec idle_end;
    bool transaction_active;
    bool idle_active;
};

int smtp_deadline_init(struct smtp_deadline *deadline, unsigned int seconds);
int smtp_deadline_begin_transaction(struct smtp_deadline *deadline, unsigned int seconds);
void smtp_deadline_end_transaction(struct smtp_deadline *deadline);
int smtp_deadline_begin_idle(struct smtp_deadline *deadline, unsigned int seconds);
void smtp_deadline_end_idle(struct smtp_deadline *deadline);

/* Return 1 if time remains, 0 if expired, or -1 if the clock read failed. */
int smtp_deadline_remaining(const struct smtp_deadline *deadline, struct timespec *remaining);

/* The caller owns the returned Pth event and keeps deadline alive until it is freed. */
pth_event_t smtp_deadline_event(struct smtp_deadline *deadline);

#endif
