#include "dkim.h"
#include "smtp.h"

#include <ctype.h>
#include <string.h>

/* This is the receiving authentication service, never the sender's HELO. */
#ifndef MAIL_AUTHSERV_ID
#define MAIL_AUTHSERV_ID "localhost"
#endif

/* Limit quoted parameters to one line and escape quoted-pair characters.
   Omit a value we can't represent instead of inventing a different identity. */
static bool printable(const char *s)
{
    if (!s || !*s || strlen(s) > 255)
        return false;
    for (; *s; s++)
        if ((unsigned char)*s < 32 || (unsigned char)*s > 126)
            return false;
    return true;
}

static void quoted(FILE *out, const char *s)
{
    fputc('"', out);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            fputc('\\', out);
        fputc(*s, out);
    }
    fputc('"', out);
}

static bool mailbox(const char *address)
{
    if (!printable(address))
        return false;
    const char *at = strchr(address, '@');
    if (!at || !dns_name_valid(at + 1))
        return false;
    for (const char *p = address; p < at; p++)
        if ((!isalnum((unsigned char)*p) && !strchr("!#$%&'*+-/=?^_\x60{|}~.", *p)) ||
            (*p == '.' && (p == address || p + 1 == at || p[1] == '.')))
            return false;
    return true;
}

static void received_spf(FILE *out, const struct smtp_state *state)
{
    const char *ip = state->szRemoteIp;
    fprintf(out, "Received-SPF: %s (sender IP is %s)\n"
                 "\treceiver=%s; identity=%s; client-ip=",
            state->spf_result, ip, MAIL_AUTHSERV_ID, *state->szFrom ? "mailfrom" : "helo");
    if (strchr(ip, ':'))
        quoted(out, ip);
    else
        fputs(ip, out);
    if (printable(state->helo)) {
        fputs(";\n\thelo=", out);
        if (dns_name_valid(state->helo))
            fputs(state->helo, out);
        else
            quoted(out, state->helo);
    }
    if (printable(state->szFrom)) {
        fputs(";\n\tenvelope-from=", out);
        quoted(out, state->szFrom);
    }
    fputs(";\n", out);
}

/* RFC 6008 requires at least eight characters and an unambiguous prefix.
   Omit header.b if even the stored prefix can't distinguish two signatures. */
static unsigned prefix_length(const struct dkim_results *set, unsigned index)
{
    const char *prefix = set->items[index].prefix;
    for (unsigned n = 8; n <= strlen(prefix); n++) {
        unsigned i;
        for (i = 0; i < set->count; i++)
            if (i != index && !strncmp(prefix, set->items[i].prefix, n))
                break;
        if (i == set->count)
            return n;
    }
    return 0;
}

static void signature_result(FILE *out, const struct dkim_results *set, unsigned index)
{
    const struct dkim_result *r = &set->items[index];
    fprintf(out, ";\n\tdkim=%s", mail_result_name(r->status));
    if (r->reason)
        fprintf(out, " (%s)", r->reason);
    if (*r->domain)
        fprintf(out, " header.d=%s", r->domain);
    if (mailbox(r->identity))
        fprintf(out, "\n\t header.i=%s", r->identity);
    if (*r->selector)
        fprintf(out, " header.s=%s", r->selector);
    unsigned n = prefix_length(set, index);
    if (n) {
        const char *quote = memchr(r->prefix, '/', n) ? "\"" : "";
        fprintf(out, " header.b=%s%.*s%s", quote, (int)n, r->prefix, quote);
    }
}

int mail_write_results(FILE *out, const struct smtp_state *state)
{
    if (!state->spf_result && !state->dkim)
        return 0;
    if (state->spf_result)
        received_spf(out, state);
    fprintf(out, "Authentication-Results: %s", MAIL_AUTHSERV_ID);
    if (state->dkim)
        for (unsigned i = 0; i < state->dkim->count; i++)
            signature_result(out, state->dkim, i);
    if (state->spf_result) {
        fprintf(out, ";\n\tspf=%s (sender IP is %s)", state->spf_result, state->szRemoteIp);
        if (*state->szFrom) {
            const char *at = strrchr(state->szFrom, '@');
            if (mailbox(state->szFrom))
                fprintf(out, " smtp.mailfrom=%s", state->szFrom);
            else if (at && dns_name_valid(at + 1))
                fprintf(out, " smtp.mailfrom=%s", at + 1);
        } else if (dns_name_valid(state->helo)) {
            fprintf(out, " smtp.helo=%s", state->helo);
        }
    }
    fputc('\n', out);
    return ferror(out) ? -1 : 0;
}
