#!/usr/bin/env python3
"""Checks the SIPp scenarios of this directory without SIPp.

The rules are those of SIPp 3.6.1, the version of Ubuntu 22.04 (docs/scenarios/*.rst, sipp.dtd,
src/scenario.cpp, src/message.cpp and src/variables.cpp of the tag v3.6.1): SIPp refuses a scenario
that breaks one of them. The regular expressions run in the regcomp() of the C library, as in SIPp.
"""

import collections
import ctypes
import re
import unittest
import xml.etree.ElementTree as ElementTree
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCENARIOS = sorted(HERE.glob("*.xml"))

COMMON = {"next", "test", "condexec", "condexec_inverse", "hide"}
COMMANDS = {
    "send": COMMON | {"retrans", "start_txn", "ack_txn"},
    "recv": COMMON
    | {"request", "response", "response_txn", "optional", "timeout", "ontimeout", "auth", "rrs"},
    "nop": COMMON,
    "pause": COMMON | {"milliseconds"},
    "label": {"id"},
    "timewait": {"milliseconds"},
}
ACTIONS = {
    "ereg": {"regexp", "search_in", "header", "variable", "check_it", "assign_to"},
    "assign": {"assign_to", "value"},
    "assignstr": {"assign_to", "value"},
    "add": {"assign_to", "value"},
    "strcmp": {"assign_to", "variable", "value"},
    "test": {"assign_to", "variable", "compare", "value"},
    "log": {"message"},
    "exec": {"int_cmd"},
}
KEYWORDS = {
    "remote_ip", "remote_port", "transport", "local_ip", "local_ip_type", "local_port",
    "media_ip", "media_ip_type", "media_port", "call_number", "call_id", "cseq", "pid", "branch",
    "next_url", "len", "peer_tag_param", "routes", "last_cseq_number",
}  # fmt: skip
KEYWORD = re.compile(r"\[([^\]]+)\]")


def variables_of(element):
    names = []
    for attribute in ("assign_to", "variable", "test", "condexec"):
        names += [name for name in element.get(attribute, "").split(",") if name]
    texts = [element.text or ""] if element.tag == "send" else []
    if element.tag in ("assignstr", "log"):
        texts += [element.get("value", ""), element.get("message", "")]
    for text in texts:
        names += [word[1:] for word in KEYWORD.findall(text) if word.startswith("$")]
    return names


def message_lines(send):
    lines = [line.strip() for line in send.text.strip("\n").split("\n")]
    while not lines[0]:
        lines.pop(0)
    while not lines[-1]:
        lines.pop()
    return lines


