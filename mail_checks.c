#include "mail_checks.h"
#include "deliver_message.h"
#include "dkim.h"
#include "rbl.h"
#include "spf.h"

#include <string.h>

#ifndef MAIL_CHECK_LIMIT
#define MAIL_CHECK_LIMIT 64
#endif

/* The daemon runs on one cooperative Pth scheduler. Each active check
   holds at most one DNS socket. Reserve before the first possible yield. */
static unsigned active;

const char *mail_result_name(enum check_result status)
{
    static const char *const label[] = {
        [CHECK_NONE] = "none", [CHECK_PASS] = "pass", [CHECK_FAIL] = "fail",
        [CHECK_SOFTFAIL] = "softfail", [CHECK_NEUTRAL] = "neutral",
        [CHECK_TEMPERROR] = "temperror", [CHECK_PERMERROR] = "permerror"
    };
    return label[status];
}

int mail_checks_configure(struct mail_checks *checks, const char *list)
{
    *checks = (struct mail_checks){0};
    if (!list) {
#ifdef RBL
        checks->rbl = true;
#endif
        checks->spf = true;
        checks->dkim = true;
        return 0;
    }
    if (!strcmp(list, "none"))
        return 0;
    if (!strcmp(list, "all")) {
        checks->rbl = checks->spf = checks->dkim = true;
        return 0;
    }
    for (;;) {
        size_t n = strcspn(list, ",");
        if (n == 3 && !strncmp(list, "rbl", n))
            checks->rbl = true;
        else if (n == 3 && !strncmp(list, "spf", n))
            checks->spf = true;
        else if (n == 4 && !strncmp(list, "dkim", n))
            checks->dkim = true;
        else
            return -1;
        if (!list[n])
            return 0;
        list += n + 1;
    }
}

void mail_checks_peer(struct smtp_state *state)
{
    struct mail_dns dns;
    if (state->checks->rbl && active < MAIL_CHECK_LIMIT &&
        !dns_begin(&dns, &state->checks->server, state->deadline, RBL_TIMEOUT_SECONDS)) {
        active++;
        state->nRblResult = rbl_check(&dns, state->szRemoteIp);
        active--;
    }
}

/* The result pointers only live for this synchronous delivery, even across
   Pth yields. RSET and subsequent envelopes cannot inherit them. */
int mail_checks_deliver(const struct smtp_state *state)
{
    const struct mail_checks *checks = state->checks;
    if (!checks->spf && !checks->dkim)
        return deliver_message(state);
    struct smtp_state copy = *state;
    struct dkim_results dkim = {.count = 1, .items = {{.status = CHECK_TEMPERROR}}};
    struct mail_dns dns;
    if (checks->spf)
        copy.spf_result = mail_result_name(CHECK_TEMPERROR);
    if (checks->dkim)
        copy.dkim = &dkim;
    if (active >= MAIL_CHECK_LIMIT)
        return deliver_message(&copy);
    active++;
    if (checks->spf && !dns_begin(&dns, &checks->server, state->deadline, MAIL_DNS_SECONDS))
        copy.spf_result = mail_result_name(spf_check(&dns, state->szRemoteIp, state->szFrom, state->helo));
    if (checks->dkim && !dns_begin(&dns, &checks->server, state->deadline, MAIL_DNS_SECONDS))
        dkim_check(&dns, state->szMessage ? state->szMessage : "", &dkim);
    active--;
    return deliver_message(&copy);
}
