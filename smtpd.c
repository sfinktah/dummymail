/* SMTPD.c 
	Core Proccesing Routines for SMTP compliant state based mail server 
	Copyright 2003 Cyrus Lesser and InterTEN Networking.
*/

#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>

#include "smtp.h"
#include "snprintf.h"


#define MACHINE_NAME "mail"


int exists(char *filename) {
	struct stat statbuf;

// Description of stat field /*{{{*/
/*
           struct stat {
               dev_t     st_dev;     / ID of device containing file /
               ino_t     st_ino;     / inode number /
               mode_t    st_mode;    / protection /
               nlink_t   st_nlink;   / number of hard links /
               uid_t     st_uid;     / user ID of owner /
               gid_t     st_gid;     / group ID of owner /
               dev_t     st_rdev;    / device ID (if special file) /
               off_t     st_size;    / total size, in bytes /
               blksize_t st_blksize; / blocksize for file system I/O /
               blkcnt_t  st_blocks;  / number of blocks allocated /
               time_t    st_atime;   / time of last access /
               time_t    st_mtime;   / time of last modification /
               time_t    st_ctime;   / time of last status change /
           };

 The following POSIX macros are defined to check the file type using the st_mode field:

           S_ISREG(m)  is it a regular file?

           S_ISDIR(m)  directory?

           S_ISCHR(m)  character device?

           S_ISBLK(m)  block device?

           S_ISFIFO(m) FIFO (named pipe)?

           S_ISLNK(m)  symbolic link? (Not in POSIX.1-1996.)

           S_ISSOCK(m) socket? (Not in POSIX.1-1996.)

       The following flags are defined for the st_mode field:

           S_IFMT     0170000   bit mask for the file type bit fields
           S_IFSOCK   0140000   socket
           S_IFLNK    0120000   symbolic link
           S_IFREG    0100000   regular file
           S_IFBLK    0060000   block device
           S_IFDIR    0040000   directory
           S_IFCHR    0020000   character device
           S_IFIFO    0010000   FIFO
           S_ISUID    0004000   set UID bit
           S_ISGID    0002000   set-group-ID bit (see below)
           S_ISVTX    0001000   sticky bit (see below)
           S_IRWXU    00700     mask for file owner permissions
           S_IRUSR    00400     owner has read permission
           S_IWUSR    00200     owner has write permission
           S_IXUSR    00100     owner has execute permission
           S_IRWXG    00070     mask for group permissions
           S_IRGRP    00040     group has read permission
           S_IWGRP    00020     group has write permission
           S_IXGRP    00010     group has execute permission
           S_IRWXO    00007     mask for permissions for others (not in group)
           S_IROTH    00004     others have read permission
           S_IWOTH    00002     others have write permission
           S_IXOTH    00001     others have execute permission
*//*}}}*/

	int r = stat(filename, &statbuf);
	return (r == 0) ? statbuf.st_mode : 0;
}


/* ValidMask: Checks that all characters inside a string match a mask */
/* Returns: 1 on valid
   0 on invalid
   */
int validmask(char *st, char *valid)
{
	int len, x;
	char ch;

	len = strlen(st);
	for (x = 0; x < len; x++)
	{
		if (x == len) break;  // Don't know why this was needed, but it was!
		ch = st[x];
		if (!strchr(valid, ch))
		{
			return 0;

		}
	}

	return 1;
}

/* Valid String: Determine whether a string comprises of a valid email address */
/* Returns: 1 on valid
   0 on invalid
   */

int validst(char *st)
{
#define VALIDST "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234567890.-_@+"
	return validmask(st, VALIDST);
}


#include <string.h>

inline char mytolower(char p) {
	if (p >= 'A' && p <= 'Z') p ^= 0x20;
		return p;
}