class Rules(unittest.TestCase):
    def each_scenario(self):
        self.assertEqual(
            [path.name for path in SCENARIOS], ["caller.xml", "register.xml", "test_number.xml"]
        )
        for path in SCENARIOS:
            with self.subTest(scenario=path.name):
                yield path, ElementTree.parse(path).getroot()

    def test_elements_and_attributes(self):
        for _, root in self.each_scenario():
            self.assertEqual(root.tag, "scenario")
            for command in root:
                self.assertIn(command.tag, COMMANDS)
                self.assertLessEqual(set(command.attrib), COMMANDS[command.tag])
                for action in command.findall("action/*"):
                    self.assertIn(action.tag, ACTIONS)
                    self.assertLessEqual(set(action.attrib), ACTIONS[action.tag])

    def test_labels(self):
        for _, root in self.each_scenario():
            labels = [label.get("id") for label in root.iter("label")]
            self.assertEqual(len(labels), len(set(labels)))
            self.assertTrue(all(0 < int(label) < 20 for label in labels))
            used = {c.get(name) for c in root for name in ("next", "ontimeout") if c.get(name)}
            self.assertEqual(used, set(labels))

    def test_every_variable_is_used_twice(self):
        for _, root in self.each_scenario():
            count = collections.Counter(
                name for element in root.iter() for name in variables_of(element)
            )
            del count["_"]
            self.assertEqual({name: n for name, n in count.items() if n < 2}, {})

    def test_an_optional_message_needs_a_mandatory_one(self):
        for _, root in self.each_scenario():
            commands = [command for command in root if command.tag != "label"]
            for command, following in zip(commands, commands[1:]):
                if command.get("optional") == "true":
                    self.assertEqual(following.tag, "recv", command.attrib)
            self.assertNotEqual(commands[-1].get("optional"), "true")
            for command in commands[:-1]:
                self.assertNotEqual(command.tag, "timewait")

    def test_what_follows_a_send(self):
        """SIPp takes only one step between two incoming messages, and none towards another send
        while a request is repeated. A <nop> behind a <send> would meet the next message."""
        for _, root in self.each_scenario():
            elements = list(root)
            for index, send in enumerate(elements):
                if send.tag != "send":
                    continue
                targets = []
                if send.get("next"):
                    targets.append(self.element_at_label(elements, send.get("next")))
                # With the same variable in condexec and test the jump is certain once it is sent.
                jumps = send.get("next") and send.get("test") in (None, send.get("condexec"))
                if not jumps:
                    targets.append(next(e for e in elements[index + 1 :] if e.tag != "label"))
                expected = {"recv"} if send.get("retrans") else {"recv", "send", "pause", "timewait"}
                self.assertLessEqual({target.tag for target in targets}, expected, send.text)

    @staticmethod
    def element_at_label(elements, label):
        index = next(i for i, e in enumerate(elements) if e.tag == "label" and e.get("id") == label)
        return next(e for e in elements[index:] if e.tag != "label")

    def test_stop_call_only_works_in_a_recv(self):
        for _, root in self.each_scenario():
            for command in root:
                if command.find("action/exec") is not None:
                    self.assertEqual(command.tag, "recv")

    def test_transactions(self):
        for _, root in self.each_scenario():
            started = {c.get("start_txn") for c in root if c.get("start_txn")}
            for name in ("ack_txn", "response_txn"):
                self.assertEqual({c.get(name) for c in root if c.get(name)}, started)

    def test_keywords(self):
        for path, root in self.each_scenario():
            keys = set(re.findall(r"-key (\w+)", path.read_text(encoding="utf-8")))
            texts = [send.text for send in root.iter("send")]
            texts += [a.get("value", a.get("message", "")) for a in root.iter()]
            for word in {word for text in texts for word in KEYWORD.findall(text)}:
                known = word in KEYWORDS | keys or re.fullmatch(
                    r"\$\w+|field[0-2]|last_[A-Z][A-Za-z-]+:", word
                )
                self.assertTrue(known, word)

    def test_messages(self):
        for _, root in self.each_scenario():
            for send in root.iter("send"):
                lines = message_lines(send)
                end = lines.index("") if "" in lines else len(lines)
                headers, body = lines[1:end], lines[end + 1 :]
                self.assertRegex(lines[0], r"^(SIP/2\.0 \d{3} \w|[A-Z]+ \S+ SIP/2\.0$)")
                self.assertEqual(headers[-1], "Content-Length: [len]" if body else "Content-Length: 0")
                self.assertEqual("Content-Type: application/sdp" in headers, bool(body))
                if "[$invite]" not in headers:
                    for name in ("Via", "From", "To", "Call-ID", "CSeq"):
                        found = [h for h in headers if h.startswith((name + ":", f"[last_{name}:"))]
                        self.assertEqual(len(found), 1, (lines[0], name))
                if body:
                    self.assertNotIn("", body)
                    self.assertEqual([line[:2] for line in body[:6]], "v= o= s= c= t= m=".split())


class Subscribers(unittest.TestCase):
    """subscribers.csv"""

    def setUp(self):
        lines = (HERE / "subscribers.csv").read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "SEQUENTIAL")
        self.assertNotIn("", lines)  # SIPp stops reading at an empty line
        rows = [line.split(";") for line in lines[1:] if not line.startswith("#")]
        self.assertEqual([len(row) for row in rows], [3])
        self.identity, self.realm, authentication = rows[0]
        self.keys = dict(re.findall(r"(\w+)=(\S+?)(?=[\s\]])", authentication))

    def test_keys_survive_the_parser_of_sipp(self):
        """SIPp turns the hex digits into text and reads that as a part of a scenario."""
        for name in ("aka_K", "aka_OP"):
            octets = bytes.fromhex(self.keys[name].removeprefix("0x"))
            self.assertEqual(len(octets), 16)
            for harmful in (b"\0", b"\n", b"[", b"\\x"):
                self.assertNotIn(harmful, octets, name)

    def test_is_the_subscriber_of_the_fake_hss(self):
        example = (HERE.parent / "fake_diameter/example.yaml").read_text(encoding="utf-8")
        subscriber = example.split(f"private_identity: {self.identity}")[1]
        subscriber = subscriber.split("private_identity:")[0]
        self.assertIn(f"realm: {self.realm} ", example)
        self.assertIn(f"k: {self.keys['aka_K'][2:]}\n", subscriber)
        self.assertIn(f"op: {self.keys['aka_OP'][2:]}\n", subscriber)
        self.assertNotIn("amf:", subscriber)  # the default, 0000
        self.assertEqual(self.keys["aka_AMF"], "0x0000")
        self.assertEqual(self.keys["username"], self.identity)


class Regmatch(ctypes.Structure):
    _fields_ = [("start", ctypes.c_int), ("end", ctypes.c_int)]


