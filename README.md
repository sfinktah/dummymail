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
| `SMTP_CONNECTION_LIMIT` | 512 | Total sessions across listeners |
| `SMTP_SOURCE_LIMIT` | 8 | Sessions per network prefix |
| `SMTP_IPV4_PREFIX` | 16 | IPv4 network bits, including IPv4-mapped peers |
| `SMTP_IPV6_PREFIX` | 64 | IPv6 network bits |
| `SMTP_EVICTION_GRACE_SECONDS` | 60 | Minimum connection age for eviction |
| `SMTP_HANDLER_LIMIT` | 8 | Concurrent executable deliveries |
| `SMTP_BUSY_TIMEOUT_US` | 100000 | Microseconds allowed to send a capacity rejection |
| `RBL_TIMEOUT_SECONDS` | 20 | Total RBL lookup budget in seconds |
| `MAIL_DNS_SECONDS` | 20 | Separate budget in seconds for each of SPF and DKIM |
| `MAIL_CHECK_LIMIT` | 64 | Concurrent checks across all listeners |

When a new connection needs a slot, the daemon closes the oldest session that has reached the grace period and has never successfully delivered mail. At the source limit, only sessions in the incoming network prefix qualify. At the global limit alone, any prefix qualifies. If no session qualifies, the new connection receives `421`.

Age runs from acceptance, regardless of activity. A successful delivery protects the connection from eviction even after RSET. Normal deadlines still apply. Eviction discards unfinished DATA and expires pending handler waits. Independent relays within one prefix share the same allowance.

At most 8 executable deliveries run concurrently (`SMTP_HANDLER_LIMIT`). When all slots are busy, executable delivery returns `451` after DATA so the sender can retry. Ordinary mailbox delivery can continue.

## Mail checks

SPF and DKIM run by default. The daemon writes `Received-SPF` and `Authentication-Results` into the delivered message. RBL is opt-in via `-a all` or a build with `-DRBL`. To override the defaults use a list such as `-a spf,dkim`, a single check such as `-a dkim`, or `-a none` to disable mail-check DNS requests. All three use the first nameserver in `/etc/resolv.conf` or a numeric resolver supplied with `-n`. The DNS port defaults to 53 and can be set with `-p`.

```sh
./dummymail -c ./dummymail.conf -s /var/spool/virtual -a spf,dkim -n 127.0.0.1
```

The checks leave acceptance and delivery policy unchanged. SPF uses the SMTP peer and envelope sender. DKIM verifies the original DATA before the mailbox rewrite. The recorded verdict describes the incoming message. Rechecking the signature after dummymail replaces From can fail. RBL sends the reversed IPv4 address to the Barracuda DNS blocklist through the configured resolver and keeps its `X-SpamTrak-RBL-Result` header. Check the resolver and blocklist access policy before enabling it. See [mail checks and security report applicability](MAIL-CHECKS.md) for examples, limits and 2ton build details.

## Virtual mailbox routing

Every recipient, including postmaster and abuse, needs an existing mailbox or a domain with a `%` catch-all.

SpamTrak subdomains without a virtual domain directory use the `spamtrak.org` directory. The `%` entry there allows recipients without an existing mailbox. Delivery uses the recipient's mailbox name.

A mailbox alias can point to an existing regular, non-executable file in the virtual spool or the system mail spool. Delivery failures identify the attempted route and the failing operation on `stderr`.

## Local build and tests

Run `pwsh -NoProfile -File .\test-wsl.ps1` from PowerShell for the full WSL harness. See [TESTING.md](TESTING.md) for setup, individual suites and the root-only checks.

On Ubuntu or WSL, the portable build uses OpenSSL for DKIM. The test suite generates disposable signing keys with Python cryptography.

```sh
sudo apt-get install build-essential libpth-dev libssl-dev python3 python3-cryptography
make all sample test
```

For Linux x86-64, the 2ton build uses the pinned [HeavyThing submodule](https://github.com/sfinktah/HeavyThing) and builds without linking OpenSSL. The build applies the allocator fix in the build directory. Use the same provider option when installing.

```sh
sudo apt-get install build-essential libpth-dev fasm patch python3 python3-cryptography
git submodule update --init -- vendor/2ton/heavything
make CRYPTO=2ton all test
```

For an isolated daemon run, pass `-c` with a configuration containing only loopback listeners on unused high ports and `-s` with a temporary spool directory. The normal default spool remains `/var/spool/virtual`.
