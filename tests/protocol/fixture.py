#!/usr/bin/env python3
"""Synthetic loopback-only mailio protocol/TLS regression tests (no relay)."""
import base64
import email
import email.policy
import json
import os
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import struct
import zlib

PROBE = sys.argv[1]
MESSAGE = (b"From: =?UTF-8?B?5rWL6K+V?= <author@fixture.invalid>\r\n"
           b"To: to@fixture.invalid\r\nSubject: =?UTF-8?B?5Lit5paH5rWL6K+V?=\r\n"
           b"Message-ID: <synthetic@fixture.invalid>\r\n"
           b"Date: Tue, 20 Oct 2026 12:30:00 +0000\r\n"
           b"MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=fixture\r\n\r\n"
           b"--fixture\r\nContent-Type: text/html; charset=UTF-8\r\n"
           b"Content-Transfer-Encoding: base64\r\n\r\n" +
           base64.b64encode('<html><head><style>bad-style</style></head><body><table style="width:480px"><tr><td style="padding:24px">你好 HTML</td></tr></table><script>bad-script</script><img src="file:///fixture-must-not-read"><img src="https://fixture.invalid/pixel"></body></html>'.encode()) +
           b"\r\n--fixture\r\nContent-Type: application/octet-stream\r\n"
           b"Content-Disposition: attachment; filename=\"../../evil.txt\"\r\n"
           b"Content-Transfer-Encoding: base64\r\n\r\n" + base64.b64encode(b"fixture\x00attachment") +
           b"\r\n--fixture--\r\n")
HEADERS = MESSAGE.split(b"\r\n\r\n", 1)[0] + b"\r\n\r\n"
QUOTED_TO = 'Doe, Jane'
QUOTED_CC = 'Jane "JJ" Doe \\ Team'


def encoded_name(name):
    # Legal encoded-word display names also exercise quotation after decoding.
    return b'=?UTF-8?B?' + base64.b64encode(name.encode()) + b'?='


QUOTED_MESSAGE = MESSAGE.replace(
    b'To: to@fixture.invalid\r\n',
    b'To: "Doe, Jane" <to@fixture.invalid>\r\nCc: ' + encoded_name(QUOTED_CC) +
    b' <cc@fixture.invalid>\r\nReply-To: ' + encoded_name('Reply, "Desk" \\ Team') + b' <reply@fixture.invalid>\r\n')

def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)


CID_PNG = (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
           + png_chunk(b"IDAT", zlib.compress((b"\x00" + b"\x20\x80\xc0\xff" * 2) * 2)) + png_chunk(b"IEND", b""))


def cid_message(scenario):
    image = CID_PNG if scenario != "cid-corrupt" else b"not an image"
    if scenario == "cid-svg": image = b'<svg xmlns="http://www.w3.org/2000/svg"><script>bad()</script></svg>'
    if scenario == "cid-oversize": image = b'x' * (2 * 1024 * 1024 + 1)
    part = (b'--related\r\nContent-Type: image/png; name="logo.png"\r\n'
            b'Content-ID: <logo@fixture.invalid>\r\nContent-Disposition: inline; filename="logo.png"\r\n'
            b'Content-Transfer-Encoding: base64\r\n\r\n' + base64.b64encode(image) + b'\r\n')
    return (b'From: author@fixture.invalid\r\nTo: to@fixture.invalid\r\nSubject: CID fixture\r\n'
            b'MIME-Version: 1.0\r\nContent-Type: multipart/related; boundary=related\r\n\r\n'
            b'--related\r\nContent-Type: multipart/alternative; boundary=alternative\r\n\r\n'
            b'--alternative\r\nContent-Type: text/plain; charset=UTF-8\r\n\r\nSynthetic CID body\r\n'
            b'--alternative\r\nContent-Type: text/html; charset=UTF-8\r\n\r\n'
            b'<p>Synthetic CID body</p><img src="CID:logo%40fixture.invalid" width="24" alt="Logo fallback">'
            b'<img src="cid:missing@fixture.invalid" alt="Missing fallback"><img src="https://fixture.invalid/tracker">\r\n'
            b'--alternative--\r\n' + part + (part if scenario == "cid-duplicate" else b'') + b'--related--\r\n')


