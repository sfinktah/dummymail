#ifndef DUMMYMAIL_DELIVER_MESSAGE_H
#define DUMMYMAIL_DELIVER_MESSAGE_H

#include "smtp.h"

int deliver_message(const struct smtp_state *state);

#endif
