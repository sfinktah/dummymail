#pragma once

#include "mail_dns.h"
#include <stdio.h>

enum check_result {
    CHECK_NONE, CHECK_PASS, CHECK_FAIL, CHECK_SOFTFAIL, CHECK_NEUTRAL,
    CHECK_TEMPERROR, CHECK_PERMERROR
};

struct smtp_state;

struct mail_checks {
    bool rbl, spf, dkim;
    struct dns_server server;
};

int mail_checks_configure(struct mail_checks *checks, const char *list);
void mail_checks_peer(struct smtp_state *state);
int mail_checks_deliver(const struct smtp_state *state);
const char *mail_result_name(enum check_result status);
int mail_write_results(FILE *out, const struct smtp_state *state);
