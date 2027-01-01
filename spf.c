#include "spf.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct spf {
    struct mail_dns *dns;
    int family;
    unsigned char address[16];
    const char *sender, *helo, *origin;
    char local[256], ip[64];
    unsigned terms, voids;
};

enum mechanism { ALL, IP4, IP6, A, MX, INCLUDE, EXISTS, PTR, REDIRECT, EXP, UNKNOWN };
struct term {
    enum mechanism kind;
    enum check_result qualifier;
    char *domain;
    unsigned char network[16];
    int v4, v6;
};

static enum check_result evaluate(struct spf *ctx, const char *domain);

static int lookup(struct spf *ctx, const char *name, int type, struct dns_answer *answer)
{
    int status = dns_lookup(ctx->dns, name, type, answer);
    if (status == DNS_EMPTY && ++ctx->voids > 2)
        return CHECK_PERMERROR;
    return status == DNS_ERROR ? CHECK_TEMPERROR : CHECK_NONE;
}

static bool within(const char *name, const char *domain)
{
    size_t n = strlen(name), d = strlen(domain);
    return n >= d && (n == d || name[n-d-1] == '.') && !strcasecmp(name + n - d, domain);
}

static bool matches(const unsigned char *a, const unsigned char *b, unsigned bits)
{
    unsigned bytes = bits / 8, rem = bits % 8;
    return !memcmp(a, b, bytes) && (!rem || !((a[bytes] ^ b[bytes]) & (255 << (8 - rem))));
}

static int addresses(struct spf *ctx, const char *name, int bits, bool mx)
{
    struct dns_answer *rr = malloc(sizeof(*rr));
    if (!rr)
        return CHECK_TEMPERROR;
    int result = lookup(ctx, name, ctx->family == AF_INET ? ns_t_a : ns_t_aaaa, rr);
    if (!result && mx && rr->count > 10)
        result = CHECK_PERMERROR;
    for (unsigned i = 0; !result && i < rr->count; i++) {
        unsigned char addr[16];
        if (inet_pton(ctx->family, rr->value[i], addr) == 1 && matches(addr, ctx->address, bits))
            result = CHECK_PASS;
    }
    free(rr);
    return result;
}

/* Forward-confirm reverse names. %{p} prefers the exact domain and then
   subdomains. For ptr, only names within the target domain count. */
static int validated_name(struct spf *ctx, const char *domain, char *out)
{
    char name[80];
    unsigned char *a = ctx->address;
    if (ctx->family == AF_INET)
        snprintf(name, sizeof(name), "%u.%u.%u.%u.in-addr.arpa", a[3], a[2], a[1], a[0]);
    else {
        for (int i = 0; i < 32; i++) {
            name[2*i] = ctx->ip[62-2*i];
            name[2*i+1] = '.';
        }
        strcpy(name + 64, "ip6.arpa");
    }
    struct dns_answer *rr = malloc(sizeof(*rr));
    if (!rr)
        return CHECK_TEMPERROR;
    int status = lookup(ctx, name, ns_t_ptr, rr);
    int best = 0;
    if (!status) {
        for (unsigned i = 0; i < rr->count && i < 10; i++) {
            const char *host = rr->value[i];
            int score = !strcasecmp(host, domain) ? 3 : within(host, domain) ? 2 : 1;
            if (score <= best || (!out && score == 1))
                continue;
            int answer = addresses(ctx, host, ctx->family == AF_INET ? 32 : 128, false);
            if (answer == CHECK_PERMERROR) {
                status = answer;
                break;
            }
            if (answer == CHECK_PASS) {
                best = score;
                if (out)
                    strcpy(out, host);
                if (!out || score == 3)
                    break;
            }
        }
    }
    free(rr);
    return status == CHECK_PERMERROR ? status : best ? CHECK_PASS : CHECK_NONE;
}

static bool append(char **dest, char *end, unsigned char c, bool escape)
{
    static const char hex[] = "0123456789ABCDEF";
    if (escape && !isalnum(c) && !strchr("-._~", c)) {
        if (end - *dest < 3)
            return false;
        *(*dest)++ = '%';
        *(*dest)++ = hex[c >> 4];
        c = hex[c & 15];
    }
    if (*dest >= end)
        return false;
    *(*dest)++ = c;
    return true;
}

