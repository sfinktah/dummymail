# dummymail changelog

## 1.1.0 — Check SPF and DKIM on receipt and share DNS with RBL

SPF and DKIM now run by default. Deliveries include `Received-SPF` and `Authentication-Results`. Checks are advisory. The daemon verifies DKIM before rewriting From or adding local headers and reports each checked signature separately. It removes untrusted incoming Authentication-Results after verification.

RBL, SPF and DKIM share a GNU Pth resolver with connected UDP, TCP fallback and bounded waits. RBL remains opt-in. Use `-a all` for all three, `-a none` to disable mail checks, or a comma-separated selection. The resolver uses the first nameserver in `/etc/resolv.conf` unless overridden by `-n` and `-p`.

HeavyThing (`CRYPTO=2ton`) is the default and recommended provider on Linux x86-64. The build applies the allocator fix to a copy of the pinned submodule's `heap.inc` and links with `-no-pie`. Use `make CRYPTO=openssl` for the portable build. Both providers verify RSA-SHA256 and Ed25519-SHA256. See [mail checks](MAIL-CHECKS.md) for build instructions and limits.

Added delivery tests for case-insensitive Reply-To detection before and after From, including preservation of folded fields. The loopback suite checks signed messages, multiple signatures, DNS failures, deadlines and progress across concurrent SMTP sessions.

## 1.0.3 — Limit SMTP sessions by network and replace the oldest eligible connection

Set `SMTP_CONNECTION_LIMIT` to 512 across listeners and `SMTP_SOURCE_LIMIT` to 8 per IPv4 /16 or IPv6 /64. `SMTP_IPV4_PREFIX` and `SMTP_IPV6_PREFIX` control the grouping.

When full, the daemon replaces the oldest session without a successful delivery after `SMTP_EVICTION_GRACE_SECONDS` (60 by default). At the source limit it considers only that network. If all candidates are protected, the newcomer receives `421`. `SMTP_BUSY_TIMEOUT_US` bounds the reply wait at 100,000 microseconds by default.

## 1.0.2 — Limit concurrent executable mailbox deliveries

Reserve a slot before creating temporary input. `SMTP_HANDLER_LIMIT` defaults to 8 across the daemon. Excess executable deliveries receive `451` while ordinary mailbox delivery continues.

## 1.0.1 — Validate RBL replies and bound GNU Pth UDP waits

Connected each UDP socket to its server. The local DNS parser checks packet bounds, transaction ID and question. `RBL_TIMEOUT_SECONDS` defaults to 20. Failed lookups record `-1` and let SMTP continue.

## 1.0.0 — Require a mailbox or catch-all for every recipient

Removed the exception for local parts containing `master` or `abuse`. Unknown recipients receive `550` unless a `%` catch-all applies. Existing role mailboxes still work.

## Earlier work

The following version numbers were assigned retrospectively to the changes committed on 2026-12-11. The commit IDs identify the original revisions. These versions had no release tags.

| Version | Commit | Change |
| --- | --- | --- |
| 0.9.10 | `dd7b789` | Restore delivery through mailbox symlinks and log failures while preserving `%` routing. |
| 0.9.9 | `5884161` | Release SMTP connection resources and verify loopback lifecycles. |
| 0.9.8 | `24ec911` | Bound SMTP DATA and reject incomplete messages explicitly (1 MiB limit). |
| 0.9.7 | `22c24b5` | Explain SMTP DATA acceptance and local testing. |
| 0.9.6 | `91ac283` | Enforce monotonic SMTP session and transaction deadlines. |
| 0.9.5 | `a9700f8` | Verify daemon privileges before accepting and identify IPv6 peers. |
| 0.9.4 | `6963f32` | Frame complete SMTP lines and send complete replies. |
| 0.9.3 | `17d7ddc` | Bound startup configuration and sample I/O. |
| 0.9.2 | `4a1eaa4` | Acknowledge SMTP messages after delivery and isolate transactions. |
| 0.9.1 | `b37240a` | Preserve SMTP recipient string termination. |
| 0.9.0 | `16a3141` | Add a GNU Pth build and test harness. |
