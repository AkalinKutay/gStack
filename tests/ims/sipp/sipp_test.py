#!/usr/bin/env python3
"""Runs the scenarios of this directory with SIPp on the loopback interface, without Kamailio.

The other side is a small SIP peer in this file. SIPp (Ubuntu: sip-tester) is the program in the
environment variable GSTACK_SIPP or else sipp in PATH; without either the exit status is 77, which
CTest shows as skipped.
"""

import hashlib
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from base64 import b64encode
from pathlib import Path

HERE = Path(__file__).resolve().parent
SIPP = os.environ.get("GSTACK_SIPP") or shutil.which("sipp")
ADDRESS = "127.0.0.1"
REALM = "ims.mnc001.mcc001.3gppnetwork.org"
IMPI = f"001010000000002@{REALM}"
CALLER = f"sip:+447700900124@{REALM}"
CALLEE = f"sip:+447700900199@{REALM}"

# Test set 3 of TS 35.208 V17.0.0, the keys of subscribers.csv: RAND and RES (f2).
RAND = bytes.fromhex("9f7c8d021accf4db213ccff0c7f71a6a")
RES = bytes.fromhex("8011c48c0c214ed2")
# SQN 000000000020 xor AK (f5, 33484dc2136b), AMF 0000, and MAC-A from a MILENAGE written with the
# Python package cryptography, whose f1 and f1* match the set.
AUTN = bytes.fromhex("33484dc2134b" "0000" "91ec125f4840ed64")
NONCE = b64encode(RAND + AUTN).decode()


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind((ADDRESS, 0))
        return probe.getsockname()[1]


class Message:
    def __init__(self, data):
        head, _, self.body = data.decode().partition("\r\n\r\n")
        self.start, *lines = head.split("\r\n")
        self.headers = [tuple(part.strip() for part in line.split(":", 1)) for line in lines]
        length = int(self["Content-Length"])
        if length != len(self.body):
            raise AssertionError(f"Content-Length {length}, body {len(self.body)}: {data!r}")

    def all(self, name):
        return [value for key, value in self.headers if key.lower() == name.lower()]

    def __getitem__(self, name):
        values = self.all(name)
        if len(values) != 1:
            raise AssertionError(f"{len(values)} {name} headers in {self.start}")
        return values[0]

    def values(self, name):
        """The values of a header, whether in several lines or in one (RFC 3261 7.3.1)."""
        parts = re.compile(r'(?:<[^>]*>|"[^"]*"|[^,<"])+')
        return [part.strip() for line in self.all(name) for part in parts.findall(line)]

    @property
    def method(self):
        return self.start.split(" ")[0]

    @property
    def status(self):
        return int(self.start.split(" ")[1])


class Peer:
    """A UDP socket that speaks SIP."""

    def __init__(self):
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.bind((ADDRESS, 0))
        self.port = self.socket.getsockname()[1]
        self.remote = None

    def close(self):
        self.socket.close()

    def receive(self, timeout=10):
        self.socket.settimeout(timeout)
        data, self.remote = self.socket.recvfrom(65535)
        return Message(data)

    def request(self, method, timeout=10):
        """The next request with this method; repeated earlier requests are skipped."""
        end = time.monotonic() + timeout
        while True:
            message = self.receive(max(0.01, end - time.monotonic()))
            if message.method == method:
                return message

    def response(self, status, cseq, timeout=10):
        end = time.monotonic() + timeout
        while True:
            message = self.receive(max(0.01, end - time.monotonic()))
            if message.start.startswith("SIP/2.0") and message["CSeq"] == cseq:
                if message.status == status:
                    return message

    def send(self, start, headers, body=""):
        lines = [start, *(f"{name}: {value}" for name, value in headers)]
        if body:
            lines.append("Content-Type: application/sdp")
        lines.append(f"Content-Length: {len(body)}")
        self.socket.sendto(("\r\n".join(lines) + "\r\n\r\n" + body).encode(), self.remote)

    def reply(self, request, status, headers=(), tag="p"):
        copied = [(n, v) for n, v in request.headers if n in ("Via", "Record-Route", "From")]
        to = request["To"] if ";tag=" in request["To"] else f"{request['To']};tag={tag}"
        copied += [("To", to), ("Call-ID", request["Call-ID"]), ("CSeq", request["CSeq"])]
        self.send(f"SIP/2.0 {status}", [*copied, *headers])


class SippTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.peer = Peer()
        self.addCleanup(self.peer.close)

    def start(self, scenario, *arguments):
        errors = Path(self.directory.name) / f"{scenario}.log"
        process = subprocess.Popen(
            [SIPP, "-sf", str(HERE / scenario), "-i", ADDRESS, "-mi", ADDRESS, "-m", "1",
             "-nostdin", "-timeout", "60", "-timeout_error",
             "-trace_err", "-error_file", str(errors), *map(str, arguments)],
            cwd=self.directory.name,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )  # fmt: skip

        def stop():
            process.kill()
            process.communicate()

        self.addCleanup(stop)
        process.errors = errors
        return process

    def assert_success(self, process):
        _, output = process.communicate(timeout=70)
        text = process.errors.read_text() if process.errors.exists() else ""
        self.assertEqual(process.returncode, 0, output.decode() + text)


class RegisterTest(SippTest):
    def start_register(self, expires=600000):
        return self.start(
            "register.xml", "-inf", HERE / "subscribers.csv", "-auth_uri", REALM,
            "-key", "expires", expires, "-p", free_port(), f"{ADDRESS}:{self.peer.port}",
        )  # fmt: skip

    def challenge(self):
        """Answers the first REGISTER with 401 and returns both REGISTERs."""
        first = self.peer.request("REGISTER")
        self.assertIn('nonce=""', first["Authorization"])
        header = f'Digest realm="{REALM}", nonce="{NONCE}", algorithm=AKAv1-MD5, qop="auth"'
        self.peer.reply(first, "401 Unauthorized", [("WWW-Authenticate", header)])
        while True:
            second = self.peer.request("REGISTER")
            if second["CSeq"] != first["CSeq"]:
                return first, second

    def check_digest(self, authorization):
        fields = dict(re.findall(r'(\w+)="?([^",]*)"?', authorization.removeprefix("Digest ")))
        self.assertEqual(fields["username"], IMPI)
        self.assertEqual(fields["realm"], REALM)
        self.assertEqual(fields["nonce"], NONCE)
        self.assertEqual(fields["algorithm"], "AKAv1-MD5")

        def md5(data):
            return hashlib.md5(data).hexdigest()

        # RFC 7616 3.4.1 with qop=auth; the password is the binary RES (RFC 3310 3.3).
        secret = md5(f"{IMPI}:{REALM}:".encode() + RES)
        request = md5(f"REGISTER:{fields['uri']}".encode())
        middle = ":".join(fields[name] for name in ("nonce", "nc", "cnonce", "qop"))
        self.assertEqual(fields["response"], md5(f"{secret}:{middle}:{request}".encode()))

    def test_registers(self):
        sipp = self.start_register()
        first, second = self.challenge()
        self.assertEqual(first.start, f"REGISTER sip:{REALM} SIP/2.0")
        self.assertEqual(first["To"], f"<sip:{IMPI}>")
        self.assertIn(f'username="{IMPI}"', first["Authorization"])
        self.assertIn(";expires=600000;", first["Contact"])
        self.assertEqual(second["Call-ID"], first["Call-ID"])
        self.assertNotEqual(second["Via"], first["Via"])
        self.check_digest(second["Authorization"])
        self.peer.reply(
            second,
            "200 OK",
            [
                ("Contact", second["Contact"]),
                ("P-Associated-URI", f"<{CALLER}>, <tel:+447700900124>"),
                ("Service-Route", f"<sip:orig@scscf.{REALM}:5062;lr>"),
            ],
        )
        self.assert_success(sipp)

    def test_deregisters(self):
        sipp = self.start_register(expires=0)
        first, second = self.challenge()
        self.assertEqual((first["Expires"], second["Expires"]), ("0", "0"))
        self.peer.reply(second, "200 OK")
        self.assert_success(sipp)

    def test_asks_for_another_challenge_after_403(self):
        sipp = self.start_register()
        first, second = self.challenge()
        self.peer.reply(second, "403 Authentication Failed")
        third, fourth = self.challenge()
        vias = {message["Via"] for message in (first, second, third, fourth)}
        self.assertEqual(len(vias), 4)
        self.peer.reply(fourth, "200 OK")
        self.assert_success(sipp)

    def test_gives_up_after_four_attempts(self):
        sipp = self.start_register()
        for _ in range(4):
            _, second = self.challenge()
            self.peer.reply(second, "403 Authentication Failed")
        sipp.communicate(timeout=30)
        self.assertEqual(sipp.returncode, 1)
        with self.assertRaises(socket.timeout):
            self.peer.request("REGISTER", timeout=1)


