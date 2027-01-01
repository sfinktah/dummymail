#pragma once
#include "mail_checks.h"

enum check_result spf_check(struct mail_dns *dns, const char *ip,
                            const char *sender, const char *helo);