int spc_email_isvalid(char *address, char *user, char *host) {
	int         count = 0, user_count = 0;
	char        *c, *domain, *separator;
	int         file_found = 0;
	char        vdir[2 * SMTP_RECIPIENT_MAX + 2];
	static char *rfc822_specials = "()<>@,;:\\\"[]";
	FILE        *exist_file;

	/* first we validate the name portion (name@domain) */
	for (c = address;  *c;  c++) {
		*c = tolower((unsigned char)*c);
		if (*c == '\"' && (c == address || *(c - 1) == '.' || *(c - 1) == 
					'\"')) {
			while (*++c) {
				if (*c == '\"') break;
				if (*c == '\\' && (*++c == ' ')) continue;
				if (*c <= ' ' || *c >= 127) return 0;
			}

			if (!*c++) return 0;
			if (*c == '@') break;
			user_count ++;

			if (*c != '.') return 0;
			continue;
		}
		if (*c == '@') break;
		if (*c <= ' ' || *c >= 127) return 0;
		if (strchr(rfc822_specials, *c)) return 0;

	}
	if (c == address || *c != '@' || *(c - 1) == '.') return 0;
	separator = c;

	/* next we validate the domain portion (name@domain) */
	if (!*(domain = ++c)) return 0;
	{
		do {
			*c = tolower((unsigned char)*c);
			if (*c == '.') {
				// If the domain name starts with or has two periods (.) then it's wrong.
				if (c == domain || *(c - 1) == '.') return 0;
				count++;
			}
			// Check each character against allowables
			if (*c <= ' ' || *c >= 127) return 0;
			if (strchr(rfc822_specials, *c)) return 0;
		} while (*++c);

		if (count < 1) return 0;
	}


	// We should be in the working directory /var/spool/virtual/

	// Override x.y.z.spamtrak.org to be spamtrak.org
	char *p = strstr(domain, "spamtrak.org");
	if (p != NULL) {
		// But only if there isn't already a directory that matches (so we can bonuce .x.y.z.spamtrka.org
		if (!exists(domain)) {
			domain = p;
		}
	}


	/*
	char *q = strstr(domain, "streetfx.com.au");
	if ((q) != NULL) {
		domain = q;
	}
	*/

	/* Isolate the local part only while validating the mailbox. */
	*separator = '\0';

	// File-Found will be false from init at this point
	if (!file_found) {
		snprintf(vdir, sizeof(vdir), "%s/%s", domain, address);

		if (exists(vdir)) {
			file_found = 1;
		} else
		{
			snprintf(vdir, sizeof(vdir), "%s/%%", domain);	/* Wildcard domain? */

//           S_ISREG(m)  is it a regular file?
//
//           S_ISDIR(m)  directory?
//
//           S_ISCHR(m)  character device?
//
//           S_ISBLK(m)  block device?
//
//           S_ISFIFO(m) FIFO (named pipe)?
//
//           S_ISLNK(m)  symbolic link? (Not in POSIX.1-1996.)
//
//           S_ISSOCK(m) socket? (Not in POSIX.1-1996.)
// if (S_ISREG(exists(vdir))) ... 

			if (exists(vdir)) {
				file_found = 1; 
			}
		} 
	}

	strcpy(user, address);
	strcpy(host, domain);
	*separator = '@';

	return (file_found ? 1 : -1);
}


static void clear_message_buffer(struct smtp_state *state)
{
    FREE(state->szMessage);
    state->nMessageLen = 0;
    state->message_wire_length = 0;
    state->message_capacity = 0;
}

void smtp_reset_message(struct smtp_state *state)
{
    FREE(state->szFrom);
    FREE(state->szTo);
    clear_message_buffer(state);
    state->szUser[0] = '\0';
    state->szHost[0] = '\0';
    state->message_error = SMTP_DATA_OK;
    if (state->phase != SMTP_AWAIT_HELO)
        state->phase = SMTP_AWAIT_MAIL;
}

void smtp_discard_data(struct smtp_state *state, enum smtp_data_error error)
{
    if (state->phase != SMTP_RECEIVING_DATA ||
        state->message_error != SMTP_DATA_OK || error == SMTP_DATA_OK)
        return;

    state->message_error = error;
    clear_message_buffer(state);
}

static char *skip_spaces(char *text)
{
    return text + strspn(text, " \t");
}

static int command_is(const char *line, const char *command)
{
    size_t length = strlen(command);
    return strncasecmp(line, command, length) == 0 &&
        (line[length] == '\0' || line[length] == ' ' || line[length] == '\t');
}

static char *mailbox_argument(char *text)
{
    text = skip_spaces(text);
    if (*text == '<') {
        char *end = strrchr(++text, '>');
        if (!end || *skip_spaces(end + 1))
            return NULL;
        *end = '\0';
    } else {
        if (!*text)
            return NULL;
        char *end = text + strcspn(text, " \t");
        if (*skip_spaces(end))
            return NULL;
        *end = '\0';
    }
    return text;
}

static const char *store_recipient(struct smtp_state *state, char *address)
{
    if (state->phase == SMTP_AWAIT_DATA)
        return "550 5.1.2 Too many recipients\r\n";
    if (state->phase != SMTP_AWAIT_RCPT)
        return "503 5.5.1 Need MAIL FROM first\r\n";

    char *path = mailbox_argument(address);
    char *separator = path ? strchr(path, '@') : NULL;
    if (!separator || !validst(path) || strlen(path) > SMTP_RECIPIENT_MAX)
        return "553 5.1.3 Invalid recipient address\r\n";

    size_t user_length = separator - path;
    memcpy(state->szUser, path, user_length);
    state->szUser[user_length] = '\0';
    strcpy(state->szHost, separator + 1);
    int valid = spc_email_isvalid(path, state->szUser, state->szHost);
    if (valid == 0)
        return "553 5.1.3 Invalid recipient address\r\n";
    if (valid < 0)
        return "550 5.1.1 Recipient unknown\r\n";

    state->szTo = strdup(path);
    if (!state->szTo)
        return "451 4.3.0 Temporary server error\r\n";
    state->phase = SMTP_AWAIT_DATA;
    return "250 2.1.5 Recipient ok\r\n";
}

