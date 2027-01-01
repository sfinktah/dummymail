import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager


def unused_port(family, host):
    with socket.socket(family) as listener:
        listener.bind((host, 0))
        return listener.getsockname()[1]


def receive(file, expected):
    response = file.readline()
    assert response.startswith(expected) and response.endswith(b"\r\n"), response


def command(sock, file, line, expected):
    sock.sendall(line + b"\r\n")
    receive(file, expected)


@contextmanager
def session(host, port, expect=b"220", source=None):
    bind = (source, 0) if source else None
    with socket.create_connection((host, port), timeout=4, source_address=bind) as sock:
        with sock.makefile("rb") as file:
            receive(file, expect)
            yield sock, file


def begin_message(sock, file, recipient=b"inbox"):
    command(sock, file, b"MAIL FROM:<sender@example.test>", b"250")
    command(sock, file, b"RCPT TO:<" + recipient + b"@example.test>", b"250")
    command(sock, file, b"DATA", b"354")


def send_message(sock, file, body, expected=b"250"):
    sock.sendall(b"Subject: Local smoke test\r\n\r\n" + body + b"\r\n.\r\n")
    receive(file, expected)


def wait_until_ready(proc, host, port):
    stop = time.monotonic() + 5
    while time.monotonic() < stop:
        if proc.poll() is not None:
            raise AssertionError(f"Daemon exited with {proc.returncode}")
        try:
            with session(host, port) as (sock, file):
                command(sock, file, b"QUIT", b"221")
                assert file.readline() == b""
            return
        except ConnectionRefusedError:
            time.sleep(.05)
    raise AssertionError("Daemon did not open its loopback listener")


def wait_for_descriptors(proc, baseline):
    for _ in range(40):
        if len(os.listdir(f"/proc/{proc.pid}/fd")) == baseline:
            return
        time.sleep(.025)
    raise AssertionError("Connection descriptors did not return to baseline")


def check_transactions(host, ipv4_port, ipv6_port, mailbox):
    with session(host, ipv4_port) as (sock, file):
        command(sock, file, b"EHLO localhost", b"250")
        command(sock, file, b"MAIL FROM:<sender@example.test>", b"250")
        for missing in (b"missing", b"postmaster", b"abuse", b"xmasterx", b"xabusex"):
            command(sock, file, b"RCPT TO:<" + missing + b"@example.test>", b"550")
        command(sock, file, b"RCPT TO:<inbox@example.test>", b"250")
        command(sock, file, b"DATA", b"354")
        send_message(sock, file, b"first message")
        begin_message(sock, file)
        send_message(sock, file, b"second message")
        command(sock, file, b"QUIT", b"221")

    with session("::1", ipv6_port) as (sock, file):
        command(sock, file, b"EHLO localhost", b"250")
        begin_message(sock, file, b"unavailable")
        send_message(sock, file, b"not written", b"451")
        begin_message(sock, file)
        send_message(sock, file, b"IPv6 delivery")
        command(sock, file, b"QUIT", b"221")

    stored = mailbox.read_bytes()
    for line in (b"first message", b"second message", b"IPv6 delivery"):
        assert stored.count(line + b"\n") == 1, stored
    assert b"from 127.0.0.1" in stored and b"from ::1" in stored
    assert b"not written" not in stored


def check_aliases(host, port, mailbox, root):
    recipients = (
        (b"sfinktah@spamtrak.org", b"apex mailbox alias"),
        (b"sfinktah@dummymail.spamtrak.org", b"explicit subdomain mailbox alias"),
        (b"sfinktah@branch.spamtrak.org", b"wildcard subdomain mailbox alias"),
    )
    with session(host, port) as (sock, file):
        command(sock, file, b"EHLO localhost", b"250")
        for recipient, body in recipients:
            command(sock, file, b"MAIL FROM:<sender@example.test>", b"250")
            command(sock, file, b"RCPT TO:<" + recipient + b">", b"250")
            command(sock, file, b"DATA", b"354")
            send_message(sock, file, body)
        command(sock, file, b"MAIL FROM:<sender@example.test>", b"250")
        command(sock, file, b"RCPT TO:<unknown@dummymail.spamtrak.org>", b"250")
        command(sock, file, b"DATA", b"354")
        send_message(sock, file, b"Message admitted by the existing catch-all")
        command(sock, file, b"QUIT", b"221")

    stored = mailbox.read_bytes()
    for recipient, body in recipients:
        assert stored.count(body + b"\n") == 1, stored
        assert b"for <" + recipient + b">" in stored
    named_mailbox = (root / "spamtrak.org" / "unknown").read_bytes()
    assert b"Message admitted by the existing catch-all" in named_mailbox
    assert b"Message admitted by the existing catch-all" not in stored