class Server:
    def __init__(self, protocol, context, starttls=False, scenario="normal"):
        self.protocol, self.context, self.starttls, self.scenario = protocol, context, starttls, scenario
        self.commands, self.envelope, self.data, self.errors = [], [], b"", []
        self.socket = socket.socket()
        self.socket.bind(("127.0.0.1", 0))
        self.socket.listen(1)
        self.socket.settimeout(25)
        self.port = self.socket.getsockname()[1]
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        try:
            attempts = 2 if self.scenario in ("pop-renumber", "reuse-reset", "reuse-account", "reuse-password", "reuse-trust", "reuse-drop", "reuse-drop-twice") else 1
            for connection_index in range(attempts):
                self.connection_index = connection_index
                conn, _ = self.socket.accept()
                conn.settimeout(20)
                if self.scenario == "stall":
                    time.sleep(17)
                    conn.close()
                    return
                with conn:
                    if not self.starttls:
                        conn = self.context.wrap_socket(conn, server_side=True)
                    self.conn = conn
                    if self.protocol == "imap": self.imap()
                    elif self.protocol == "pop": self.pop()
                    else: self.smtp()
        except (ssl.SSLError, ConnectionResetError, BrokenPipeError):
            pass  # Expected for TLS-negative tests and closed sessions.
        except Exception as exc:
            self.errors.append(repr(exc))
        finally:
            self.socket.close()

    def write(self, data): self.conn.sendall(data)
    def line(self):
        data = bytearray()
        while not data.endswith(b"\n"):
            value = self.conn.recv(1)
            if not value: return b""
            data.extend(value)
            if len(data) > 40 * 1024 * 1024: raise AssertionError("oversized fixture request")
        return bytes(data).rstrip(b"\r\n")

    def upgrade(self): self.conn = self.context.wrap_socket(self.conn, server_side=True)

    def pop(self):
        self.write(b"+OK POP fixture ready\r\n")
        secure = not self.starttls
        while line := self.line():
            self.commands.append(line.decode(errors="replace"))
            fields = line.split()
            command = fields[0].upper()
            if command == b"STLS":
                if self.scenario == "refuse-starttls": self.write(b"-ERR unavailable\r\n"); continue
                self.write(b"+OK upgrade\r\n"); self.upgrade(); secure = True
            elif command in (b"USER", b"PASS"):
                assert secure, "Credentials before TLS"
                self.write(b"+OK authenticated\r\n")
            elif command == b"UIDL":
                if self.scenario == "no-uidl": self.write(b"-ERR unavailable\r\n")
                elif self.scenario == "duplicate-uidl": self.write(b"+OK\r\n1 same\r\n2 same\r\n.\r\n")
                elif self.scenario == "invalid-uidl": self.write(b"+OK\r\n1 bad id\r\n.\r\n")
                elif self.scenario == "missing": self.write(b"+OK\r\n1 opaque-A\r\n.\r\n")
                elif self.scenario == "pop-renumber" and self.connection_index == 1:
                    self.write(b"+OK\r\n1 opaque-B\r\n.\r\n")
                else: self.write(b"+OK\r\n1 opaque-A\r\n2 opaque-B\r\n.\r\n")
            elif command in (b"TOP", b"RETR"):
                if command == b"TOP" and self.scenario == "no-top": self.write(b"-ERR unavailable\r\n"); continue
                if self.scenario == "pop-renumber" and self.connection_index == 1: assert fields[1] == b"1"
                if self.scenario == "gone": self.write(b"-ERR gone\r\n"); continue
                raw = HEADERS if command == b"TOP" else MESSAGE
                if self.scenario == "dots": raw = b"From: sender@fixture.invalid\r\nSubject: Dot fixture\r\n\r\n.one\r\n..two\r\n"
                if self.scenario == "pop-oversize": raw = (b"x" * 1024 + b"\r\n") * (26 * 1024)
                self.write(b"+OK message follows\r\n")
                self.write(b"\r\n".join(b"." + line if line.startswith(b".") else line for line in raw.split(b"\r\n")) + b".\r\n")
            elif command == b"QUIT": self.write(b"+OK bye\r\n"); break
            else: raise AssertionError("Unexpected POP command: " + repr(line))

    def imap(self):
        self.write(b"* OK fixture IMAP ready\r\n")
        identified = False
        while line := self.line():
            self.commands.append(line.decode(errors="replace"))
            tag, cmd = line.split(b" ", 1)
            upper = cmd.upper()
            if upper == b"STARTTLS":
                if self.scenario == "refuse-starttls": self.write(tag + b" NO unavailable\r\n"); continue
                self.write(tag + b" OK begin TLS\r\n"); self.upgrade(); continue
            if upper.startswith(b"LOGIN "):
                if self.scenario == "reject-login":
                    self.write(tag + b" NO fixture-secret Bearer fixture-token private@fixture.invalid Subject: confidential\r\n")
                    continue
                if self.scenario == "reuse-normal": time.sleep(0.15)
                self.write(tag + b" OK logged in\r\n")
            elif upper.startswith(b"AUTHENTICATE XOAUTH2"):
                parts = cmd.split(b" ", 2)
                if len(parts) == 3: response = parts[2]
                else:
                    self.write(b"+ continue\r\n"); response = self.line()
                assert base64.b64decode(response) == b"user=fixture-user\x01auth=Bearer fixture-access\x01\x01"
                if self.scenario == "oauth-error":
                    self.write(b"+ " + base64.b64encode(b'{"status":"401"}') + b"\r\n")
                    assert self.line() == b""
                    self.write(tag + b" NO authentication rejected\r\n")
                else: self.write(tag + b" OK authenticated\r\n")
            elif upper.startswith(b"ID "):
                assert cmd == b'ID ("name" "NkMail")', cmd
                identified = True
                self.write(b"* ID NIL\r\n" + tag + (b" BAD optional ID refused\r\n" if self.scenario == "reject-id" else b" OK identified\r\n"))
            elif upper == b"CAPABILITY":
                capabilities = b"IMAP4rev1" if self.scenario == "no-uidplus" else b"IMAP4rev1 UIDPLUS"
                if self.scenario in ("require-id", "reject-id"): capabilities += b" ID"
                if self.scenario.startswith("oauth") and self.scenario != "oauth-unsupported":
                    capabilities += b" AUTH=XOAUTH2"
                    if self.scenario != "oauth-continuation": capabilities += b" SASL-IR"
                self.write(b"* CAPABILITY " + capabilities + b"\r\n" + tag + b" OK capabilities\r\n")
            elif upper.startswith(b"SELECT "):
                self.write(b"* 2 EXISTS\r\n* 0 RECENT\r\n* OK [UIDVALIDITY 42] identity\r\n" + tag + b" OK [READ-WRITE] selected\r\n")
            elif upper.startswith(b"UID COPY "):
                self.write(tag + b" OK copied\r\n")
            elif upper.startswith(b"UID STORE "):
                self.write(tag + (b" NO synthetic failure\r\n" if self.scenario == "partial-move" else b" OK stored\r\n"))
            elif upper.startswith(b"UID EXPUNGE "):
                assert b"102" in upper
                self.write(b"* 2 EXPUNGE\r\n" + tag + b" OK expunged\r\n")
            elif upper.startswith(b"EXAMINE "):
                if self.scenario == "reuse-drop-twice" and self.connection_index == 1:
                    self.conn.shutdown(socket.SHUT_RDWR); self.conn.close(); return
                if self.scenario == "require-id": assert identified
                count = b"6" if self.scenario.startswith("page-batch") else b"2"
                next_uid = b"901" if self.scenario.startswith("page-batch") else b"103"
                validity = b"43" if self.scenario == "reuse-stale" and sum(" EXAMINE " in c for c in self.commands) > 1 else b"42"
                self.write(b"* " + count + b" EXISTS\r\n* 0 RECENT\r\n* OK [UIDVALIDITY " + validity + b"] identity\r\n* OK [UIDNEXT " + next_uid + b"] next\r\n" + tag + b" OK [READ-ONLY] examined\r\n")
            elif upper.startswith(b"UID SEARCH "):
                assert upper == (b"UID SEARCH 4:6" if self.scenario.startswith("page-batch") else b"UID SEARCH 2"), upper
                self.write((b"* SEARCH 109 205 900\r\n" if self.scenario.startswith("page-batch") else b"* SEARCH 102\r\n") + tag + b" OK search done\r\n")
            elif upper.startswith(b"UID FETCH "):
                if self.scenario == "reject-headers":
                    self.write(tag + b" NO private@fixture.invalid subject: confidential\r\n")
                    continue
                if self.scenario == "reuse-no" and sum("UID FETCH" in c for c in self.commands) > 1:
                    self.write(tag + b" NO unavailable\r\n"); continue
                assert b"BODY.PEEK[" in upper, upper
                header = b"BODY.PEEK[HEADER]" in upper
                source = cid_message(self.scenario) if self.scenario.startswith("cid-") else QUOTED_MESSAGE if self.scenario == "quoted-names" else MESSAGE
                body = source.split(b"\r\n\r\n", 1)[0] + b"\r\n\r\n" if header else source
                section = b"BODY[HEADER]" if header else b"BODY[]"
                if self.scenario.startswith("page-batch"):
                    requested = upper.split(b" ", 3)[2].split(b",")
                    assert header and set(requested) <= {b"109", b"205", b"900"}, upper
                    if self.scenario == "page-batch-unsolicited":
                        self.write(b"* OK keepalive\r\n* 6 EXISTS\r\n")
                    # Response order differs from the requested/newest-first order.
                    for seq, uid in ((5, 205), (6, 900), (4, 109)):
                        if str(uid).encode() not in requested: continue
                        if self.scenario == "page-batch-vanished" and uid == 205: continue
                        data, flags = body, b"(\\Flagged)"
                        if self.scenario == "page-batch-malformed" and uid == 205:
                            data = b"From: <>\r\nSubject: private message\r\n\r\n"
                            flags = b"(\\Seen \\Flagged)"
                        elif self.scenario == "page-batch-lf-eol" and uid == 205:
                            data = body.replace(b"\r\n", b"\n")
                        elif self.scenario == "page-batch-lf-eol" and uid == 900:
                            data = body.replace(b"\r\n", b"\r\r\n", 1)
                        if self.scenario == "page-batch-unsolicited" and uid == 900:
                            self.write(b"* 7 EXISTS\r\n")
                        self.write(b"* " + str(seq).encode() + b" FETCH (FLAGS " + flags + b" " + section + b" {" + str(len(data)).encode() + b"}\r\n" + data + b" UID " + str(uid).encode() + b")\r\n")
                    self.write(tag + b" OK fetched\r\n")
                elif self.scenario == "oversize":
                    self.write(b"* 2 FETCH (UID 102 " + section + b" {999999999}\r\n")
                else:
                    if self.scenario.startswith("reuse-"):
                        requested = upper.split()[2].split(b":")[0]
                        self.write(b"* 2 FETCH (FLAGS () " + section + b" {" + str(len(body)).encode() + b"}\r\n" + body + b" UID " + requested + b")\r\n" + tag + b" OK fetched\r\n")
                        if self.scenario in ("reuse-drop", "reuse-drop-twice") and self.connection_index == 0:
                            self.conn.shutdown(socket.SHUT_RDWR)
                            self.conn.close()
                            return
                        continue
                    # UID deliberately follows BODY/FLAGS: legal order exposed an upstream identity bug.
                    self.write(b"* 2 FETCH (FLAGS (\\Flagged) " + section + b" {" + str(len(body)).encode() + b"}\r\n" + body + b" UID 102)\r\n" + tag + b" OK fetched\r\n")
            elif upper == b'LIST "" ""':
                self.write(b'* LIST (\\Noselect) "/" ""\r\n' + tag + b" OK delimiter\r\n")
            elif upper.startswith(b"LIST "):
                if self.scenario == "special-all":
                    self.write(b'* LIST (\\All) "/" "AllMessages"\r\n' + tag + b" OK listed\r\n")
                    continue
                if self.scenario == "special-sent":
                    self.write(b'* LIST (\\Sent) "/" "CustomOutbox"\r\n' + tag + b" OK listed\r\n")
                    continue
                self.write(b'* LIST (\\HasNoChildren) "/" "INBOX"\r\n* LIST (\\Noselect) "/" "Archive"\r\n* LIST (\\Archive) "/" "Archive/&bUuL1Q-"\r\n' + tag + b" OK listed\r\n")
            elif upper.startswith(b"STATUS "):
                self.write(b'* STATUS "INBOX" (MESSAGES 2 RECENT 0)\r\n' + tag + b" OK status\r\n")
            elif upper == b"LOGOUT": self.write(b"* BYE goodbye\r\n" + tag + b" OK logout\r\n"); return
            else: raise AssertionError("unexpected IMAP command: " + repr(cmd))

    def smtp(self):
        self.write(b"220 fixture.invalid ready\r\n")
        auth_step = 0
        while line := self.line():
            self.commands.append(line.decode(errors="replace"))
            upper = line.upper()
            if auth_step == 1:
                assert base64.b64decode(line) == b"fixture-user"
                auth_step = 2; self.write(b"334 UGFzc3dvcmQ6\r\n"); continue
            if auth_step == 2:
                assert base64.b64decode(line) == b"fixture-secret"
                auth_step = 0; self.write(b"235 authenticated\r\n"); continue
            if upper.startswith(b"EHLO "): self.write(b"250-fixture.invalid\r\n250-STARTTLS\r\n250 AUTH LOGIN\r\n")
            elif upper == b"STARTTLS":
                if self.scenario == "refuse-starttls": self.write(b"454 unavailable\r\n"); continue
                self.write(b"220 begin TLS\r\n"); self.upgrade()
            elif upper.startswith(b"AUTH XOAUTH2 "):
                assert base64.b64decode(line.split(b" ", 2)[2]) == b"user=fixture-user\x01auth=Bearer fixture-access\x01\x01"
                if self.scenario == "oauth-error":
                    self.write(b"334 " + base64.b64encode(b'{"status":"401"}') + b"\r\n")
                    assert self.line() == b""
                    self.write(b"535 authentication rejected\r\n")
                else: self.write(b"235 authenticated\r\n")
            elif upper == b"AUTH LOGIN": auth_step = 1; self.write(b"334 VXNlcm5hbWU6\r\n")
            elif upper.startswith(b"MAIL FROM:"): self.write(b"250 sender ok\r\n")
            elif upper.startswith(b"RCPT TO:"):
                self.envelope.append(line)
                self.write(b"550 recipient rejected\r\n" if self.scenario == "reject" else b"250 recipient ok\r\n")
            elif upper == b"DATA":
                self.write(b"354 continue\r\n")
                chunks = []
                while True:
                    data = self.line()
                    if data == b".": break
                    chunks.append(data[1:] if data.startswith(b"..") else data)
                self.data = b"\r\n".join(chunks)
                if self.scenario == "disconnect": self.conn.close(); return
                if self.scenario == "data-reject": self.write(b"554 message rejected\r\n")
                elif self.scenario == "malformed": self.write(b"not an SMTP response\r\n")
                else: self.write(b"250 queued synthetic only\r\n")
            elif upper == b"QUIT": self.write(b"221 goodbye\r\n"); return
            else: raise AssertionError("unexpected SMTP command: " + repr(line))


