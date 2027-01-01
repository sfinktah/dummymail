# Linux mail checks

## Which 2ton changes reach dummymail?

**The allocator patch reaches RSA verification.** I compared HeavyThing 1.24 (`1fe5960`) with the local `sfink-security-patch1` working tree. Three of the 19 includes in [dkim_2ton.asm](dkim_2ton.asm) changed. I assembled the release, the working tree, and three copies of the release with one changed include apiece. Only the `heap.inc` substitution changed the object. It produced exactly the same object as the full working tree.

| HeavyThing file | Effect on this build |
| --- | --- |
| `heap.inc` | DKIM's RSA public operation initializes this heap and allocates big integers and a Montgomery context. The patch checks negative Linux mapping results and size arithmetic. Use the patched allocator. A fatal allocation failure can still terminate the process. |
| `ht_defaults.inc` | The TLS server blinding and client session-cache defaults changed. The DKIM build includes neither TLS endpoint. The object matched the original. |
| `syscall.inc` | Adds constants for `openat2` and `getrandom`. The assembly adapter uses neither. The object matched the original. |
| `sha2.inc`, `bigint.inc`, `curve25519.inc`, `ed25519.inc` | Unchanged. No calling convention changes were required. |

The comparison used FASM 1.73.32 on Ubuntu 24.04 x86-64. The SHA-256 of the release-based object was `941c49facbaaf7e58e7829c57f7af0569091147329a7a26341ff4f2b6a78485a`. The working-tree, heap-only and final submodule builds all produced `564bc1f3e4ae5115a171632504c073d7562535ab3247e91ba76235cb9fd875d6`. These identify the specific adapter and source snapshots tested. The unmodified release also passed the normal mail tests, which don't simulate kernel allocation failures.

