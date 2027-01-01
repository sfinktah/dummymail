#pragma once

#include "smtp_deadline.h"
#include <arpa/nameser.h>
#include <sys/socket.h>

#ifndef RBL_TIMEOUT_SECONDS
#define RBL_TIMEOUT_SECONDS 20
#endif
#ifndef MAIL_DNS_SECONDS
#define MAIL_DNS_SECONDS 20
#endif

struct dns_server {
    struct sockaddr_storage address;
    socklen_t length;
};

/* Each check owns one absolute budget, including retries and recursive terms. */
struct mail_dns {
    const struct dns_server *server;
    const struct smtp_deadline *smtp;
    struct smtp_deadline budget;
    unsigned queries;
};

enum dns_result { DNS_ERROR = -1, DNS_EMPTY, DNS_OK, DNS_ALIAS };

struct dns_answer {
    unsigned count;
    bool soa;
    char alias[254];
    char *value[64]; /* TXT chunks joined per RR, numeric IPs or MX/PTR hosts */
    char data[8192];
};

int dns_server_init(struct dns_server *server, const char *host, const char *port);
int dns_begin(struct mail_dns *dns, const struct dns_server *server,
              const struct smtp_deadline *smtp, unsigned seconds);
bool dns_expired(const struct mail_dns *dns);
bool dns_name_valid(const char *name);
int dns_lookup(struct mail_dns *dns, const char *name, int type, struct dns_answer *out);
int dns_parse(const unsigned char *query, size_t size, const unsigned char *packet,
              size_t length, struct dns_answer *out);
