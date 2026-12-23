# dummymail
multi-fiber simple linux smtpd using libpth

has been handling my mail for 20 years, frequent uptime of over 1 year with no memory leaks.


## When SMTP DATA begins

A connection starts with the server greeting. The client sends HELO or EHLO, then MAIL FROM and RCPT TO. Once the server accepts the sender and recipient, DATA receives a `354` reply. That reply invites the client to send the headers and body. During this phase the daemon reads, validates, and buffers message lines in that connection's transaction. Sending those lines already uses CPU and memory, even before the mailbox or delivery handler is involved.

A line containing only a dot ends DATA. The daemon then tries to persist the message to the mailbox or hand it to the configured delivery program. The final `250` acknowledges successful delivery. A temporary delivery failure receives `451`, and an over-limit message receives `552`. If the connection closes or expires before the final reply, the sending server may retry. The default deadlines are five minutes for the next input line, ten minutes for one mail transaction, and thirty minutes for the whole connection.

## Capacity and retries

All listeners share the following compile-time defaults. Override them with `-D` flags in `DEFS` and rebuild from clean objects.

| Define | Default | Meaning |
| --- | ---: | --- |
| `SMTP_HANDLER_LIMIT` | 8 | Concurrent executable deliveries |
| `RBL_TIMEOUT_SECONDS` | 20 | UDP lookup timeout |

At most 8 executable deliveries run concurrently (`SMTP_HANDLER_LIMIT`). When all slots are busy, executable delivery returns `451` after DATA so the sender can retry. Ordinary mailbox delivery can continue.

With `-DRBL`, the daemon resolves the server name at startup. Each IPv4 lookup uses a connected UDP socket with a configurable GNU Pth timeout of 20 seconds by default. The local parser accepts direct A answers and recognizes negative SOA replies. Failed or unsupported lookups record `-1` and allow SMTP to continue.

## Virtual mailbox routing

Every recipient, including postmaster and abuse, needs an existing mailbox or a domain with a `%` catch-all.

SpamTrak subdomains without a virtual domain directory use the `spamtrak.org` directory. The `%` entry there allows recipients without an existing mailbox. Delivery uses the recipient's mailbox name.

A mailbox alias can point to an existing regular, non-executable file in the virtual spool or the system mail spool. Delivery failures identify the attempted route and the failing operation on `stderr`.

## Local build and tests

On Ubuntu or WSL, install the GNU Pth development package and a C toolchain.

```sh
sudo apt-get install build-essential libpth-dev python3
make all sample test
```

For an isolated daemon run, pass `-c` with a configuration containing only loopback listeners on unused high ports and `-s` with a temporary spool directory. The normal default spool remains `/var/spool/virtual`.
