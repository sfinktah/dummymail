"""End-to-end auth tests. Only loopback sockets and ephemeral keys are used."""
import base64
from email import policy
from email.parser import BytesHeaderParser
import hashlib
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ed25519, padding, rsa

from smtp_loopback import command, receive, session, unused_port, wait_until_ready

HOST = "127.0.0.1"
A, CNAME, PTR, MX, TXT, AAAA = 1, 5, 12, 15, 16, 28


def name(value):
    return b"".join(bytes([len(part)]) + part.encode() for part in value.split(".")) + b"\0"


def record(value, kind=TXT, owner=b"\xc0\x0c"):
    if kind == TXT:
        data = value.encode()
        # Non-aligned split points exercise TXT chunk concatenation.
        parts = [data[i:i+97] for i in range(0, len(data), 97)]
        data = b"".join(bytes([len(part)]) + part for part in parts)
    elif kind in (A, AAAA):
        data = socket.inet_pton(socket.AF_INET if kind == A else socket.AF_INET6, value)
    else:
        data = (b"\0\x0a" if kind == MX else b"") + name(value)
    return owner + struct.pack("!HHIH", kind, 1, 30, len(data)) + data


class Resolver(threading.Thread):
    def __init__(self):
        super().__init__(daemon=True)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind((HOST, 0))
        self.port = self.udp.getsockname()[1]
        self.tcp = socket.socket()
        self.tcp.bind((HOST, self.port))
        self.tcp.listen()
        self.queries = []
        self.pending = threading.Event()
        self.stopped = threading.Event()
        self.records = {
            ("1.0.0.127.b.barracudacentral.org", A): [record("127.0.0.2", A)],
            ("example.test", TXT): [record("ignored"), record("v=spf1 include:nested.test -all")],
            ("nested.test", TXT): [record("v=spf1 a:hosts.test/24//64 -all")],
            ("hosts.test", A): [record("127.0.0.2", A)],
            ("hosts.test", AAAA): [record("::2", AAAA)],
            ("helo.test", TXT): [record("v=spf1 redirect=mx.test")],
            ("mx.test", TXT): [record("v=spf1 mx -all")],
            ("mx.test", MX): [record("mx1.test", MX)],
            ("mx1.test", A): [record(HOST, A)],
            ("macro.test", TXT): [record("v=spf1 exists:%{ir}.%{d2} -all")],
            ("1.0.0.127.macro.test", A): [record("192.0.2.1", A)],
            ("ptr.test", TXT): [record("v=spf1 ptr -all")],
            ("1.0.0.127.in-addr.arpa", PTR): [record("mail.ptr.test", PTR)],
            ("mail.ptr.test", A): [record(HOST, A)],
            ("fail.test", TXT): [record("v=spf1 ip4:192.0.2.0/24 -all")],
            ("soft.test", TXT): [record("v=spf1 ~all")],
            ("neutral.test", TXT): [record("v=spf1 ?all")],
            ("duplicate.test", TXT): [record("v=spf1 +all"), record("v=spf1 -all")],
            ("bad.test", TXT): [record("v=spf1 +all ip4:1.2.3.4/33")],
            ("loop.test", TXT): [record("v=spf1 include:loop.test -all")],
            ("void.test", TXT): [record("v=spf1 a:a.test a:b.test a:c.test +all")],
            ("alias.test", TXT): [record("hosts-alias.test", CNAME)],
            ("hosts-alias.test", TXT): [record("v=spf1 ip4:127.0.0.1 -all")],
            ("unrelated.test", TXT): [record("v=spf1 +all", owner=name("elsewhere.test"))],
            ("v6.test", TXT): [record("v=spf1 ip6:::1/128 -all")],
            ("slow.test", TXT): [record("v=spf1 +all")],
            ("timeout.test", TXT): [record("v=spf1 +all")],
            ("cycle.test", TXT): [record("cycle.test", CNAME)],
            ("missing.test", TXT): [record("v=spf1 include:absent.test +all")],
        }

    def reply(self, query, tcp=False):
        pos, labels = 12, []
        while query[pos]:
            n = query[pos]
            labels.append(query[pos+1:pos+1+n].decode())
            pos += n + 1
        host = ".".join(labels).lower()
        kind, cls = struct.unpack("!HH", query[pos+1:])
        assert cls == 1
        self.queries.append((host, kind, tcp))
        answers = self.records.get((host, kind), [])
        flags = 0x8180
        if host == "error.test":
            flags = 0x8182
        elif host.startswith("rsa._domainkey.") and not tcp:
            flags, answers = 0x8380, []
        return query[:2] + struct.pack("!HHHHH", flags, 1, len(answers), 0, 0) + query[12:] + b"".join(answers)

    def run(self):
        held = None
        while not self.stopped.is_set():
            for sock in select.select([self.udp, self.tcp], [], [], 0.1)[0]:
                if sock == self.udp:
                    data, addr = sock.recvfrom(512)
                    response = self.reply(data)
                    if self.queries[-1][0] == "timeout.test":
                        continue
                    if self.queries[-1][0] == "slow.test":
                        held = (response, addr)
                        self.pending.set()
                    else:
                        sock.sendto(response, addr)
                        if held:
                            sock.sendto(*held)
                            held = None
                else:
                    with sock.accept()[0] as conn:
                        conn.settimeout(2)
                        size, = struct.unpack("!H", conn.recv(2, socket.MSG_WAITALL))
                        response = self.reply(conn.recv(size, socket.MSG_WAITALL), True)
                        conn.sendall(struct.pack("!H", len(response)) + response[:5])
                        time.sleep(.01)
                        conn.sendall(response[5:])

    def close(self):
        self.stopped.set()
        self.join(3)
        self.udp.close()
        self.tcp.close()


