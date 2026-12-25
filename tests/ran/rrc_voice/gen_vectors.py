#!/usr/bin/env python3
"""Encode with pycrate what goes over N2 and the air in a call (vectors_test.cpp).

  gen_vectors.py --pycrate <pycrate checkout> --out tests/ran/rrc_voice/vectors.txt

pycrate: https://github.com/pycrate-org/pycrate, commit 5c35da0587416585d537de0d0b646f1ab9a57627.
The values are written down here from ran-protocols.md (2.4.1, 2.11, 6.8, 7.2), not taken from the
gNB. The UE is the first one of the cell: RAN UE NGAP ID 0, AMF UE NGAP ID 1, PUCCH index 0. It has
the sessions 1 (flow 9 of 5QI 9, DRB 1) and 2 (flow 5 of 5QI 5, DRB 2); the call is the flow 2 of
5QI 1 in session 2, DRB 3. Output, one message per line: <name> <octets in hex>
"""

import argparse
import hashlib
import hmac
import importlib.util
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TESTS = HERE.parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


n2 = load("n2_vectors", TESTS / "vectors" / "ngap" / "gen_vectors.py")
air = load("air_vectors", TESTS / "ran" / "rrc_ue" / "gen_vectors.py")
codec = air.codec

PAIR = [("AMF-UE-NGAP-ID", 1), ("RAN-UE-NGAP-ID", 0)]
LOCATION = ("UserLocationInformation", ("userLocationInformationNR", {
    "nR-CGI": {"pLMNIdentity": n2.plmn("001", "01"), "nRCellIdentity": (1 << 14 | 1, 36)},
    "tAI": n2.tai(1),
}))
IMS, VOICE_QFI, VOICE_DRB = 2, 2, 3
NEW_KEY = bytes((0x40 + 5 * i) % 256 for i in range(32))  # key_of(0x40)


def n2_messages(ngap):
    """(name, procedure, kind, IEs)"""
    initiating, successful = "InitiatingMessage", "SuccessfulOutcome"
    modify, notify = "pDUSessionResourceModify", "pDUSessionResourceNotify"

    def request(ies, nas):
        return PAIR + [("PDUSessionResourceModifyListModReq", [
            {"pDUSessionID": IMS, "nAS-PDU": nas,
             "pDUSessionResourceModifyRequestTransfer": n2.modify_transfer(ngap, ies)}])]

    def voice(rate):
        rates = n2.gbr(rate, rate, 2 * rate, 2 * rate,
                       **{"notificationControl": "notification-requested"})
        return [("QosFlowAddOrModifyRequestList", [
            n2.flow(VOICE_QFI, 1, rates=rates, retention=n2.arp(2, preempt=True))])]

    def done(value):
        return PAIR + [LOCATION, ("PDUSessionResourceModifyListModRes", [
            {"pDUSessionID": IMS, "pDUSessionResourceModifyResponseTransfer": ngap.transfer(
                "PDUSessionResourceModifyResponseTransfer", value)}])]

    def failed(cause):
        return PAIR + [LOCATION, ("PDUSessionResourceFailedToModifyListModRes", [
            {"pDUSessionID": IMS, "pDUSessionResourceModifyUnsuccessfulTransfer": ngap.transfer(
                "PDUSessionResourceModifyUnsuccessfulTransfer",
                {"cause": ("radioNetwork", cause)})}])]

    def notification(value):
        return PAIR + [LOCATION, ("PDUSessionResourceNotifyList", [
            {"pDUSessionID": IMS, "pDUSessionResourceNotifyTransfer": ngap.transfer(
                "PDUSessionResourceNotifyTransfer", value)}])]

    def fulfilment(word):
        return notification({"qosFlowNotifyList": [
            {"qosFlowIdentifier": VOICE_QFI, "notificationCause": word}]})

    return [
        ("call_request", modify, initiating, request(voice(44100), b"\x7e\x51")),
        ("call_response", modify, successful,
         done({"qosFlowAddOrModifyResponseList": [{"qosFlowIdentifier": VOICE_QFI}]})),
        # 10 Mbit/s is more than the cell has for a UE with the lowest MCS.
        ("call_request_too_much", modify, initiating, request(voice(10**7), b"\x7e\x51")),
        ("call_response_too_much", modify, successful, failed("radio-resources-not-available")),
        ("call_end_request", modify, initiating, request([("QosFlowToReleaseList", [
            {"qosFlowIdentifier": VOICE_QFI, "cause": n2.RELEASE}])], b"\x7e\x52")),
        ("call_end_response", modify, successful, done({})),
        ("notify_not_fulfilled", notify, initiating, fulfilment("not-fulfilled")),
        ("notify_fulfilled", notify, initiating, fulfilment("fulfilled")),
        ("notify_preempted", notify, initiating, notification({"qosFlowReleasedList": [
            {"qosFlowIdentifier": VOICE_QFI,
             "cause": ("radioNetwork", "release-due-to-pre-emption")}]})),
        ("capability_check_request", "uERadioCapabilityCheck", initiating, PAIR),
        ("capability_check_response", "uERadioCapabilityCheck", successful,
         PAIR + [("IMSVoiceSupportIndicator", "supported")]),
        ("new_key_request", "uEContextModification", initiating,
         PAIR + [("SecurityKey", (int.from_bytes(NEW_KEY, "big"), 256))]),
        ("new_key_response", "uEContextModification", successful, PAIR),
    ]


