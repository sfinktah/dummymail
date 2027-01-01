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

**HeavyThing is the default and recommended DKIM provider on Linux x86-64.** Plain `make` selects `CRYPTO=2ton`. It builds the daemon using the pinned [HeavyThing submodule](https://github.com/sfinktah/HeavyThing) for SHA-256, RSA and Ed25519. The build patches and verifies a copy of the allocator, leaving the submodule unchanged. The daemon has no OpenSSL dependency.

From the repository root on Ubuntu or WSL, initialize the submodule, build and test. Python cryptography generates disposable signing keys for the tests.

```sh
sudo apt-get install build-essential git libpth-dev fasm patch python3 python3-cryptography
git submodule update --init -- vendor/2ton/heavything
make all sample test
```

HeavyThing uses absolute addresses. The build passes `-no-pie`, so Linux cannot randomize the load address of the main executable. If you require a position-independent executable (PIE) or build on another architecture, select OpenSSL. This uses the toolchain's normal PIE settings and needs neither FASM nor the submodule.

```sh
sudo apt-get install build-essential libpth-dev libssl-dev python3 python3-cryptography
make CRYPTO=openssl all sample test
```

To install in `/usr/local/sbin`, run `sudo make install` for HeavyThing or `sudo make CRYPTO=openssl install` for OpenSSL. Changing `CRYPTO` relinks the daemon. Run `make clean` before changing compiler flags.

Run `pwsh -NoProfile -File .\test-wsl.ps1` from PowerShell for the full WSL harness. See [TESTING.md](TESTING.md) for setup, individual suites and the root-only checks.

For an isolated daemon run, pass `-c` with a configuration containing only loopback listeners on unused high ports and `-s` with a temporary spool directory. The normal default spool remains `/var/spool/virtual`.
