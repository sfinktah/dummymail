#include "dkim.h"
#include "dkim_crypto.h"
#include "smtp.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_FIELDS 512
#define MAX_HEADER_BYTES (128 * 1024)
#define MAX_TAGS 64
#define WSP " \t\n"

struct field {
    const char *start, *colon, *end; /* end points at the final LF */
};

struct message {
    struct field fields[MAX_FIELDS];
    unsigned count, from;
    const char *body;
    char *scratch;
};

struct tags {
    char *storage;
    char *names[MAX_TAGS], *values[MAX_TAGS];
    unsigned count;
    size_t b_start, b_end;
};

static char *trim(char *s)
{
    s += strspn(s, WSP);
    size_t n = strlen(s);
    while (n && strchr(WSP, s[n-1]))
        s[--n] = 0;
    return s;
}

static char *tag(const struct tags *tags, const char *name)
{
    for (unsigned i = 0; i < tags->count; i++)
        if (!strcmp(tags->names[i], name))
            return tags->values[i];
    return NULL;
}

static int parse_tags(struct tags *tags, const char *data, size_t length)
{
    char *p = tags->storage = strndup(data, length);
    if (!p)
        return CHECK_TEMPERROR;
    while (*p) {
        p += strspn(p, WSP);
        if (!*p)
            break;
        char *name = strsep(&p, ";");
        char *end = name + strlen(name);
        char *value = strchr(name, '=');
        if (!value || tags->count == MAX_TAGS)
            return CHECK_PERMERROR;
        *value++ = 0;
        name = trim(name);
        if (!isalpha((unsigned char)*name) || tag(tags, name))
            return CHECK_PERMERROR;
        for (char *s = name; *s; s++)
            if (!isalnum((unsigned char)*s) && *s != '_')
                return CHECK_PERMERROR;
        for (unsigned char *s = (unsigned char *)value; *s; s++)
            if ((*s < 32 && *s != '\n' && *s != '\t') || *s > 126)
                return CHECK_PERMERROR;
        if (!strcmp(name, "b")) {
            tags->b_start = value - tags->storage;
            tags->b_end = end - tags->storage;
        }
        tags->names[tags->count] = name;
        tags->values[tags->count++] = trim(value);
        if (!p)
            break;
    }
    return tags->count ? CHECK_NONE : CHECK_PERMERROR;
}

static bool contains(const char *list, const char *value)
{
    size_t n = strlen(value);
    while (list && *list) {
        list += strspn(list, WSP);
        size_t len = strcspn(list, ":");
        size_t end = len;
        while (end && strchr(WSP, list[end-1]))
            end--;
        if (end == n && !strncasecmp(list, value, n))
            return true;
        list += len;
        if (*list)
            list++;
    }
    return false;
}

static bool number(const char *s, uint64_t *value)
{
    *value = 0;
    if (!s || !*s)
        return false;
    for (; *s; s++) {
        if (!isdigit((unsigned char)*s) || *value > (UINT64_MAX - (*s - '0')) / 10)
            return false;
        *value = *value * 10 + (*s - '0');
    }
    return true;
}

/* Check the output bound on every byte, including the unpadded tail. */
static size_t decode(const char *text, unsigned char *out, size_t capacity)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    unsigned acc = 0, bits = 0, padding = 0;
    size_t used = 0;
    for (; text && *text; text++) {
        if (strchr(WSP, *text))
            continue;
        if (*text == '=') {
            if (++padding > 2)
                return 0;
            continue;
        }
        const char *p = strchr(alphabet, *text);
        if (!p || padding)
            return 0;
        acc = (acc << 6) | (unsigned)(p - alphabet);
        bits += 6;
        if (bits >= 8) {
            if (used == capacity)
                return 0;
            bits -= 8;
            out[used++] = acc >> bits;
        }
    }
    if (bits == 6 || (acc & ((1u << bits) - 1)) || (padding && padding * 2 != bits))
        return 0;
    return used;
}

