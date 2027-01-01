#pragma once
#include "mail_dns.h"

int rbl_check(struct mail_dns *dns, const char *ip);
int rbl_lookup(const char *ip, const char *host, const char *port);
int rbl_parse_reply(const unsigned char *query, size_t query_len,
                    const unsigned char *reply, size_t length);