class Phone:
    """The dialog of a phone that calls the test number."""

    def __init__(self, peer, port):
        self.peer = peer
        self.peer.remote = (ADDRESS, port)
        self.to = f"<{CALLEE}>"
        self.call = f"call-{time.monotonic_ns()}"
        self.sequence = 0

    def vias(self, sequence, method):
        return [
            f"SIP/2.0/UDP {ADDRESS}:{self.peer.port};branch=z9hG4bK{sequence}{method}",
            f"SIP/2.0/UDP 10.46.0.10:5060;branch=z9hG4bKa{sequence}{method}",
        ]

    def routes(self):
        return [f"<sip:{ADDRESS}:{self.peer.port};lr>", "<sip:mo@10.46.0.1;lr>"]

    def request(self, method, headers=(), body="", sequence=None):
        if sequence is None:
            self.sequence += 1
            sequence = self.sequence
        self.peer.send(
            f"{method} {CALLEE} SIP/2.0",
            [
                # Proxies in between: SIPp has to return every Via and Record-Route in order.
                *(("Via", via) for via in self.vias(sequence, method)),
                *(("Record-Route", route) for route in self.routes()),
                ("Max-Forwards", "70"),
                ("From", f"<{CALLER}>;tag=phone"),
                ("To", self.to),
                ("Call-ID", self.call),
                ("CSeq", f"{sequence} {method}"),
                ("Contact", f"<sip:{ADDRESS}:{self.peer.port}>"),
                *headers,
            ],
            body,
        )
        return f"{sequence} {method}"

    def expect(self, status, cseq):
        response = self.peer.response(status, cseq)
        sequence, method = cseq.split(" ")
        if response.values("Via") != self.vias(sequence, method):
            raise AssertionError(f"Via of {response.start}: {response.all('Via')}")
        if ";tag=" in response["To"]:
            self.to = response["To"]
        return response


def offer(port, *attributes):
    lines = [
        "v=0",
        f"o=- 7 1 IN IP4 {ADDRESS}",
        "s=-",
        f"c=IN IP4 {ADDRESS}",
        "t=0 0",
        f"m=audio {port} RTP/AVP 104 101",
        "b=AS:42",
        "b=RS:600",
        "b=RR:2000",
        "a=rtpmap:104 EVS/16000/1",
        "a=fmtp:104 br=5.9-24.4;bw=nb-swb",
        "a=rtpmap:101 telephone-event/16000",
        *attributes,
    ]
    return "\r\n".join(lines) + "\r\n"


NOT_READY = ("a=curr:qos local none", "a=curr:qos remote none",
             "a=des:qos mandatory local sendrecv", "a=des:qos optional remote sendrecv")  # fmt: skip