static bool named(const struct field *field, const char *name)
{
    return (size_t)(field->colon - field->start) == strlen(name) &&
        !strncasecmp(field->start, name, strlen(name));
}

static int split(struct message *msg, const char *text)
{
    const char *p = text;
    unsigned signatures = 0;
    while (*p && *p != '\n') {
        const char *end = strchr(p, '\n');
        if (!end || end - text >= MAX_HEADER_BYTES)
            return CHECK_PERMERROR;
        if (*p == ' ' || *p == '\t') {
            if (!msg->count)
                return CHECK_PERMERROR;
            msg->fields[msg->count-1].end = end;
        } else {
            const char *colon = memchr(p, ':', end - p);
            if (!colon || colon == p || msg->count == MAX_FIELDS)
                return CHECK_PERMERROR;
            for (const char *s = p; s < colon; s++)
                if (*s < 33 || *s > 126)
                    return CHECK_PERMERROR;
            struct field *field = &msg->fields[msg->count++];
            *field = (struct field){p, colon, end};
            if (named(field, "From"))
                msg->from++;
            if (named(field, "DKIM-Signature"))
                signatures++;
        }
        p = end + 1;
    }
    msg->body = *p ? p + 1 : p;
    if (!signatures)
        return CHECK_NONE;
    return msg->from == 1 ? CHECK_PASS : CHECK_PERMERROR;
}

/* scratch holds twice the DATA length plus two. Only LF can expand (to
   CRLF), and each source field is selected at most once per signature. */
static size_t body_bytes(struct message *msg, bool relaxed)
{
    char *out = msg->scratch, *last = out;
    const char *p = msg->body;
    while (*p) {
        char *start = out;
        bool space = false;
        while (*p && *p != '\n') {
            if (relaxed && (*p == ' ' || *p == '\t'))
                space = true;
            else {
                if (space)
                    *out++ = ' ';
                *out++ = *p;
                space = false;
            }
            p++;
        }
        if (*p)
            p++;
        bool empty = start == out;
        *out++ = '\r';
        *out++ = '\n';
        if (!empty)
            last = out;
    }
    if (!relaxed && last == msg->scratch) {
        *last++ = '\r';
        *last++ = '\n';
    }
    return last - msg->scratch;
}

static char *header_bytes(char *out, const struct field *field, bool relaxed,
                          const struct tags *signature)
{
    for (const char *p = field->start; p < field->colon; p++)
        *out++ = relaxed ? tolower((unsigned char)*p) : *p;
    *out++ = ':';
    char *start = out;
    const char *value = field->colon + 1;
    bool space = false;
    for (const char *p = value; p < field->end; p++) {
        if (signature && p == value + signature->b_start) {
            p = value + signature->b_end;
            if (p == field->end)
                break;
        }
        if (!relaxed) {
            if (*p == '\n')
                *out++ = '\r';
            *out++ = *p;
        } else if (strchr(WSP, *p)) {
            space = out != start;
        } else {
            if (space)
                *out++ = ' ';
            *out++ = *p;
            space = false;
        }
    }
    if (!signature) {
        *out++ = '\r';
        *out++ = '\n';
    }
    return out;
}

static int header_hash(struct message *msg, unsigned index, struct tags *sig,
                       bool relaxed, unsigned char hash[32])
{
    bool used[MAX_FIELDS] = {false};
    used[index] = true;
    bool from = false;
    unsigned count = 0;
    char *names = tag(sig, "h"), *name, *out = msg->scratch;
    if (!names)
        return CHECK_PERMERROR;
    while ((name = strsep(&names, ":"))) {
        name = trim(name);
        if (!*name || ++count > MAX_FIELDS)
            return CHECK_PERMERROR;
        for (const char *s = name; *s; s++)
            if (*s < 33 || *s > 126)
                return CHECK_PERMERROR;
        for (unsigned i = msg->count; i-- > 0; ) {
            if (!used[i] && named(&msg->fields[i], name)) {
                used[i] = true;
                from |= named(&msg->fields[i], "From");
                out = header_bytes(out, &msg->fields[i], relaxed, NULL);
                break;
            }
        }
    }
    if (!from)
        return CHECK_PERMERROR;
    out = header_bytes(out, &msg->fields[index], relaxed, sig);
    return mail_sha256(msg->scratch, out - msg->scratch, hash) ? CHECK_TEMPERROR : CHECK_NONE;
}

