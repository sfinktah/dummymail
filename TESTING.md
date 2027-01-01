# Testing dummymail on WSL

From PowerShell in the repository root, run the full suite against your current files.

```powershell
pwsh -NoProfile -File .\test-wsl.ps1
```

The default distribution is Ubuntu-24.04. Use `-Distribution <name>` for another installed Ubuntu distribution. The launcher stops on the first failure and exits nonzero. Look for `Passed dummymail tests (full)` at the end.

## One-time setup

List installed distributions with `wsl.exe --list --verbose`. If necessary, install Ubuntu with `wsl.exe --install -d Ubuntu-24.04` and complete setup with an ordinary Linux user. In that distribution, install the build and test tools.

```sh
sudo apt-get update
sudo apt-get install build-essential git libpth-dev fasm patch python3 python3-cryptography coreutils util-linux mount
```

The default Linux x86-64 build uses HeavyThing. Initialize the pinned submodule from the repository root in the same environment you use for Git.

```sh
git submodule update --init -- vendor/2ton/heavything
```

Use a trusted checkout. The full run explicitly starts the privileged stage as WSL root, including its build. To run only as the ordinary WSL user, use `-Suite user`.

## Select a suite

```powershell
.\test-wsl.ps1 -Suite user
.\test-wsl.ps1 -Suite normal
.\test-wsl.ps1 -Suite sanitized
.\test-wsl.ps1 -Suite rbl
.\test-wsl.ps1 -Suite privileged
```

| Suite | Checks |
| --- | --- |
| `full` | Runs normal, sanitized, RBL and privileged in order. |
| `user` | Runs normal, sanitized and RBL. |
| `normal` | Builds the daemon and sample, runs all C suites and the SMTP smoke daemon, then tests the standard daemon. |
| `sanitized` | Repeats the build, C suites and smoke daemon under AddressSanitizer and UndefinedBehaviorSanitizer. Leak detection is enabled. Stack-use-after-return detection is disabled for GNU Pth fiber stacks. |
| `rbl` | Builds the RBL-enabled daemon with signed and unsigned `char` in separate directories. Runs the local DNS responder and timeout tests with a one-second override for each build. The RBL daemon stays stopped to avoid external DNS. |
| `privileged` | Exercises real and saved credentials, checks the running daemon dropped to UID/GID 8, and repeats delivery with a temporary system mailbox in a private mount namespace. |

Each build copies the current Makefile, C sources, headers and test scripts into a fresh Linux directory under `/tmp`. Uncommitted changes are included. The harness normalizes CRLF in the copy, ignores stale build products and removes its temporary build tree on exit. It uses temporary configurations, spools and loopback listeners. The privileged test mounts a temporary filesystem over `/var/mail` only inside its private namespace.

The smoke daemon uses shorter deadlines, three total sessions, two per network, a one-second eviction grace period and one executable handler slot. It checks IPv4 and IPv6 delivery, aliases, recipient rejection, retries, eviction, deadlines and descriptor cleanup. The standard daemon runs delivery and alias checks with production defaults.

`tests/auth_loopback.py` starts the smoke daemon with all three checks and a private UDP/TCP DNS responder. It signs messages with disposable keys before opening the timed session. Other SMTP tests pass `-a none` explicitly. No mail checks contact public DNS.

The WSL harness reads the pinned submodule and allocator patch under `vendor/2ton`. Make applies the patch to a temporary copy and checks its SHA-256 before assembly. To test the optional OpenSSL provider, install `libssl-dev` and run the following in Ubuntu.

```sh
CRYPTO=openssl python3 -I tests/wsl.py normal
CRYPTO=openssl python3 -I tests/wsl.py sanitized
```

The sanitizer instruments the C code only. The assembly is exercised through the same independent signature and SMTP tests.

## Run directly in Ubuntu

From the repository root, select one stage per invocation.

```sh
python3 -I tests/wsl.py normal
python3 -I tests/wsl.py sanitized
python3 -I tests/wsl.py rbl
sudo python3 -I tests/wsl.py privileged
```

To debug one C test in a clean Linux checkout, build and run its binary directly. Substitute the name of any `tests/test_*.c` file without its extension.

```sh
make -j2 .test-build/test_recipient
./.test-build/test_recipient
```

For a manual full build in that checkout, run `make -j2 all sample test`. Run `python3 tests/smtp_loopback.py ./dummymail --standard` to check the standard daemon. Use a fresh build directory when changing compiler flags.

## Diagnose a failure

- The normal and sanitized runs each wait about 20 seconds in `test_rbl` for an intentionally unanswered loopback query. Each harness command has a 180-second timeout.
- Invalid listener, unavailable mailbox and handler failure messages are expected in negative tests. Check the exit status and the last suite printed. Re-run that stage on its own to reproduce a failure.
- AddressSanitizer warns that `makecontext` and `swapcontext` have limited support. GNU Pth uses these for fiber switching. Investigate any actual sanitizer error or failed assertion separately.
- If the standard daemon greets with `421`, check the five-minute load average with `uptime`. The standard build retains its load limit of 5.
- If `unshare` or `mount` fails, verify WSL 2 and mount namespace support. The `user` suite omits the privileged checks. Never mount a test spool over the host mail directory manually.