class NumberTest(SippTest):
    def setUp(self):
        super().setUp()
        self.media_port = free_port()
        port = free_port()
        self.sipp = self.start(
            "test_number.xml", "-rtp_echo", "-mp", self.media_port, "-p", port, "-aa"
        )
        self.wait_for_port(port)
        self.phone = Phone(self.peer, port)

    def wait_for_port(self, port):
        """SIPp needs a moment to open its port; a request before that would be lost."""
        address = "0100007F:%04X" % port
        for _ in range(200):
            if address in Path("/proc/net/udp").read_text():
                return
            time.sleep(0.05)
        self.fail("SIPp does not open its port")

    def media_lines(self, response):
        lines = response.body.split("\r\n")
        self.assertEqual(lines.pop(), "")
        self.assertNotIn("", lines)
        return lines[lines.index(f"m=audio {self.media_port} RTP/AVP 104") :]

    MEDIA = ("b=AS:42", "b=RS:600", "b=RR:2000", "a=rtpmap:104 EVS/16000/1",
             "a=fmtp:104 br=5.9-24.4;bw=nb-swb", "a=ptime:20")  # fmt: skip

    def ready(self, remote):
        return ["a=curr:qos local sendrecv", f"a=curr:qos remote {remote}",
                "a=des:qos mandatory local sendrecv", "a=des:qos mandatory remote sendrecv"]  # fmt: skip

    def answer_call(self, invite):
        self.phone.expect(180, invite)
        final = self.phone.expect(200, invite)
        self.assertEqual(final.values("Record-Route"), self.phone.routes())
        self.phone.request("ACK", sequence=int(invite.split(" ")[0]))
        return final

    def end_call(self):
        self.phone.expect(200, self.phone.request("BYE"))
        self.assert_success(self.sipp)

    def test_preconditions(self):
        invite = self.phone.request(
            "INVITE", [("Supported", "100rel,precondition")], offer(5000, *NOT_READY)
        )
        progress = self.phone.expect(183, invite)
        self.assertEqual(progress["Require"], "100rel, precondition")
        self.assertEqual(
            self.media_lines(progress)[1:],
            [*self.MEDIA, "a=sendrecv", *self.ready("none"), "a=conf:qos remote sendrecv"],
        )
        rack = [("RAck", f"{progress['RSeq']} {invite}")]
        self.phone.expect(200, self.phone.request("PRACK", rack))
        ready = ("a=curr:qos local sendrecv", *NOT_READY[1:])
        update = self.phone.request("UPDATE", body=offer(5000, *ready))
        self.assertEqual(
            self.media_lines(self.phone.expect(200, update))[1:],
            [*self.MEDIA, "a=sendrecv", *self.ready("sendrecv")],
        )
        self.assertEqual(self.answer_call(invite).body, "")
        self.end_call()

    def test_reliable_without_preconditions(self):
        invite = self.phone.request("INVITE", [("Supported", "100rel")], offer(5000))
        progress = self.phone.expect(183, invite)
        self.assertEqual(progress["Require"], "100rel")
        self.assertEqual(self.media_lines(progress)[1:], [*self.MEDIA, "a=sendrecv"])
        rack = [("RAck", f"{progress['RSeq']} {invite}")]
        self.phone.expect(200, self.phone.request("PRACK", rack))
        self.assertEqual(self.answer_call(invite).body, "")
        self.end_call()

    def test_echo_refresh_and_hold(self):
        invite = self.phone.request("INVITE", body=offer(5000))
        final = self.answer_call(invite)
        self.assertEqual(self.media_lines(final)[1:], [*self.MEDIA, "a=sendrecv"])

        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as rtp:
            rtp.bind((ADDRESS, 0))
            rtp.settimeout(10)
            for sequence in range(50):
                packet = bytes([0x80, 104]) + sequence.to_bytes(2, "big") + bytes(8 + 61)
                rtp.sendto(packet, (ADDRESS, self.media_port))
                self.assertEqual(rtp.recv(2000), packet)

        refresh = self.phone.expect(200, self.phone.request("UPDATE"))
        self.assertEqual(refresh.body, "")
        for offered, answered in (
            ("sendonly", "recvonly"), ("sendrecv", "sendrecv"), ("inactive", "inactive"),
        ):  # fmt: skip
            again = self.phone.request("INVITE", body=offer(5000, f"a={offered}"))
            response = self.phone.expect(200, again)
            self.assertEqual(self.media_lines(response)[-1], f"a={answered}")
            self.phone.request("ACK", sequence=self.phone.sequence)
        update = self.phone.request("UPDATE", body=offer(5000, "a=sendrecv"))
        self.assertEqual(self.media_lines(self.phone.expect(200, update))[-1], "a=sendrecv")
        self.end_call()

    def test_cancel(self):
        invite = self.phone.request("INVITE", body=offer(5000))
        self.phone.expect(180, invite)
        self.phone.to = f"<{CALLEE}>"
        sequence = int(invite.split(" ")[0])
        self.phone.expect(200, self.phone.request("CANCEL", sequence=sequence))
        self.phone.expect(487, invite)
        self.phone.request("ACK", sequence=sequence)
        self.assert_success(self.sipp)

    def test_caller_scenario(self):
        caller = self.start(
            "caller.xml", "-key", "caller", CALLER, "-key", "callee", CALLEE,
            "-key", "service_route", f"sip:orig@scscf.{REALM}:5062;lr",
            "-mp", free_port(), "-d", 200, "-p", free_port(),
            f"{ADDRESS}:{self.peer.remote[1]}",
        )  # fmt: skip
        self.assert_success(caller)
        self.assert_success(self.sipp)


if __name__ == "__main__":
    if SIPP is None:
        print("skipped: SIPp is neither in GSTACK_SIPP nor in PATH")
        sys.exit(77)
    unittest.main()
