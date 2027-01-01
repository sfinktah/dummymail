#pragma once
#include "mail_checks.h"

#define DKIM_MAX_SIGNATURES 8

struct dkim_result {
    enum check_result status;
    const char *reason;
    char domain[254], selector[254], identity[256], prefix[33];
};

struct dkim_results {
    unsigned count;
    struct dkim_result items[DKIM_MAX_SIGNATURES];
};

/* Original, dot-unstuffed SMTP DATA, with the daemon's internal LF endings. */
void dkim_check(struct mail_dns *dns, const char *message, struct dkim_results *results);