def check_handlers(host, port, domain):
    handler = domain / "handler"
    handler.write_text("#!/bin/sh\ncat > /dev/null\ntouch example.test/started\n"
                       "while [ ! -e example.test/release ]; do sleep .02; done\n")
    handler.chmod(0o755)
    with session(host, port) as (first, pending), session(host, port) as (second, file):
        for sock, stream in ((first, pending), (second, file)):
            command(sock, stream, b"EHLO localhost", b"250")
        begin_message(first, pending, b"handler")
        first.sendall(b"Subject: held\r\n\r\npending\r\n.\r\n")
        for _ in range(80):
            if (domain / "started").exists():
                break
            time.sleep(.01)
        else:
            raise AssertionError("Handler did not start")
        begin_message(second, file, b"handler")
        send_message(second, file, b"busy", b"451")
        begin_message(second, file)
        send_message(second, file, b"ordinary delivery while busy")
        (domain / "release").touch()
        receive(pending, b"250")
        begin_message(second, file, b"handler")
        send_message(second, file, b"slot reused")


def check_eviction(host, port, ipv6_port):
    # A failed delivery and NOOP do not protect the oldest session. The
    # source limit applies even when the two addresses differ in octet three.
    with session("::1", ipv6_port) as other, session(host, port) as first, \
            session(host, port, source="127.0.1.2") as second:
        command(*first, b"EHLO localhost", b"250")
        begin_message(*first, b"unavailable")
        send_message(*first, b"failed delivery", b"451")
        with session(host, port, b"421"):
            pass
        time.sleep(1.1)
        command(*first, b"NOOP", b"250")
        with session(host, port) as replacement:
            assert first[1].readline() == b""
            command(*other, b"QUIT", b"221")
            command(*second, b"QUIT", b"221")
            command(*replacement, b"QUIT", b"221")

    # Global pressure skips the oldest successful sender, even after RSET.
    with session(host, port) as sender, session("::1", ipv6_port) as oldest, \
            session(host, port) as younger:
        command(*sender, b"EHLO localhost", b"250")
        begin_message(*sender)
        send_message(*sender, b"protected delivery")
        command(*sender, b"RSET", b"250")
        command(*oldest, b"EHLO localhost", b"250")
        begin_message(*oldest)
        oldest[0].sendall(b"Subject: unfinished\r\n\r\npartial body\r\n")
        time.sleep(1.1)
        with session(host, port, source="127.1.0.1") as replacement:
            assert oldest[1].readline() == b""
            command(*sender, b"QUIT", b"221")
            command(*younger, b"QUIT", b"221")
            command(*replacement, b"QUIT", b"221")


def check_cleanup(proc, host, port, ipv6_port, mailbox):
    fd_dir = f"/proc/{proc.pid}/fd"
    baseline = len(os.listdir(fd_dir))

    check_eviction(host, port, ipv6_port)
    wait_for_descriptors(proc, baseline)
    assert b"partial body" not in mailbox.read_bytes()

    # Two slots per source and three total, shared across both listeners.
    with session(host, port) as (first, first_file):
        with session(host, port) as (second, second_file):
            with session(host, port, expect=b"421"):
                pass
            with session("::1", ipv6_port) as (third, third_file):
                with session("::1", ipv6_port, expect=b"421"):
                    pass
                command(third, third_file, b"QUIT", b"221")
            command(first, first_file, b"QUIT", b"221")
            command(second, second_file, b"QUIT", b"221")
    wait_for_descriptors(proc, baseline)

    with session(host, port) as (sock, file):
        sock.sendall(b"NOOP")
        sock.shutdown(socket.SHUT_WR)
        assert file.readline() == b""
    wait_for_descriptors(proc, baseline)

    with session(host, port) as (_, file):
        assert file.readline() == b""
    wait_for_descriptors(proc, baseline)

    # Valid DATA lines keep arriving before the idle timeout.
    # The transaction still ends without a final acknowledgement.
    with session(host, port) as (sock, file):
        command(sock, file, b"EHLO localhost", b"250")
        begin_message(sock, file)
        stop = time.monotonic() + 4.5
        while time.monotonic() < stop:
            if select.select([sock], [], [], .12)[0]:
                assert file.readline() == b""
                break
            sock.sendall(b"discarded on deadline\r\n")
        else:
            raise AssertionError("Ongoing DATA outlived the transaction deadline")
    wait_for_descriptors(proc, baseline)
    assert b"discarded on deadline" not in mailbox.read_bytes()