def command(*args): subprocess.run(args, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def context(root, name, san, days="2"):
    key, cert, csr = [root / (name + extension) for extension in (".key", ".pem", ".csr")]
    ext = root / (name + ".ext")
    ext.write_text("subjectAltName=" + san + "\nextendedKeyUsage=serverAuth\n")
    command("openssl", "req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + name, "-keyout", str(key), "-out", str(csr))
    validity = ["-not_before", "20190101000000Z", "-not_after", "20200101000000Z"] if days == "-1" else ["-days", days]
    command("openssl", "x509", "-req", "-in", str(csr), "-CA", str(root / "ca.pem"), "-CAkey", str(root / "ca.key"), "-CAcreateserial", *validity, "-extfile", str(ext), "-out", str(cert))
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    return ctx


def invoke(protocol, ctx, ca, op, starttls=False, scenario="normal", host="localhost"):
    server = Server(protocol, ctx, starttls, scenario)
    env = os.environ | {"QT_QPA_PLATFORM": "offscreen"}
    run = subprocess.run([PROBE, op, host, str(server.port), "starttls" if starttls else "implicit", str(ca), scenario],
                         text=True, capture_output=True, timeout=23, env=env)
    assert run.returncode == 0, (run.returncode, run.stderr)
    result = json.loads(run.stdout)
    server.thread.join(3)
    assert not server.errors, server.errors
    assert "fixture-secret" not in run.stdout and "fixture-user" not in run.stdout, result
    return result, server


def main():
    passed = 0
    with tempfile.TemporaryDirectory(prefix="nkmail-loopback-") as tmp:
        root = Path(tmp)
        command("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=NkMail Synthetic CA", "-keyout", str(root / "ca.key"), "-out", str(root / "ca.pem"))
        good = context(root, "localhost", "DNS:localhost,IP:127.0.0.1")
        wrong = context(root, "wrong.invalid", "DNS:wrong.invalid")
        expired = context(root, "expired", "DNS:localhost,IP:127.0.0.1", "-1")
        seen_sni = []
        good.set_servername_callback(lambda sock, name, ctx: seen_sni.append(name))
        ca = root / "ca.pem"
        for starttls in (False, True):
            sent, _ = invoke("smtp", good, ca, "pop-send", starttls)
            assert sent["ok"] and sent["state"] == 0, sent
            folders, _ = invoke("pop", good, ca, "pop-folders", starttls)
            assert folders["ok"] and [f["id"] for f in folders["folders"]] == ["INBOX", "Sent"], folders
            passed += 2
            for scenario in ("normal", "no-top"):
                result, server = invoke("pop", good, ca, "pop-page-batch", starttls, scenario)
                assert result["ok"] and [m["uid"] for m in result["messages"]] == ["opaque-B", "opaque-A"], result
                assert not any(c.startswith("DELE") for c in server.commands)
                assert any(c.startswith("RETR") for c in server.commands) == (scenario == "no-top")
                passed += 1
            result, server = invoke("pop", good, ca, "pop-read-pop", starttls, "pop-renumber")
            assert result["ok"] and result["uid"] == "opaque-B" and "你好" in result["text"] and result["hasMore"], result
            assert "RETR 1" in server.commands and "RETR 2" not in server.commands
            passed += 1
            result, _ = invoke("pop", good, ca, "pop-content", starttls, "dots")
            assert result["ok"] and ".one" in result["text"] and "..two" in result["text"], result
            passed += 1
            for scenario in ("no-uidl", "duplicate-uidl", "invalid-uidl", "missing", "gone", "pop-oversize"):
                result, server = invoke("pop", good, ca, "pop-content", starttls, scenario)
                assert not result["ok"], (scenario, result)
                assert not any(c.startswith("DELE") for c in server.commands)
                passed += 1
            for ctx, anchor in ((wrong, ca), (good, ""), (expired, ca)):
                result, server = invoke("pop", ctx, anchor, "pop-page", starttls)
                assert f"POP3 localhost:{server.port}" in result["error"] and "Certificate verification failed" in result["error"], result
                assert not result["ok"] and not any(c.startswith(("USER", "PASS")) for c in server.commands), result
                passed += 1
        result, server = invoke("pop", good, ca, "pop-page", True, "refuse-starttls")
        assert not result["ok"] and not any(c.startswith(("USER", "PASS")) for c in server.commands), result
        passed += 1
        for operation in ("remove", "move"):
            for scenario in ("normal", "no-uidplus"):
                result, server = invoke("imap", good, ca, operation, scenario=scenario)
                assert result["ok"] == (scenario == "normal"), result
                assert not any(cmd.split(" ", 1)[1] == "EXPUNGE" for cmd in server.commands), server.commands
                if scenario == "no-uidplus":
                    assert not any("STORE" in cmd or "COPY" in cmd or "EXPUNGE" in cmd for cmd in server.commands), server.commands
                else:
                    assert any("UID EXPUNGE" in cmd for cmd in server.commands), server.commands
                passed += 1
        result, server = invoke("imap", good, ca, "move", scenario="partial-move")
        assert not result["ok"] and "partially" in result["error"], result
        assert sum("UID COPY" in cmd for cmd in server.commands) == 1
        assert not any("EXPUNGE" in cmd for cmd in server.commands)
        passed += 1
        for scenario in ("require-id", "reject-id", "normal"):
            result, server = invoke("imap", good, ca, "page", scenario=scenario)
            assert result["ok"], result
            assert any('ID ("name" "NkMail")' in cmd for cmd in server.commands) == (scenario != "normal")
            passed += 1
        result, server = invoke("imap", good, ca, "folders", scenario="special-all")
        assert result["ok"] and result["folders"][0]["role"] == "all", result
        passed += 1
        result, server = invoke("imap", good, ca, "sent-folder", scenario="special-sent")
        assert result["ok"] and result["folder"] == "CustomOutbox", result
        passed += 1
        for starttls in (False, True):
            for protocol in ("imap", "smtp"):
                for scenario in ("oauth", "oauth-error"):
                    result, server = invoke(protocol, good, ca, "oauth-" + protocol, starttls, scenario)
                    assert result["ok"] == (scenario == "oauth"), result
                    assert not any("LOGIN" in command or "MAIL FROM" in command or command == "DATA" for command in server.commands), server.commands
                    passed += 1
            for scenario in ("oauth-continuation", "oauth-unsupported"):
                result, server = invoke("imap", good, ca, "oauth-imap", starttls, scenario)
                assert result["ok"] == (scenario == "oauth-continuation"), result
                assert not any("LOGIN" in command for command in server.commands), server.commands
                if scenario == "oauth-unsupported": assert not any("AUTHENTICATE" in command for command in server.commands), server.commands
                passed += 1
            folders, server = invoke("imap", good, ca, "folders", starttls)
            assert folders["ok"] and len(folders["folders"]) == 2, folders
            assert folders["folders"][0]["title"] == "Archive/测试", folders
            assert folders["folders"][0]["role"] == "archive", folders
            passed += 1
            page, server = invoke("imap", good, ca, "page", starttls)
            assert page["ok"] and page["uidValidity"] == "42", page
            assert page["messages"] == [{"uid": "102", "subject": "中文测试", "unread": True, "flagged": True}], page
            assert page["hasMore"] and page["nextOffset"] == 1, page
            assert any("BODY.PEEK[HEADER]" in cmd for cmd in server.commands), server.commands
            assert not any("STORE" in cmd or "SELECT " in cmd or "DELETE" in cmd for cmd in server.commands)
            passed += 1
            for scenario in ("page-batch", "page-batch-vanished", "page-batch-lf-eol", "page-batch-unsolicited"):
                batch, server = invoke("imap", good, ca, "page-batch", starttls, scenario)
                assert batch["ok"], batch
                assert [item["uid"] for item in batch["messages"]] == (["900", "109"] if scenario.endswith("vanished") else ["900", "205", "109"]), batch
                assert all(item["subject"] == "中文测试" for item in batch["messages"]), batch
                assert batch["hasMore"] and batch["nextOffset"] == 3, batch
                fetches = [cmd for cmd in server.commands if "UID FETCH " in cmd]
                assert len(fetches) == 1 and "BODY.PEEK[HEADER]" in fetches[0], fetches
                assert not any("STORE" in cmd or "SELECT " in cmd for cmd in server.commands), server.commands
                passed += 1
            batch, server = invoke("imap", good, ca, "page-batch", starttls, "page-batch-malformed")
            assert batch["ok"] and batch["nextOffset"] == 3 and batch["hasMore"], batch
            newest, broken, oldest = batch["messages"]
            assert newest["uid"] == "900" and oldest["uid"] == "109", batch
            assert newest["subject"] == oldest["subject"] == "中文测试", batch
            assert broken == {"uid": "205", "subject": "Message headers could not be decoded",
                              "flagged": True, "unread": False}, batch
            fetches = [cmd for cmd in server.commands if "UID FETCH " in cmd]
            assert len(fetches) <= 5 and all("BODY.PEEK[HEADER]" in cmd for cmd in fetches), fetches
            assert not any("STORE" in cmd or "SELECT " in cmd for cmd in server.commands), server.commands
            passed += 1
            content, server = invoke("imap", good, ca, "content", starttls)
            assert content["ok"] and "你好 HTML" in content["text"], content
            assert "bad-script" not in content["text"] and "bad-style" not in content["text"], content
            assert content["bodyFormatVersion"] == 2 and "<table " in content["displayHtml"], content
            assert "padding:24px" in content["displayHtml"] and "bad-script" not in content["displayHtml"], content
            assert "file:///" not in content["displayHtml"] and "data-nkmail-src=" in content["displayHtml"], content
            assert content["attachments"] == [{"name": "evil.txt", "bytes": base64.b64encode(b"fixture\x00attachment").decode(), "path": ""}], content
            assert any("BODY.PEEK[]" in cmd for cmd in server.commands)
            passed += 1

            for cid_scenario in ("cid-normal", "cid-duplicate", "cid-corrupt", "cid-svg", "cid-oversize"):
                cid, cid_server = invoke("imap", good, ca, "content", starttls, cid_scenario)
                assert cid["ok"] and "Synthetic CID body" in cid["text"], cid
                body = cid["displayHtml"]
                assert ("data:image/png;base64," in body) == (cid_scenario == "cid-normal"), cid
                assert "Missing fallback" in body and body.count("data-nkmail-src=") == 1, cid
                assert "cid:" not in body.lower() and "data:image/svg" not in body, cid
                if cid_scenario == "cid-normal": assert cid["attachments"] == [], cid
                assert not any("STORE" in command or "SELECT " in command for command in cid_server.commands), cid_server.commands
                passed += 1
            for scenario in ("reuse-normal", "reuse-page", "reuse-reset", "reuse-account", "reuse-password", "reuse-trust", "reuse-drop", "reuse-drop-twice", "reuse-no", "reuse-stale"):
                reused, server = invoke("imap", good, ca, "content-reuse", starttls, scenario)
                assert reused["ok"] == (scenario not in ("reuse-stale", "reuse-drop-twice", "reuse-no", "reuse-trust")), reused
                if reused["ok"]:
                    assert (reused["first"], reused["second"], reused["folder"]) == ("102", "103", "Archive"), reused
                logins = [c for c in server.commands if " LOGIN " in c]
                assert len(logins) == (1 if scenario in ("reuse-normal", "reuse-page", "reuse-stale", "reuse-no", "reuse-trust") else 2), server.commands
                assert not any(" SELECT " in c or " STORE " in c or " EXPUNGE" in c for c in server.commands)
                fetches = [c for c in server.commands if "UID FETCH" in c]
                assert len(fetches) == (1 if scenario in ("reuse-stale", "reuse-drop-twice", "reuse-trust") else 2), server.commands
                assert all("BODY.PEEK[" in c for c in fetches), server.commands
                assert sum("BODY.PEEK[HEADER]" in c for c in fetches) == (1 if scenario == "reuse-page" else 0)
                if scenario == "reuse-normal":
                    print(f"Reuse timing (synthetic 150ms login delay, STARTTLS={starttls}): first={reused['firstMs']}ms second={reused['secondMs']}ms", flush=True)
                passed += 1
            quoted, server = invoke("imap", good, ca, "content", starttls, "quoted-names")
            assert quoted["ok"], quoted
            assert quoted["to"] == '"Doe, Jane" <to@fixture.invalid>', quoted
            assert quoted["cc"] == '"Jane \\"JJ\\" Doe \\\\ Team" <cc@fixture.invalid>', quoted
            assert quoted["replyTo"] == "reply@fixture.invalid", quoted
            reparsed = email.message_from_string(
                'To: ' + quoted["to"] + '\r\nCc: ' + quoted["cc"] + '\r\n', policy=email.policy.default)
            for field, name, address in (("To", QUOTED_TO, "to@fixture.invalid"), ("Cc", QUOTED_CC, "cc@fixture.invalid")):
                assert not reparsed[field].defects, reparsed[field].defects
                addresses = reparsed[field].addresses
                assert len(addresses) == 1 and addresses[0].display_name == name and addresses[0].addr_spec == address, addresses
            passed += 1
            verified, verification_server = invoke("smtp", good, ca, "verify-smtp", starttls)
            assert verified["ok"], verified
            assert not verification_server.envelope and not verification_server.data
            assert not any(cmd.startswith(("MAIL", "RCPT", "DATA")) for cmd in verification_server.commands)
            passed += 1
            sent, server = invoke("smtp", good, ca, "send", starttls)
            assert sent["ok"] and sent["state"] == 0, sent
            assert any(b"bcc@fixture.invalid" in rcpt for rcpt in server.envelope), server.envelope
            parsed = email.message_from_bytes(server.data, policy=email.policy.default)
            assert not parsed.get("Bcc") and b"bcc@fixture.invalid" not in server.data, server.data
            assert str(parsed["Subject"]) == "中文协议测试", parsed["Subject"]
            assert "你好，世界。" in parsed.get_body(preferencelist=("plain",)).get_content()
            attachment = list(parsed.iter_attachments())[0]
            assert attachment.get_filename() == "测试.txt", attachment.get_filename()
            assert attachment.get_payload(decode=True) == b"synthetic attachment\0bytes", repr(attachment.get_payload(decode=True))
            passed += 1
            result, server = invoke("imap", good, ca, "page", starttls, "reject-headers")
            assert not result["ok"] and "Reading message headers" in result["error"], result
            assert "rejected the header request" in result["error"] and "confidential" not in result["error"], result
            passed += 1
            for op in ("folders", "page"):
                result, server = invoke("imap", good, ca, op, starttls, "reject-login")
                assert not result["ok"] and "Sign-in was rejected" in result["error"], result
                assert not any(value in result["error"] for value in ("fixture-token", "@", "confidential", str(ca))), result
                passed += 1
            for ctx, anchor, reason in ((wrong, ca, "wrong-host"), (good, "", "untrusted"), (expired, ca, "expired")):
                for protocol, op in (("imap", "page"), ("smtp", "send")):
                    result, server = invoke(protocol, ctx, anchor, op, starttls)
                    assert (not result["ok"] if protocol == "imap" else result["state"] == 1), (reason, result)
                    if protocol == "imap":
                        error = result["error"]
                        assert "Reading message headers" in error and f"IMAP localhost:{server.port}" in error, result
                        assert ("STARTTLS" if starttls else "implicit TLS") in error, result
                        assert ("custom CA" if anchor else "system CA") in error and str(ca) not in error, result
                        assert "Certificate verification failed" in error, result
                    assert not any("LOGIN" in cmd for cmd in server.commands), server.commands
                    passed += 1
        for scenario, state in (("reject", 1), ("data-reject", 1), ("disconnect", 2), ("malformed", 2)):
            result, server = invoke("smtp", good, ca, "send", scenario=scenario)
            assert result["state"] == state, (scenario, result)
            passed += 1
        for scenario in ("stale", "oversize"):
            result, server = invoke("imap", good, ca, "content", scenario=scenario)
            assert not result["ok"], (scenario, result)
            if scenario == "stale": assert not any("FETCH" in cmd for cmd in server.commands)
            passed += 1
        for protocol, op in (("imap", "page"), ("smtp", "verify-smtp"), ("smtp", "send")):
            result, server = invoke(protocol, good, ca, op, True, "refuse-starttls")
            if op != "send":
                assert not result["ok"] and "refused STARTTLS" in result["error"], result
                assert f"{protocol.upper()} localhost:{server.port}" in result["error"], result
            else:
                assert result["state"] == 1, result
            assert not any("LOGIN" in cmd for cmd in server.commands), server.commands
            passed += 1
        result, _ = invoke("imap", good, ca, "page", host="127.0.0.1")
        assert result["ok"], result
        passed += 1
        assert "localhost" in seen_sni, seen_sni
        started = time.monotonic()
        result, _ = invoke("imap", good, ca, "page", scenario="stall")
        assert not result["ok"] and time.monotonic() - started < 21, result
        assert "timed out" in result["error"], result
        passed += 1
    print(f"PASS: {passed} synthetic loopback protocol/TLS scenarios")

if __name__ == "__main__": main()
