#pragma once
#include <stddef.h>

int rbl_check_ip(const char *ip);
int rbl_lookup(const char *ip, const char *host, const char *port);
int rbl_init(char *server);
int rbl_parse_reply(const unsigned char *query, size_t query_len,
                    const unsigned char *reply, size_t length);