/* Pass a null context for the syntax-only pass. Never do DNS while parsing. */
static int expand(struct spf *ctx, const char *domain, const char *spec, char *out)
{
    char *dest = out, *end = out ? out + 253 : NULL;
    if (!*spec)
        return CHECK_PERMERROR;
    for (const char *p = spec; *p; ) {
        unsigned char c = *p++;
        if (c != '%') {
            if (ctx && !append(&dest, end, c, false))
                return CHECK_PERMERROR;
            continue;
        }
        c = *p++;
        if (c == '%' || c == '-' || c == '_') {
            const char *s = c == '%' ? "%" : c == '-' ? "%20" : " ";
            while (ctx && *s)
                if (!append(&dest, end, *s++, false))
                    return CHECK_PERMERROR;
            continue;
        }
        if (c != '{' || !*p || !strchr("slodipvh", tolower((unsigned char)*p)))
            return CHECK_PERMERROR;
        unsigned char letter = *p++;
        int count = 0;
        if (isdigit((unsigned char)*p)) {
            while (isdigit((unsigned char)*p)) {
                if (count < 1000)
                    count = count * 10 + *p - '0';
                p++;
            }
            if (!count)
                return CHECK_PERMERROR;
        }
        bool reverse = *p == 'r' || *p == 'R';
        p += reverse;
        char delims[8] = {0};
        unsigned nd = 0;
        while (*p && strchr(".-+,/_=", *p)) {
            if (!strchr(delims, *p))
                delims[nd++] = *p;
            p++;
        }
        if (*p++ != '}')
            return CHECK_PERMERROR;
        if (!ctx)
            continue;
        const char *source;
        char ptr[254] = "unknown";
        switch (tolower(letter)) {
        case 's': source = ctx->sender; break;
        case 'l': source = ctx->local; break;
        case 'o': source = ctx->origin; break;
        case 'd': source = domain; break;
        case 'i': source = ctx->ip; break;
        case 'v': source = ctx->family == AF_INET ? "in-addr" : "ip6"; break;
        case 'h': source = ctx->helo; break;
        default:
            if (++ctx->terms > 10 || validated_name(ctx, domain, ptr) == CHECK_PERMERROR)
                return CHECK_PERMERROR;
            source = ptr;
        }
        size_t offsets[257], parts = 1;
        offsets[0] = 0;
        if (strlen(source) > 255)
            return CHECK_PERMERROR;
        for (size_t i = 0; source[i]; i++)
            if (strchr(nd ? delims : ".", source[i]))
                offsets[parts++] = i + 1;
        offsets[parts] = strlen(source) + 1;
        size_t first = count && (size_t)count < parts ? parts - count : 0;
        for (size_t i = first; i < parts; i++) {
            size_t j = reverse ? parts - i - 1 : i;
            if (i > first && !append(&dest, end, '.', false))
                return CHECK_PERMERROR;
            for (size_t k = offsets[j]; k + 1 < offsets[j+1]; k++)
                if (!append(&dest, end, source[k], isupper(letter)))
                    return CHECK_PERMERROR;
        }
    }
    if (ctx) {
        if (dest > out && dest[-1] == '.')
            dest--;
        *dest = 0;
        if (!dns_name_valid(out))
            return CHECK_PERMERROR;
    }
    return CHECK_NONE;
}

static bool prefix(const char *s, int limit, int *bits)
{
    if (!*s || strlen(s) > 3 || (*s == '0' && s[1]) || s[strspn(s, "0123456789")])
        return false;
    *bits = atoi(s);
    return *bits <= limit;
}

static char *separator(char *s, char delimiter)
{
    for (; *s; s++) {
        if (s[0] == '%' && s[1] == '{') {
            s = strchr(s + 2, '}');
            if (!s)
                return NULL;
        } else if (*s == delimiter)
            return s;
    }
    return NULL;
}