static const char *finish_message(struct smtp_state *state, smtp_delivery_fn deliver)
{
    state->nState = SMTP_DOT;
    const char *result = "451 4.3.0 Temporary delivery failure\r\n";
    switch (state->message_error) {
        case SMTP_DATA_OK:
            if (deliver && deliver(state) == 0)
                result = "250 2.0.0 Message accepted for delivery\r\n";
            break;
        case SMTP_DATA_TOO_LARGE:
            result = "552 5.3.4 Message exceeds fixed maximum message size\r\n";
            break;
        case SMTP_DATA_BAD_LINE:
            result = "554 5.6.0 Invalid message data\r\n";
            break;
        case SMTP_DATA_TEMPORARY_FAILURE:
            result = "451 4.3.0 Temporary server error\r\n";
            break;
    }
    smtp_reset_message(state);
    return result;
}

static void append_message_line(struct smtp_state *state, const char *line, size_t length)
{
    if (state->message_error != SMTP_DATA_OK)
        return;
    if (length && *line == '.') {
        line++;
        length--;
    }

    /* Account for the required CRLF even though the spool stores LF. */
    size_t remaining = SMTP_MAX_MESSAGE_SIZE - state->message_wire_length;
    if (remaining < 2 || length > remaining - 2) {
        smtp_discard_data(state, SMTP_DATA_TOO_LARGE);
        return;
    }

    size_t needed = state->nMessageLen + length + 2;
    if (needed > state->message_capacity) {
        size_t capacity = state->message_capacity ? state->message_capacity : 1024;
        while (capacity < needed)
            capacity *= 2;
        char *message = realloc(state->szMessage, capacity);
        if (!message) {
            smtp_discard_data(state, SMTP_DATA_TEMPORARY_FAILURE);
            return;
        }
        state->szMessage = message;
        state->message_capacity = capacity;
    }

    char *tail = state->szMessage + state->nMessageLen;
    memcpy(tail, line, length);
    tail[length] = '\n';
    tail[length + 1] = '\0';
    state->nMessageLen += length + 1;
    state->message_wire_length += length + 2;
}

const char *smtp_process_line(struct smtp_state *state, char *line, size_t length,
                              smtp_delivery_fn deliver)
{
    state->nState = SMTP_UNKNOWN;

    if (state->phase == SMTP_RECEIVING_DATA) {
        if (length == 1 && *line == '.')
            return finish_message(state, deliver);
        append_message_line(state, line, length);
        return NULL;
    }

    if (command_is(line, "HELO") || command_is(line, "EHLO")) {
        const char *name = skip_spaces(line + 4);
        if (!*name)
            return "501 5.5.2 Missing greeting argument\r\n";
        size_t size = strlen(name);
        while (size && (name[size - 1] == ' ' || name[size - 1] == '\t'))
            size--;
        if (size >= sizeof(state->helo))
            size = 0;
        memcpy(state->helo, name, size);
        state->helo[size] = 0;
        smtp_reset_message(state);
        state->phase = SMTP_AWAIT_MAIL;
        state->nState = SMTP_HELO;
        return "250 " MACHINE_NAME "\r\n";
    }
    if (strcasecmp(line, "QUIT") == 0) {
        state->nState = SMTP_QUIT;
        return "221 2.0.0 " MACHINE_NAME " closing connection\r\n";
    }
    if (strcasecmp(line, "NOOP") == 0)
        return "250 2.0.0 OK\r\n";
    if (strcasecmp(line, "RSET") == 0) {
        smtp_reset_message(state);
        state->nState = SMTP_RSET;
        return "250 2.0.0 Reset state\r\n";
    }
    if (strncasecmp(line, "MAIL FROM:", 10) == 0) {
        if (state->phase == SMTP_AWAIT_HELO)
            return "503 5.5.1 Need HELO first\r\n";
        char *path = mailbox_argument(line + 10);
        if (!path)
            return "501 5.5.2 Invalid sender address\r\n";
        smtp_reset_message(state);
        state->szFrom = strdup(path);
        if (!state->szFrom)
            return "451 4.3.0 Temporary server error\r\n";
        state->phase = SMTP_AWAIT_RCPT;
        state->nState = SMTP_MAIL_FROM;
        return "250 2.1.0 Sender ok\r\n";
    }
    if (strncasecmp(line, "RCPT TO:", 8) == 0)
        return store_recipient(state, line + 8);
    if (strcasecmp(line, "DATA") == 0) {
        if (state->phase != SMTP_AWAIT_DATA)
            return "503 5.5.1 Need RCPT TO first\r\n";
        state->phase = SMTP_RECEIVING_DATA;
        return "354 Enter mail, end with a dot on a line by itself\r\n";
    }
    return "500 5.5.1 Command unrecognized\r\n";
}
