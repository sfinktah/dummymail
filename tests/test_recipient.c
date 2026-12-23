#include <assert.h>
#include <string.h>

extern int spc_email_isvalid(char *address, char *user, char *host);

static void check_parsed_address(const char *value, const char *local)
{
    char address[65];
    char user[65] = "";
    char host[65] = "";
    strcpy(address, value);
    int result = spc_email_isvalid(address, user, host);
    assert(result != 0);
    assert(strcmp(address, value) == 0);
    assert(strcmp(user, local) == 0);
    assert(strcmp(host, "example.test") == 0);
}

int main(void)
{
    check_parsed_address("ordinary@example.test", "ordinary");
    check_parsed_address("\"mailbox\"@example.test", "\"mailbox\"");

    check_parsed_address("postmaster@example.test", "postmaster");
    return 0;
}