static bool parse(char *token, struct term *t)
{
    *t = (struct term){.qualifier = CHECK_PASS, .v4 = 32, .v6 = 128};
    char *p = token;
    if (strchr("+-~?", *p)) {
        t->qualifier = *p == '-' ? CHECK_FAIL : *p == '~' ? CHECK_SOFTFAIL :
            *p == '?' ? CHECK_NEUTRAL : CHECK_PASS;
        p++;
    }
    char *arg = p + strcspn(p, ":/=");
    if (*arg == '=') {
        if (p != token || !isalpha((unsigned char)*p))
            return false;
        *arg++ = 0;
        for (char *s = p; *s; s++)
            if (!isalnum((unsigned char)*s) && !strchr("._-", *s))
                return false;
        t->kind = !strcasecmp(p, "redirect") ? REDIRECT : !strcasecmp(p, "exp") ? EXP : UNKNOWN;
        t->domain = arg;
        return t->kind == UNKNOWN || expand(NULL, NULL, arg, NULL) == CHECK_NONE;
    }

    char *cidr = separator(arg, '/');
    if (cidr)
        *cidr++ = 0;
    if (*arg == ':') {
        *arg++ = 0;
        t->domain = arg;
    }
    static const char *names[] = {"all", "ip4", "ip6", "a", "mx", "include", "exists", "ptr"};
    unsigned i = 0;
    while (i < sizeof(names)/sizeof(*names) && strcasecmp(p, names[i]))
        i++;
    if (i == sizeof(names)/sizeof(*names))
        return false;
    t->kind = i;
    if (i == IP4 || i == IP6)
        return t->domain && inet_pton(i == IP4 ? AF_INET : AF_INET6, t->domain, t->network) == 1 &&
            (!cidr || (i == IP4 ? prefix(cidr, 32, &t->v4) : prefix(cidr, 128, &t->v6)));
    if (cidr) {
        if (i != A && i != MX)
            return false;
        char *v6 = strchr(cidr, '/');
        if (v6) {
            if (v6 != cidr) {
                if (v6[1] != '/')
                    return false;
                *v6++ = 0;
            }
            if (!prefix(v6 + 1, 128, &t->v6))
                return false;
        }
        if (v6 != cidr && !prefix(cidr, 32, &t->v4))
            return false;
    }
    if (t->domain)
        return i != ALL && expand(NULL, NULL, t->domain, NULL) == CHECK_NONE;
    return i != EXISTS && i != INCLUDE;
}

static int test(struct spf *ctx, const char *domain, const struct term *term)
{
    int bits = ctx->family == AF_INET ? term->v4 : term->v6;
    if (term->kind == ALL)
        return CHECK_PASS;
    if (term->kind == IP4 || term->kind == IP6)
        return (term->kind == IP4) == (ctx->family == AF_INET) &&
            matches(ctx->address, term->network, bits) ? CHECK_PASS : CHECK_NONE;
    if (++ctx->terms > 10)
        return CHECK_PERMERROR;

    char expanded[254];
    const char *target = domain;
    if (term->domain) {
        int result = expand(ctx, domain, term->domain, expanded);
        if (result)
            return result;
        target = expanded;
    }
    if (term->kind == INCLUDE || term->kind == REDIRECT) {
        int nested = evaluate(ctx, target);
        if (nested == CHECK_NONE)
            return CHECK_PERMERROR;
        if (term->kind == REDIRECT || nested == CHECK_TEMPERROR || nested == CHECK_PERMERROR)
            return nested;
        return nested == CHECK_PASS ? CHECK_PASS : CHECK_NONE;
    }
    if (term->kind == PTR)
        return validated_name(ctx, target, NULL);
    if (term->kind == A)
        return addresses(ctx, target, bits, false);

    struct dns_answer *rr = malloc(sizeof(*rr));
    if (!rr)
        return CHECK_TEMPERROR;
    int result = lookup(ctx, target, term->kind == MX ? ns_t_mx : ns_t_a, rr);
    if (!result && term->kind == EXISTS)
        result = rr->count ? CHECK_PASS : CHECK_NONE;
    else if (!result) {
        if (rr->count > 10)
            result = CHECK_PERMERROR;
        for (unsigned i = 0; !result && i < rr->count; i++)
            if (strcmp(rr->value[i], "."))
                result = addresses(ctx, rr->value[i], bits, true);
    }
    free(rr);
    return result;
}