static bool domain_name(const char *name)
{
    if (!dns_name_valid(name) || strchr(name, '_'))
        return false;
    for (const char *s = name; *s; s++)
        if (*s == '-' && (s == name || s[-1] == '.' || !s[1] || s[1] == '.'))
            return false;
    return true;
}

static int verify_key(struct tags *key, bool ed, bool subdomain, const unsigned char *sig,
                      size_t sig_len, const unsigned char digest[32])
{
    const char *v = tag(key, "v"), *k = tag(key, "k");
    if ((v && (strcmp(key->names[0], "v") || strcmp(v, "DKIM1"))) ||
        strcasecmp(k ? k : "rsa", ed ? "ed25519" : "rsa") ||
        (tag(key, "h") && !contains(tag(key, "h"), "sha256")) ||
        (tag(key, "s") && !contains(tag(key, "s"), "email") && !contains(tag(key, "s"), "*")) ||
        (subdomain && contains(tag(key, "t"), "s")))
        return CHECK_PERMERROR;
    unsigned char pub[1024];
    size_t len = decode(tag(key, "p"), pub, sizeof(pub));
    if (!len)
        return CHECK_PERMERROR;
    int valid = mail_verify(ed, pub, len, sig, sig_len, digest);
    return valid < 0 ? CHECK_TEMPERROR : valid ? CHECK_PASS : CHECK_FAIL;
}

static int verify(struct mail_dns *dns, struct message *msg, unsigned i,
                  struct tags *sig, struct tags *key, struct dkim_result *result)
{
    char *domain = tag(sig, "d"), *selector = tag(sig, "s"), *algorithm = tag(sig, "a");
    if (!tag(sig, "v") || strcmp(tag(sig, "v"), "1") || !algorithm ||
        !domain_name(domain) || !domain_name(selector) ||
        (tag(sig, "q") && !contains(tag(sig, "q"), "dns/txt")))
        return CHECK_PERMERROR;
    bool ed = !strcasecmp(algorithm, "ed25519-sha256");
    if (!ed && strcasecmp(algorithm, "rsa-sha256"))
        return CHECK_PERMERROR;
    char name[254];
    if (snprintf(name, sizeof(name), "%s._domainkey.%s", selector, domain) >= (int)sizeof(name))
        return CHECK_PERMERROR;
    strcpy(result->domain, domain);
    strcpy(result->selector, selector);

    bool subdomain = false;
    if (tag(sig, "i")) {
        const char *at = strrchr(tag(sig, "i"), '@');
        if (!at || !domain_name(at + 1))
            return CHECK_PERMERROR;
        size_t n = strlen(at + 1), d = strlen(domain);
        subdomain = n > d;
        if (n < d || strcasecmp(at + 1 + n - d, domain) || (subdomain && at[n - d] != '.'))
            return CHECK_PERMERROR;
        if (strlen(tag(sig, "i")) < sizeof(result->identity))
            strcpy(result->identity, tag(sig, "i"));
    } else {
        snprintf(result->identity, sizeof(result->identity), "@%s", domain);
    }
    uint64_t timestamp = 0, expires;
    if ((tag(sig, "t") && !number(tag(sig, "t"), &timestamp)) ||
        (tag(sig, "x") && (!number(tag(sig, "x"), &expires) || expires <= timestamp ||
                           expires < (uint64_t)time(NULL))))
        return CHECK_PERMERROR;
    char *body = tag(sig, "c");
    char *headers = body ? strsep(&body, "/") : "simple";
    if (!body)
        body = "simple";
    if ((strcasecmp(headers, "simple") && strcasecmp(headers, "relaxed")) ||
        (strcasecmp(body, "simple") && strcasecmp(body, "relaxed")))
        return CHECK_PERMERROR;

