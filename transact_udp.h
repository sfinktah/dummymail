#pragma once
#include <stddef.h>

int transact_udp(const char *host, const char *port,
                 const unsigned char *query, size_t length,
                 unsigned char *reply, size_t capacity);