static int policy(struct spf *ctx, const char *domain, char *record)
{
    for (const unsigned char *p = (const unsigned char *)record; *p; p++)
        if (*p < 32 || *p > 126)
            return CHECK_PERMERROR;

    /* Validate the whole record before taking even the first match. */
    size_t capacity = 1;
    for (const char *s = record; *s; s++)
        if (*s == ' ' && s[1] && s[1] != ' ' && ++capacity > 512)
            return CHECK_PERMERROR;
    struct term *terms = calloc(capacity, sizeof(*terms));
    if (!terms)
        return CHECK_TEMPERROR;
    size_t count = 0;
    struct term *redirect = NULL;
    bool exp = false;
    int result = CHECK_PERMERROR;
    char *token;
    while ((token = strsep(&record, " "))) {
        if (!*token)
            continue;
        struct term *t = &terms[count++];
        if (!parse(token, t))
            goto done;
        if (t->kind == REDIRECT) {
            if (redirect)
                goto done;
            redirect = t;
        } else if (t->kind == EXP) {
            if (exp)
                goto done;
            exp = true;
        }
    }
    for (size_t i = 0; i < count; i++) {
        if (terms[i].kind >= REDIRECT)
            continue;
        result = test(ctx, domain, &terms[i]);
        if (result == CHECK_PASS)
            result = terms[i].qualifier;
        if (result != CHECK_NONE)
            goto done;
    }
    result = redirect ? test(ctx, domain, redirect) : CHECK_NEUTRAL;
done:
    free(terms);
    return result;
}

static enum check_result evaluate(struct spf *ctx, const char *domain)
{
    struct dns_answer *rr = malloc(sizeof(*rr));
    if (!rr)
        return CHECK_TEMPERROR;
    int result = lookup(ctx, domain, ns_t_txt, rr);
    char *record = NULL;
    for (unsigned i = 0; !result && i < rr->count; i++) {
        char *s = rr->value[i];
        if (!strncasecmp(s, "v=spf1", 6) && (!s[6] || s[6] == ' ')) {
            if (record)
                result = CHECK_PERMERROR;
            record = s + 6;
        }
    }
    if (!result && record)
        result = policy(ctx, domain, record);
    free(rr);
    return result;
}

enum check_result spf_check(struct mail_dns *dns, const char *ip,
                            const char *sender, const char *helo)
{
    struct spf ctx = {.dns = dns, .family = AF_INET, .helo = helo};
    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip, &v6) == 1) {
        if (IN6_IS_ADDR_V4MAPPED(&v6))
            memcpy(ctx.address, v6.s6_addr + 12, 4);
        else {
            ctx.family = AF_INET6;
            memcpy(ctx.address, &v6, 16);
        }
    } else if (inet_pton(AF_INET, ip, ctx.address) != 1) {
        return CHECK_NONE;
    }
    if (ctx.family == AF_INET)
        inet_ntop(AF_INET, ctx.address, ctx.ip, sizeof(ctx.ip));
    else {
        static const char hex[] = "0123456789abcdef";
        for (int i = 0; i < 32; i++) {
            ctx.ip[i*2] = hex[(ctx.address[i/2] >> (i % 2 ? 0 : 4)) & 15];
            if (i != 31)
                ctx.ip[i*2+1] = '.';
        }
    }
    char bounce[266];
    if (!*sender) {
        if (!dns_name_valid(helo))
            return CHECK_NONE;
        snprintf(bounce, sizeof(bounce), "postmaster@%s", helo);
        sender = bounce;
    }
    const char *at = strrchr(sender, '@');
    if (!at || at == sender || (size_t)(at - sender) >= sizeof(ctx.local) ||
        !dns_name_valid(at + 1) || !strchr(at + 1, '.'))
        return CHECK_NONE;
    ctx.sender = sender;
    ctx.origin = at + 1;
    memcpy(ctx.local, sender, at - sender);
    return evaluate(&ctx, ctx.origin);
}