def b64(data):
    return base64.b64encode(data).decode()


def signed(kind, relaxed, bits=2048):
    if kind == "rsa":
        key = rsa.generate_private_key(65537, bits)
        pub = key.public_key().public_bytes(serialization.Encoding.DER,
                                            serialization.PublicFormat.SubjectPublicKeyInfo)
    else:
        key = ed25519.Ed25519PrivateKey.generate()
        pub = key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    selector = kind + "._domainkey.example.test"
    keydata = record(f"v=DKIM1; k={kind}; h=sha256; p={b64(pub)}", owner=name("keys.test"))

    mode = "relaxed" if relaxed else "simple"
    body = b".first  line\t \r\nsecond\r\n\r\n"
    canonical = b".first line\r\nsecond\r\n" if relaxed else body[:-2]
    bh = b64(hashlib.sha256(canonical).digest())
    fields = [b"From: Sender <user@example.test>", b"Subject:  Long\r\n\t title ",
              b"X-Order: first", b"X-Order: last", b"Reply-to: Support\r\n\t<help@example.test>"]
    sig = (f"DKIM-Signature: v=1; a={kind}-sha256; c={mode}/{mode};\r\n"
           f" d=example.test; s={kind}; h=From:Subject:X-Order:X-Order:Reply-To:Absent;\r\n"
           f" bh={bh}; b=").encode()

    def canon(field):
        if not relaxed:
            return field
        k, v = field.split(b":", 1)
        return k.lower() + b":" + re.sub(rb"\s+", b" ", v.strip())

    data = b"\r\n".join(canon(f) for f in [fields[0], fields[1], fields[3], fields[2], fields[4], sig])
    if kind == "rsa":
        value = key.sign(data, padding.PKCS1v15(), hashes.SHA256())
    else:
        value = key.sign(hashlib.sha256(data).digest())
    encoded = base64.b64encode(value)
    sig += encoded[:31] + b"\r\n " + encoded[31:]
    return selector, [record("keys.test", CNAME), keydata], b"\r\n".join([sig, *fields, b"", body])


def submit(connection, sender, data):
    sock, file = connection
    command(sock, file, b"MAIL FROM:<" + sender.encode() + b">", b"250")
    command(sock, file, b"RCPT TO:<inbox@example.test>", b"250")
    command(sock, file, b"DATA", b"354")
    sock.sendall(re.sub(rb"(?m)^\.", b"..", data) + b".\r\n")