def posix_groups(expression, text):
    """The groups of regcomp(REG_EXTENDED) and regexec(), None without a match."""
    libc = ctypes.CDLL(None)
    compiled = ctypes.create_string_buffer(256)
    if libc.regcomp(compiled, expression.encode(), 1) != 0:
        raise ValueError(expression)
    groups = (Regmatch * 10)()
    data = text.encode()
    failed = libc.regexec(compiled, data, 10, groups, 0)
    libc.regfree(compiled)
    if failed:
        return None
    return [data[g.start : g.end].decode() for g in groups if g.start >= 0]


# The second format comes first in the attribute lines, so the answer must follow the m= line.
OFFER = (
    "INVITE sip:+447700900199@ims.test SIP/2.0\r\n"
    "Supported: 100rel,precondition,timer\r\n"
    "Content-Type: application/sdp\r\n"
    "\r\n"
    "v=0\r\n"
    "o=- 5 1 IN IP4 10.46.0.10\r\n"
    "s=-\r\n"
    "c=IN IP4 10.46.0.10\r\n"
    "b=AS:99\r\n"
    "t=0 0\r\n"
    "m=audio 49152 RTP/AVP 104 9 101\r\n"
    "b=AS:42\r\n"
    "b=RS:600\r\n"
    "b=RR:2000\r\n"
    "a=rtpmap:9 G722/8000\r\n"
    "a=rtpmap:104 EVS/16000/1\r\n"
    "a=fmtp:101 0-15\r\n"
    "a=fmtp:104 br=5.9-24.4;bw=nb-swb\r\n"
    "a=rtpmap:101 telephone-event/16000\r\n"
    "a=curr:qos local none\r\n"
    "a=curr:qos remote none\r\n"
)


class TestNumberExpressions(unittest.TestCase):
    """What the regular expressions of test_number.xml take from an offer."""

    @classmethod
    def setUpClass(cls):
        cls.commands = list(ElementTree.parse(HERE / "test_number.xml").getroot())

    def values(self, command, text, values=None):
        values = dict(values or {})
        for action in command.findall("action/*"):
            names = action.get("assign_to").split(",")
            if action.tag == "assignstr":
                values[names[0]] = re.sub(
                    r"\[\$(\w+)\]", lambda m: values[m.group(1)], action.get("value")
                )
            elif action.tag == "ereg":
                where = values[action.get("variable")] if action.get("variable") else text
                groups = posix_groups(action.get("regexp"), where)
                if groups:
                    values.update(zip(names, groups))
        values.pop("_", None)
        return values

    def test_offer_of_a_phone(self):
        self.assertEqual(
            self.values(self.commands[0], OFFER),
            {
                "profile": "RTP/AVP",
                "format": "104",
                "rtpmap": "\r\na=rtpmap:104 EVS/16000/1",
                "fmtp": "\r\na=fmtp:104 br=5.9-24.4;bw=nb-swb",
                "bandwidth": "\r\nb=AS:42",
                "rs": "\r\nb=RS:600",
                "rr": "\r\nb=RR:2000",
                "reliable": "Supported: 100rel",
                "precondition": "a=curr:qos local none",
                "caller_qos": "none",
                "unconfirmed": "a=curr:qos local none",
            },
        )

    def test_smallest_offer(self):
        offer = "\r\n\r\nm=audio 5000 RTP/AVP 96\r\na=rtpmap:96 AMR-WB/16000\r\n"
        self.assertEqual(
            self.values(self.commands[0], offer),
            {"profile": "RTP/AVP", "format": "96", "rtpmap": "\r\na=rtpmap:96 AMR-WB/16000"},
        )

    def test_direction_of_the_answer(self):
        refresh = [c for c in self.commands if c.get("request") in ("UPDATE", "INVITE")][-2:]
        self.assertEqual([c.get("request") for c in refresh], ["UPDATE", "INVITE"])
        expected = {
            "sendrecv": "sendrecv",
            "sendonly": "recvonly",
            "recvonly": "sendonly",
            "inactive": "inactive",
        }  # RFC 3264 6.1
        for command in refresh:
            values = {}
            for offered, answered in [*expected.items(), ("sendrecv", "sendrecv")]:
                text = f"\r\n\r\nm=audio 5000 RTP/AVP 96\r\na={offered}\r\n"
                values = self.values(command, text, values)
                self.assertEqual(values["answer"], answered)
            # An UPDATE without SDP after a hold
            values = self.values(refresh[0], "UPDATE sip:x SIP/2.0\r\n\r\n", values)
            self.assertEqual((values["answer"], values["media"]), ("sendrecv", "none"))


if __name__ == "__main__":
    unittest.main()