def main():
    standard = "--standard" in sys.argv[2:]
    system_spool = "--system-spool" in sys.argv[2:]
    if system_spool:
        if os.geteuid() != 0 or os.path.samefile("/proc/self/ns/mnt", "/proc/1/ns/mnt"):
            raise RuntimeError("System spool test requires a private root mount namespace")
        # This mount lasts only for the test namespace. Never write to the host spool.
        subprocess.run(["mount", "-t", "tmpfs", "-o", "size=4m,mode=0755",
                        "tmpfs", "/var/mail"], check=True)
    with tempfile.TemporaryDirectory(prefix="dummymail-loopback-") as directory:
        root = Path(directory)
        domain = root / "example.test"
        domain.mkdir()
        unavailable = domain / "unavailable"
        unavailable.mkdir()
        mailbox = domain / "inbox"
        mailbox.touch(mode=0o600)
        alias_mailbox = (Path("/var/mail") if system_spool else root / "mail") / "sfinktah"
        alias_mailbox.parent.mkdir(exist_ok=True)
        alias_mailbox.touch(mode=0o600)
        (root / "sfinktah").symlink_to(alias_mailbox)
        alias_domain = root / "spamtrak.org"
        alias_domain.mkdir()
        (alias_domain / "%").symlink_to(alias_mailbox)
        (alias_domain / "sfinktah").symlink_to("../sfinktah")
        if os.geteuid() == 0:
            root.chmod(0o711)
            os.chown(domain, 8, 8)
            os.chown(mailbox, 8, 8)
            os.chown(alias_mailbox, 8, 8)
            os.chown(alias_domain, 8, 8)

        host = "127.0.0.1"
        ipv4_port = unused_port(socket.AF_INET, host)
        ipv6_port = unused_port(socket.AF_INET6, "::1")
        config = root / "dummymail.conf"
        config.write_text(f"Listen {host}:{ipv4_port}\nListen [::1]:{ipv6_port}\n", encoding="ascii")
        daemon = Path(sys.argv[1]).resolve()
        with tempfile.TemporaryFile() as log:
            proc = subprocess.Popen(
                [str(daemon), "-c", str(config), "-s", str(root), "-a", "none"],
                stdout=log, stderr=subprocess.STDOUT,
            )
            try:
                wait_until_ready(proc, host, ipv4_port)
                if os.geteuid() == 0:
                    status = Path(f"/proc/{proc.pid}/status").read_text().splitlines()
                    for field in ("Uid:", "Gid:"):
                        ids = next(line.split()[1:] for line in status if line.startswith(field))
                        assert ids == ["8"] * 4, (field, ids)
                check_transactions(host, ipv4_port, ipv6_port, mailbox)
                check_aliases(host, ipv4_port, alias_mailbox, root)
                if not standard:
                    check_cleanup(proc, host, ipv4_port, ipv6_port, mailbox)
                    check_handlers(host, ipv4_port, domain)
            except BaseException:
                log.seek(0)
                sys.stderr.buffer.write(log.read())
                raise
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
            log.seek(0)
            assert b"delivery target is not a regular file or mailbox alias" in log.read()
    print("Loopback SMTP delivery passed" if standard else
          "Loopback SMTP delivery, deadlines and cleanup passed")


if __name__ == "__main__":
    main()