def drx_config(start_offset_ms):
    """The profile of 2.11"""
    return {
        "drx-onDurationTimer": ("milliSeconds", "ms10"), "drx-InactivityTimer": "ms10",
        "drx-HARQ-RTT-TimerDL": 56, "drx-HARQ-RTT-TimerUL": 56,
        "drx-RetransmissionTimerDL": "sl16", "drx-RetransmissionTimerUL": "sl16",
        "drx-LongCycleStartOffset": ("ms40", start_offset_ms), "drx-SlotOffset": 0,
    }


def air_messages(rrc):
    """(name, octets). The transaction identifiers are those of a call right after the setup of the
    sessions, whose RRCReconfiguration is the fourth message with one."""
    def reconfiguration(transaction, bearers, group, nas=None):
        rrc.CellGroupConfig.set_val({"cellGroupId": 0, **group})
        extension = {"masterCellGroup": rrc.CellGroupConfig.to_uper()}
        if nas:
            extension["dedicatedNAS-MessageList"] = nas
        ies = {"nonCriticalExtension": extension}
        if bearers:
            ies["radioBearerConfig"] = bearers
        rrc.DL_DCCH_Message.set_val(codec.dl_dcch("rrcReconfiguration", transaction, ies))
        return rrc.DL_DCCH_Message.to_uper()

    lcid = VOICE_DRB + 3
    voice = {**air.VOICE_DRB, "drb-Identity": VOICE_DRB, "cnAssociation": codec.sdap(
        IMS, False, False, **{"mappedQoS-FlowsToAdd": [VOICE_QFI]})}
    voice["pdcp-Config"] = {**voice["pdcp-Config"], "drb": {
        **voice["pdcp-Config"]["drb"], "integrityProtection": "enabled"}}
    # CSI in slot 8 and SRS in slot 7 of every 40 (2.13): on-duration from slot 6 on
    def mac(drx):
        return {"mac-CellGroupConfig": {"drx-Config": drx, "skipUplinkTxDynamic": False}}

    on, off = mac(("setup", drx_config(3))), mac(("release", 0))
    ended = {"rlc-BearerToReleaseList": [lcid]}
    return [
        ("air_call", reconfiguration(
            1, {"drb-ToAddModList": [voice], "securityConfig": codec.SECURITY},
            {"rlc-BearerToAddModList": [codec.bearer(
                lcid, ("drb-Identity", VOICE_DRB), codec.VOICE_RLC, air.VOICE_CHANNEL)]},
            nas=[b"\x7e\x51"])),
        ("air_drx_on", reconfiguration(2, None, on)),
        ("air_drx_off", reconfiguration(3, None, off)),
        ("air_drx_on_again", reconfiguration(0, None, on)),
        ("air_call_end", reconfiguration(1, {"drb-ToReleaseList": [VOICE_DRB]}, {**ended, **off},
                                         nas=[b"\x7e\x52"])),
    ]


def next_key(k_gnb, pci, arfcn):
    """TS 33.501 V17.16.0 A.11"""
    s = (b"\x70" + pci.to_bytes(2, "big") + b"\x00\x02" + arfcn.to_bytes(3, "big") + b"\x00\x03")
    return hmac.new(k_gnb, s, hashlib.sha256).digest()


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pycrate", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    arguments = parser.parse_args()
    sys.path.insert(0, str(arguments.pycrate))
    from pycrate_asn1dir import NGAP, RRCNR
    codec.drop_release_18(RRCNR.NR_RRC_Definitions)
    ngap = n2.Ngap(NGAP)
    lines = [(name, ngap.pdu(procedure, kind, ngap.container(
        ngap.procedure(procedure, kind)[2], ies))) for name, procedure, kind, ies in
        n2_messages(ngap)]
    lines += air_messages(RRCNR.NR_RRC_Definitions)
    # Of the cell of the tests: PCI 1, SSB at ARFCN 632640
    lines.append(("next_key", next_key(NEW_KEY, 1, 632640)))
    arguments.out.write_text("".join(f"{name} {octets.hex()}\n" for name, octets in lines))


if __name__ == "__main__":
    main()