The [submodule](.gitmodules) pins [sfinktah/HeavyThing at 1fe5960](https://github.com/sfinktah/HeavyThing/tree/1fe5960807edf759a9eea4d75e3952c0e00918bd). That commit lacks the local patch. The [Makefile](Makefile) reads the includes directly from `vendor/2ton/heavything/` except for the allocator. It applies [the allocator diff](vendor/2ton/heap-1.24.patch) to an LF-normalized copy of that tree's `heap.inc` in `.test-build/` and verifies the result before assembly. The submodule stays clean. When updating it, check whether upstream already includes the fix and retire the local diff if so. No sibling 2ton working tree is needed.

## Build and run

HeavyThing (`CRYPTO=2ton`) is the default and recommended provider on Linux x86-64. Install FASM and GNU patch along with the [build and test dependencies](README.md#local-build-and-tests).

```sh
git submodule update --init -- vendor/2ton/heavything
make all test
./dummymail -c ./dummymail.conf -s /var/spool/virtual -a all
```

The 2ton adapter uses its SHA-256, Ed25519 verification and RSA public arithmetic. [dkim_2ton.c](dkim_2ton.c) reads a DER RSA SubjectPublicKeyInfo and checks the entire PKCS#1 v1.5 SHA-256 encoding. It accepts odd public exponents of at least 3 that fit in 32 bits. [dkim.c](dkim.c) handles the mail format, canonicalization and bounded base64 decoding. SPF requires no signature primitives. DNS transaction IDs come from Linux `getrandom`.

The assembly uses absolute addresses, so this provider links the daemon with `-no-pie`. The adapter declares a non-executable GNU stack. The tested 2ton daemon linked GNU Pth, libresolv and libc without libcrypto. The Python test signer is separate. Run `make CRYPTO=openssl` to select the portable OpenSSL EVP provider and retain the toolchain's normal PIE setting. Rebuild from clean objects when changing compiler definitions.

### Policy and result headers

SPF and DKIM run by default. RBL is optional. Select a comma-separated subset with `-a spf,dkim`, or use `-a all` or `-a none`. A runtime selection replaces the defaults. Results are advisory. A temporary check error by itself permits delivery. The existing SMTP deadlines and delivery outcome still govern the final response.

An illustrative delivery with one signature has these fields after the local Received trace.

```text
Received-SPF: pass (sender IP is 192.0.2.1)
    receiver=localhost; identity=mailfrom; client-ip=192.0.2.1;
    helo=mx.example.net;
    envelope-from="sender@example.net";
Authentication-Results: localhost;
    dkim=pass header.d=example.net
     header.i=@example.net header.s=mail header.b=aB3deF7h;
    spf=pass (sender IP is 192.0.2.1) smtp.mailfrom=sender@example.net
```

The authentication service identifier defaults to `localhost`, matching dummymail's local receiver trace. Set `MAIL_AUTHSERV_ID` to a C string literal containing the receiving service's DNS name when building for a named site. The sender cannot choose this identifier.

| Header | Meaning |
| --- | --- |
| `X-SpamTrak-RBL-Result` | Once per connection before greeting. Historical values are 0 for a direct A answer, 6 for a negative SOA and -1 for unknown. IPv4-mapped IPv6 uses the embedded address. Native IPv6 is unknown. |
| `Received-SPF` | SPF verdict, receiver, client IP, HELO and envelope sender when present. A null sender uses the HELO domain. The receiver quotes or omits unsafe values. |
| `Authentication-Results` | SPF records `smtp.mailfrom` or `smtp.helo`. Each checked DKIM signature has a separate result with domain, identity, selector and distinguishing signature prefix where available. Unsigned messages report `dkim=none`. A domain on a failed result identifies the claim being checked. Only a pass confirms it. |

The check runs on dot-unstuffed DATA with CRLF restored. Only then does the delivery writer insert local results, move the original From into X-Originally-From, add Reply-To where needed and rewrite From. The original DKIM-Signature remains for reference. Verification of the rewritten mailbox copy can fail because the signed headers have changed.

With authentication enabled the public SMTP listener treats incoming Authentication-Results as untrusted and drops each entire field, including folded continuations, after verification. It preserves ARC fields and earlier Received-SPF traces below the local trace. Only trust results inserted by the receiving service. This daemon does not evaluate DMARC, ARC or Microsoft composite authentication. Behind an SMTP proxy, the peer is the proxy unless the connection preserves the original address. See [RFC 8601](https://www.rfc-editor.org/rfc/rfc8601.html), [RFC 6008](https://www.rfc-editor.org/rfc/rfc6008.html) and [Microsoft's authentication header reference](https://learn.microsoft.com/en-us/defender-office-365/message-headers-eop-mdo).

### Resolver and implementation limits

- [mail_dns.c](mail_dns.c) uses the first nameserver in `/etc/resolv.conf` or the numeric `-n` address and `-p` port. This replaces the RBL-specific startup hostname resolution. Use a trusted recursive resolver with access to the configured blocklist. DNS lookups disclose the queried names, which may include SPF macro data. There is no local DNSSEC validation, cache or secondary-server failover.
- Connected, nonblocking UDP and TCP sockets wait with GNU Pth events. The parser checks the transaction and question, follows bounded answer aliases and keeps individual TXT records separate. Truncated UDP replies retry over TCP. Limits include 16 KiB packets, 64 returned values, 8 KiB of decoded results and 128 queries per check. Each check has a 20-second budget by default, shortened by the SMTP deadline. The shared limit is 64 active checks. Busy checks return unknown or temperror.
- [spf.c](spf.c) handles all, ip4, ip6, a, mx, ptr, exists, include and redirect, with qualifiers, CIDR matching and domain macros. It limits recursive DNS terms to ten and void lookups to two. It does not fetch explanation text. The local policy limits token count and accepts only letters, digits, hyphens and underscores in DNS labels. Expansions outside those limits can return permerror. See [RFC 7208](https://www.rfc-editor.org/rfc/rfc7208.html).
- [dkim.c](dkim.c) supports simple and relaxed header and body canonicalization, folded values, repeated signed headers, RSA-SHA256 with 1024–4096-bit keys and Ed25519-SHA256. It checks up to eight signatures under a shared deadline. Limits include 128 KiB of headers, 512 fields and 64 tags per list. A pass requires one From header covered by the signature, a single key TXT record and coverage of the full canonical body. SHA-1 and partial-body signatures do not pass. See [RFC 6376](https://www.rfc-editor.org/rfc/rfc6376.html), [RFC 8301](https://www.rfc-editor.org/rfc/rfc8301.html), [RFC 8463](https://www.rfc-editor.org/rfc/rfc8463.html) and [RFC 8017](https://www.rfc-editor.org/rfc/rfc8017.html).

## Existing security report applicability

This assessment maps the existing reviews to local source and build inputs. It does not establish what is deployed. The sources are dummymail's `SECURITY-REVIEW.md` and `SECURITY-REVIEW-COMBINED.md`, and the separate 2ton working tree's `SECURITY-REVIEW.md`, `AUDIT-COMPARISON-1.24.md` and `PATCH-STATUS-1.24.md`. The GitHub submodule does not contain those local reviews.

| Reported area | Applicability |
| --- | --- |
| Dummymail DNS bounds, reply identity and unbounded waits | Earlier fixes in `fb07918` applied to the old RBL path. The replacement uses the bounded libc nameserver routines, retains peer, transaction and question checks, and applies one deadline across retries. The RBL test still exercises the shared parser and a wrong-source datagram. |
| Dummymail connection and DATA pressure, delivery stalls | Still relevant. Session and handler caps remain. DNS adds a socket per active check, and DATA stays resident until delivery. The check cap and deadlines bound additional concurrency. There is still no global DATA byte budget. A blocking filesystem operation such as fsync can delay other fibers. |
| Dummymail transaction state, delivery acknowledgement, routing, privileges and trace fields | Earlier fixes enforce phases, reset each envelope, wait for delivery, check recipient existence or a catch-all, drop privileges before accepting and preserve address families. This change keeps the peer result per connection and computes SPF and DKIM on a delivery-local copy. Trusted spool permissions, aliases, executable targets and access to diagnostic logs still matter. Direct SMTP remains plaintext. |
| HeavyThing DNS expansion, alias requery, callback ownership and cleanup | The daemon does not include `epoll_dns.inc` or the web client. The local patch records cleanup and lifetime changes. The later report's DNS expansion and requery items 5 and 6 are not covered by the reviewed patch hunks. Treat those findings as outstanding for HeavyThing resolver consumers pending confirmation. |
| HeavyThing base64 and buffer wrappers, X.509 and SSH RSA checking | Those modules are outside the adapter. The reviewed SSH verifier is protocol-specific and uses SHA-1. DKIM verifies a complete SHA-256 signature encoding independently. No private key, HeavyThing random generator or TLS/SSH handshake is used by the receiver. |
| Other HeavyThing applications and examples | The patch record still lists limits on TLS certificate identity and DHE verification, legacy SSH trust and algorithms, HTTP resource budgets, chat credential storage and bundled example keys. These matter to their respective programs. The HTTP, PNG, file, worker, chat and transport paths are absent from the mail adapter. The separate dummymail sample is also outside the mail-check path. |

## Verification scope

The Linux harness exercised both providers with independent ephemeral keys, valid signatures, changed headers and bodies, revoked and missing keys, duplicate fields, SPF recursion and void limits, IPv4 and IPv6, DNS truncation and fragmented TCP, concurrent SMTP progress and transaction expiry. Normal and ASan/UBSan suites passed for both builds. GNU Pth context switching limits ASan coverage and the assembler is uninstrumented. Signed and unsigned char RBL runs and the separate WSL privilege and private-spool tests passed. All SMTP and DNS fixtures were local. These checks are interoperability tests, not a certification of either provider.
