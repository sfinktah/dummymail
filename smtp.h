// #define DEBUG
// #define TABDEBUG
#ifndef KHFHVMIJFLDIJIRJ
#define KHFHVMIJFLDIJIRJ

#include <stddef.h>

#define FREE(x) {if (x) {free(x); x=NULL;}}

#define SMTP_START				0
#define SMTP_SENDING_HELLO		1
#define SMTP_SENDING_MAIL_FROM	2
#define	SMTP_SENDING_RCPT_TO	3
#define SMTP_SENDING_DATA		4
#define SMTP_SENDING_MESSAGE	5
#define SMTP_SENDING_QUIT		7
#define SMTP_SENDING_RSET		6
#define SMTP_QUIT_ACCEPTED		8

#define SMTP_UNKNOWN 0
#define SMTP_HELO 1
#define SMTP_VRFY 2
#define SMTP_MAIL_FROM 3
#define SMTP_RCPT_TO 4
#define SMTP_DATA 5
#define SMTP_RSET 6
#define SMTP_QUIT 7
#define SMTP_DOT 8
#define SMTP_IN_DATA 9


/* States:	0 - Socket Open
			1 - Server has greeted us
			2 - Server has accepted helo
			3 - Server has accepted MAIL FROM;
			4 - Server has accepted RCPT TO
			5 - Server is prepared to accept data
			6 - Server has acknowledged EOF
			7 - Server has acknowledged QUIT
*/


/* One SMTP session can carry multiple independent mail transactions. */
enum smtp_phase {
    SMTP_AWAIT_HELO,
    SMTP_AWAIT_MAIL,
    SMTP_AWAIT_RCPT,
    SMTP_AWAIT_DATA,
    SMTP_RECEIVING_DATA
};

#define SMTP_RECIPIENT_MAX 64
#define SMTP_MAX_MESSAGE_SIZE ((size_t)1024 * 1024)

enum smtp_data_error {
    SMTP_DATA_OK,
    SMTP_DATA_TOO_LARGE,
    SMTP_DATA_BAD_LINE,
    SMTP_DATA_TEMPORARY_FAILURE
};

struct smtp_deadline;
struct mail_checks;
struct dkim_results;

struct smtp_state {
    enum smtp_phase phase;
    int nState;
    char *szTo;
    char *szFrom;
    char *szMessage;
    const char *szRemoteIp;
    char helo[256];
    const struct mail_checks *checks;
    const char *spf_result;
    const struct dkim_results *dkim;
    char szUser[SMTP_RECIPIENT_MAX + 1];
    char szHost[SMTP_RECIPIENT_MAX + 1];
    size_t nMessageLen;
    size_t message_wire_length;
    size_t message_capacity;
    enum smtp_data_error message_error;
    int nRblResult;
    const struct smtp_deadline *deadline;
};

typedef int (*smtp_delivery_fn)(const struct smtp_state *);

/* line has a terminator at length and contains no NUL, CR, or LF before it. */
const char *smtp_process_line(struct smtp_state *state, char *line, size_t length,
                              smtp_delivery_fn deliver);
void smtp_discard_data(struct smtp_state *state, enum smtp_data_error error);
void smtp_reset_message(struct smtp_state *state);

#endif