    unsigned char signature[512], expected[32], digest[32];
    size_t sig_len = decode(tag(sig, "b"), signature, sizeof(signature));
    if (!sig_len || decode(tag(sig, "bh"), expected, sizeof(expected)) != sizeof(expected))
        return CHECK_PERMERROR;
    size_t prefix = 0;
    for (const char *s = tag(sig, "b"); *s && prefix + 1 < sizeof(result->prefix); s++)
        if (!strchr(WSP, *s))
            result->prefix[prefix++] = *s;
    size_t len = body_bytes(msg, !strcasecmp(body, "relaxed"));
    uint64_t signed_length;
    /* A local pass always covers the entire canonical body. */
    if (tag(sig, "l") && (!number(tag(sig, "l"), &signed_length) || signed_length != len))
        return CHECK_PERMERROR;
    if (mail_sha256(msg->scratch, len, digest))
        return CHECK_TEMPERROR;
    if (memcmp(expected, digest, sizeof(expected))) {
        result->reason = "body hash did not verify";
        return CHECK_FAIL;
    }
    int status = header_hash(msg, i, sig, !strcasecmp(headers, "relaxed"), digest);
    if (status)
        return status;

    /* Never pin a second copy of DATA across the resolver wait. */
    free(msg->scratch);
    msg->scratch = NULL;
    struct dns_answer *answer = malloc(sizeof(*answer));
    if (!answer)
        return CHECK_TEMPERROR;
    status = dns_lookup(dns, name, ns_t_txt, answer);
    if (status == DNS_ERROR)
        status = CHECK_TEMPERROR;
    else if (status != DNS_OK || answer->count != 1)
        status = CHECK_PERMERROR;
    else
        status = parse_tags(key, answer->value[0], strlen(answer->value[0]));
    free(answer);
    if (!status)
        status = verify_key(key, ed, subdomain, signature, sig_len, digest);
    if (status == CHECK_FAIL)
        result->reason = "signature did not verify";
    return status;
}

void dkim_check(struct mail_dns *dns, const char *message, struct dkim_results *results)
{
    *results = (struct dkim_results){.count = 1};
    size_t length = strlen(message);
    if (length > SMTP_MAX_MESSAGE_SIZE) {
        results->items[0].status = CHECK_PERMERROR;
        return;
    }
    struct message *msg = calloc(1, sizeof(*msg));
    if (!msg) {
        results->items[0].status = CHECK_TEMPERROR;
        return;
    }
    int result = split(msg, message);
    if (result != CHECK_PASS) {
        results->items[0].status = result;
        goto done;
    }
    results->count = 0;
    for (unsigned i = 0; i < msg->count && results->count < DKIM_MAX_SIGNATURES; i++) {
        const struct field *f = &msg->fields[i];
        if (!named(f, "DKIM-Signature"))
            continue;
        struct dkim_result *item = &results->items[results->count++];
        if (dns_expired(dns)) {
            item->status = CHECK_TEMPERROR;
            break;
        }
        if (!msg->scratch)
            msg->scratch = malloc(2 * length + 2);
        if (!msg->scratch) {
            item->status = CHECK_TEMPERROR;
            break;
        }
        struct tags sig = {0}, key = {0};
        item->status = parse_tags(&sig, f->colon + 1, f->end - f->colon - 1);
        if (!item->status)
            item->status = verify(dns, msg, i, &sig, &key, item);
        free(sig.storage);
        free(key.storage);
    }
done:
    free(msg->scratch);
    free(msg);
}