def check(dns, port, port6, mailbox):
    # RSA-4096 key generation can exceed the smoke daemon's two-second idle limit.
    messages = [signed("rsa", True), signed("rsa", False, 1024),
                signed("rsa", True, 4096), signed("ed25519", False)]
    plain = b"From: example@example.test\r\n\r\nhi\r\n"
    with session(HOST, port) as connection:
        command(*connection, b"EHLO helo.test", b"250")

        def deliver(sender, spf, message=plain, dkim="none"):
            previous = mailbox.stat().st_size
            submit(connection, sender, message)
            receive(connection[1], b"250")
            data = mailbox.read_bytes()[previous:]
            headers = BytesHeaderParser(policy=policy.default).parsebytes(data)
            assert headers.get_all("X-SpamTrak-RBL-Result") == ["0"]
            assert not headers["X-SpamTrak-SPF-Result"] and not headers["X-SpamTrak-DKIM-Result"]
            assert len(headers.get_all("Authentication-Results")) == 1
            auth = str(headers["Authentication-Results"])
            received = str(headers["Received-SPF"])
            assert auth.startswith("localhost;") and f"spf={spf} " in auth, auth
            assert re.findall(r"\bdkim=(\w+)", auth) == dkim.split(), auth
            assert received.startswith(spf + " ") and "client-ip=127.0.0.1;" in received, received
            if sender:
                assert f"smtp.mailfrom={sender}" in auth and f'envelope-from="{sender}"' in received
            else:
                assert "smtp.helo=" in auth and "identity=helo;" in received
            assert "dmarc=" not in auth and "spoof" not in auth
            return headers

        for domain, result in [
            ("example", "pass"), ("fail", "fail"), ("soft", "softfail"), ("neutral", "neutral"),
            ("empty", "none"), ("error", "temperror"), ("macro", "pass"), ("ptr", "pass"),
            ("duplicate", "permerror"), ("bad", "permerror"), ("loop", "permerror"),
            ("void", "permerror"), ("alias", "pass"), ("unrelated", "temperror"),
            ("missing", "permerror"), ("cycle", "temperror")
        ]:
            deliver("test@" + domain + ".test", result)
        deliver("", "pass")
        command(*connection, b"RSET", b"250")
        prior = deliver("", "pass", b"X-SpamTrak-SPF-Result: fail\r\n folded\r\n"
                b"X-SpamTrak-RBL-Result: 6\r\nX-SpamTrak-DKIM-Result: pass\r\n"
                b"Authentication-Results: localhost;\r\n dkim=pass header.d=spoof.test\r\n"
                b"ARC-Authentication-Results: i=1; other.test; spf=fail\r\n"
                b"Received-SPF: fail (previous hop)\r\n" + plain)
        assert len(prior.get_all("Received-SPF")) == 2 and prior["ARC-Authentication-Results"]
        command(*connection, b"EHLO fail.test", b"250")
        deliver("", "fail")
        for selector, records, message in messages:
            dns.records[selector, TXT] = records
            headers = deliver("user@example.test", "pass", message, "pass")
            auth = headers["Authentication-Results"]
            assert "header.d=example.test" in auth and "header.i=@example.test" in auth
            assert "header.s=" + selector.split(".")[0] in auth
            prefix = message.split(b"; b=")[1][:8].decode()
            assert 'header.b=' + prefix in auth.replace('"', "")
            # This signature covers the original From. Its verification must
            # precede both the mailbox identity rewrite and mbox formatting.
            assert "inbox@example.test" in headers["From"]
            assert "user@example.test" in headers["X-Originally-From"]
            replies = [(k, v) for k, v in headers.raw_items() if k.lower() == "reply-to"]
            assert replies == [("Reply-to", "Support\n\t<help@example.test>")], replies
            assert headers["DKIM-Signature"]
            bad = deliver("user@example.test", "pass", message.replace(b"Long", b"Wrong"), "fail")
            assert "signature did not verify" in bad["Authentication-Results"]
            bad = deliver("user@example.test", "pass", message.replace(b"second", b"third"), "fail")
            assert "body hash did not verify" in bad["Authentication-Results"]
        deliver("user@fail.test", "fail", b"DKIM-Signature: bad\r\n" + message, "permerror pass")
        rsa_header = messages[-2][2].split(b"From: Sender")[0]
        both = deliver("user@example.test", "pass", rsa_header + message, "pass pass")
        assert both["Authentication-Results"].count("header.b=") == 2
        deliver("", "fail", message.replace(b"v=1;", b"v=1; v=1;"), "permerror")
        deliver("", "fail", message.replace(b"v=1;", b"v=1; l=1;"), "permerror")
        deliver("", "fail", message.replace(b"v=1;", b"v=1; x=1;"), "permerror")
        deliver("", "fail", message.replace(b"h=From:", b"h=Other:"), "permerror")
        dns.records[selector, TXT] = [record("v=DKIM1; k=ed25519; p=")]
        deliver("", "fail", message, "permerror")
        dns.records[selector, TXT] = [record("v=DKIM1; p=AA==")] * 2
        deliver("", "fail", message, "permerror")
        del dns.records[selector, TXT]
        deliver("", "fail", message, "permerror")
        deliver("", "fail", plain)
        command(*connection, b"QUIT", b"221")

    assert ("rsa._domainkey.example.test", TXT, True) in dns.queries
    assert dns.queries.count(("loop.test", TXT, False)) == 11
    assert dns.queries.count(("1.0.0.127.b.barracudacentral.org", A, False)) == 2
    with session("::1", port6) as v6:
        command(*v6, b"EHLO helo.test", b"250")
        for sender in ("user@example.test", "user@v6.test"):
            submit(v6, sender, plain)
            receive(v6[1], b"250")
            last = mailbox.read_bytes().rsplit(b"\nFrom ", 1)[-1]
            assert b"X-SpamTrak-RBL-Result: -1\n" in last and b"Received-SPF: pass " in last
            assert b'client-ip="::1";' in last and b"spf=pass (sender IP is ::1)" in last
        command(*v6, b"QUIT", b"221")

    # This DNS answer is released only when a second fiber sends its RBL query.
    with session(HOST, port) as slow:
        command(*slow, b"EHLO helo.test", b"250")
        submit(slow, "user@slow.test", plain)
        assert dns.pending.wait(2)
        with session(HOST, port) as other:
            command(*other, b"QUIT", b"221")
        receive(slow[1], b"250")
        command(*slow, b"QUIT", b"221")

    # Waiting for DNS cannot extend the smoke daemon's SMTP transaction.
    previous = mailbox.stat().st_size
    with session(HOST, port) as pending:
        command(*pending, b"EHLO helo.test", b"250")
        submit(pending, "user@timeout.test", plain)
        assert pending[1].readline() == b""
    assert mailbox.stat().st_size == previous


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        port, port6 = unused_port(socket.AF_INET, HOST), unused_port(socket.AF_INET6, "::1")
        (root / "example.test").mkdir()
        mailbox = root / "example.test" / "inbox"
        mailbox.touch(mode=0o600)
        config = root / "listeners"
        config.write_text(f"Listen {HOST}:{port}\nListen [::1]:{port6}\n")
        dns = Resolver()
        dns.start()
        try:
            args = [sys.argv[1], "-s", tmp, "-c", str(config), "-n", HOST, "-p", str(dns.port)]
            with subprocess.Popen(args + ["-a", "all"]) as proc:
                try:
                    wait_until_ready(proc, HOST, port)
                    check(dns, port, port6, mailbox)
                    assert proc.poll() is None
                finally:
                    proc.terminate()
            config.write_text(f"Listen {HOST}:{unused_port(socket.AF_INET, HOST)}\n")
            port = int(config.read_text().split(":")[-1])
            with subprocess.Popen(args) as proc:
                try:
                    wait_until_ready(proc, HOST, port)
                    with session(HOST, port) as connection:
                        command(*connection, b"EHLO helo.test", b"250")
                        submit(connection, "user@example.test", b"From: user@example.test\r\n\r\nhi\r\n")
                        receive(connection[1], b"250")
                        last = mailbox.read_bytes().rsplit(b"\nFrom ", 1)[-1]
                        assert b"Received-SPF: pass " in last
                        assert b"Authentication-Results: localhost;\n\tdkim=none;\n\tspf=pass " in last
                finally:
                    proc.terminate()
        finally:
            dns.close()
    print("Loopback DNS, RBL, SPF, RSA and Ed25519 DKIM passed")


if __name__ == "__main__":
    main()
