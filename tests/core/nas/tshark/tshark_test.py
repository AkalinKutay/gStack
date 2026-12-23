#!/usr/bin/env python3
"""Let the NAS dissector of Wireshark read the messages of our encoder.

  tshark_test.py <core_nas_samples>

tshark comes from GSTACK_TSHARK or PATH; without it the exit status is 77 (skipped). The expected
values are those of samples.cpp, written here by hand. Fields that EXPECTED does not name are not
compared, but no message may be malformed or have an expert note. Written for Wireshark 3.6.
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree
from pathlib import Path

DLT_USER0 = 147
TMSI = str(0xC0DE1234)
GUTI = {"3gpp.tmsi": [TMSI], "nas_5gs.amf_region_id": ["1"], "nas_5gs.amf_set_id": ["4"],
        "nas_5gs.amf_pointer": ["2"]}
WHOLE_REQUEST = {
    "nas_5gs.mm.sst": ["1", "2"], "nas_5gs.mm.mm_sd": ["66051"], "nas_5gs.tac": ["7"],
    "nas_5gs.ul_data_sts_psi_5_b5": ["1"], "nas_5gs.ul_data_sts_psi_9_b1": ["1"],
    "nas_5gs.ul_data_sts_psi_1_b1": ["0"], "nas_5gs.pdu_ses_sts_psi_1_b1": ["1"],
    "nas_5gs.pdu_ses_sts_psi_9_b1": ["0"], "nas_5gs.mm.ue_usage_setting": ["1"],
    "nas_5gs.mm.drx_value": ["3"], "nas_5gs.mm.ng_ran_rcu": ["1"],
}
EXPECTED = {
    "registration_request_suci": {
        "nas_5gs.mm.message_type": ["0x41"], "nas_5gs.mm.5gs_reg_type": ["1"],
        "nas_5gs.mm.for": ["1"], "nas_5gs.mm.nas_key_set_id.h1": ["7"],
        "nas_5gs.mm.type_id": ["1"], "e212.mcc": ["999"], "e212.mnc": ["70"],
        "nas_5gs.mm.suci.routing_indicator": ["0"], "nas_5gs.mm.suci.scheme_id": ["0"],
        "nas_5gs.mm.suci.msin": ["0123456789"], "nas_5gs.mm.5g_ea0": ["1"],
        "nas_5gs.mm.ia0": ["0"], "nas_5gs.mm.5g_128_ia2": ["1"]},
    "registration_request_suci_a": {
        "nas_5gs.mm.suci.routing_indicator": ["0678"], "nas_5gs.mm.suci.scheme_id": ["1"],
        "nas_5gs.mm.suci.pki": ["27"],
        "nas_5gs.mm.suci.scheme_output.ciphertext": ["20:21:22:23:24"],
        "nas_5gs.mm.suci.scheme_output.mac_tag": ["0x25262728292a2b2c"]},
    "registration_request_whole": {
        "nas_5gs.mm.5gs_reg_type": ["2"], "nas_5gs.mm.for": ["0"],
        "nas_5gs.mm.nas_key_set_id.h1": ["3"], **GUTI, **WHOLE_REQUEST},
    # The outer message has the clear text elements only; the container has the whole one.
    "registration_request_container": {
        "nas_5gs.mm.5gs_reg_type": ["1", "2"], "3gpp.tmsi": [TMSI] * 2, **WHOLE_REQUEST},
    "registration_accept": {
        "nas_5gs.mm.reg_res.res": ["1"], **GUTI, "nas_5gs.tac": ["7", "9"],
        "nas_5gs.mm.sst": ["1", "2", "3"], "nas_5gs.mm.mm_sd": ["66051", "5"],
        "nas_5gs.mm.rej_s_nssai.cause": ["1"], "nas_5gs.nw_feat_sup.vops_3gpp": ["1"],
        "nas_5gs.pdu_ses_sts_psi_5_b5": ["1"], "nas_5gs.mm.drx_value": ["2"],
        "gsm_a.gm.gmm.gprs_timer3_unit": ["0"], "gsm_a.gm.gmm.gprs_timer3_value": ["5"],
        "gsm_a.gm.gmm.gprs_timer2_unit": ["1"], "gsm_a.gm.gmm.gprs_timer2_value": ["12"]},
    "registration_accept_two_plmns": {"nas_5gs.tac": ["7", "9"]},
    "registration_complete": {"nas_5gs.mm.message_type": ["0x43"]},
    "registration_reject": {"nas_5gs.mm.5gmm_cause": ["22"]},
    "identity_request": {"nas_5gs.mm.type_id": ["1"]},
    "identity_response": {"nas_5gs.mm.suci.msin": ["0123456789"]},
    "security_mode_command": {
        "nas_5gs.mm.nas_sec_algo_enc": ["2"], "nas_5gs.mm.nas_sec_algo_ip": ["1"],
        "nas_5gs.mm.nas_key_set_id": ["4"], "nas_eps.emm.imeisv_req": ["1"],
        "nas_5gs.mm.rinmr": ["1"], "nas_5gs.mm.hdp": ["0"], "nas_5gs.mm.128eia2": ["1"]},
    "security_mode_complete": {"nas_5gs.mm.imeisv": ["4901542032375186"], **WHOLE_REQUEST},
    "security_mode_reject": {"nas_5gs.mm.5gmm_cause": ["24"]},
    "authentication_request": {
        "nas_5gs.mm.nas_key_set_id": ["4"], "nas_5gs.mm.abba_contents": ["00:00"],
        "gsm_a.dtap.rand": ["00:01:02:03:04:05:06:07:08:09:0a:0b:0c:0d:0e:0f"],
        "gsm_a.dtap.autn": ["0f:0e:0d:0c:0b:0a:09:08:07:06:05:04:03:02:01:00"]},
    "authentication_response": {
        "nas_eps.emm.res": ["00:01:02:03:04:05:06:07:08:09:0a:0b:0c:0d:0e:0f"]},
    "authentication_failure": {
        "nas_5gs.mm.5gmm_cause": ["21"],
        "gsm_a.dtap.auts": ["01:02:03:04:05:06:07:08:09:0a:0b:0c:0d:0e"]},
    "authentication_reject": {"nas_5gs.mm.message_type": ["0x58"]},
    "ue_deregistration_request": {
        "nas_5gs.mm.switch_off": ["1"], "nas_5gs.mm.acc_type": ["1"], **GUTI},
    "ue_deregistration_accept": {"nas_5gs.mm.message_type": ["0x46"]},
    "network_deregistration_request": {
        "nas_5gs.mm.re_reg_req": ["1"], "nas_5gs.mm.5gmm_cause": ["10"]},
    "network_deregistration_accept": {"nas_5gs.mm.message_type": ["0x48"]},
    "service_request": {
        "nas_5gs.mm.serv_type": ["2"], "nas_5gs.mm.nas_key_set_id": ["1"],
        "nas_5gs.amf_set_id": ["4"], "nas_5gs.amf_pointer": ["2"], "3gpp.tmsi": [TMSI],
        "nas_5gs.ul_data_sts_psi_9_b1": ["1"], "nas_5gs.pdu_ses_sts_psi_9_b1": ["0"]},
    "service_accept": {
        "nas_5gs.pdu_ses_sts_psi_1_b1": ["1"], "nas_5gs.pdu_ses_rect_res_psi_9_b1": ["1"]},
    "service_reject": {"nas_5gs.mm.5gmm_cause": ["9"]},
    "configuration_update_command": {
        "nas_5gs.mm.conf_upd_ind.ack": ["1"], "nas_5gs.mm.conf_upd_ind.red": ["0"], **GUTI},
    "configuration_update_complete": {"nas_5gs.mm.message_type": ["0x55"]},
    "mm_status": {"nas_5gs.mm.5gmm_cause": ["96"]},
    "establishment_request": {
        "nas_5gs.pdu_session_id": ["5"], "nas_5gs.proc_trans_id": ["1"],
        "nas_5gs.sm.message_type": ["0xc1"], "nas_5gs.sm.int_prot_max_data_rate_ul": ["255"],
        "nas_5gs.sm.pdu_session_type": ["3"], "nas_5gs.sm.sc_mode": ["1"],
        "nas_5gs.sm.max_nb_sup_pkt_flt.nb": ["1000"], "nas_5gs.sm.apsr": ["1"],
        "gsm_a.gm.sm.pco_pid": ["0x000d", "0x000c", "0x0012", "0x0010"]},
    "ul_nas_transport": {
        "nas_5gs.mm.message_type": ["0x67"], "nas_5gs.sm.message_type": ["0xc1"],
        "nas_5gs.pdu_session_id": ["5", "5"], "nas_5gs.mm.req_type": ["1"],
        "nas_5gs.mm.sst": ["1"], "nas_5gs.mm.mm_sd": ["66051"],
        "nas_5gs.cmn.dnn": ["ims.mnc070.mcc999.gprs"]},
    "establishment_accept": {
        "nas_5gs.sm.sel_sc_mode": ["1"], "nas_5gs.sm.pdu_session_type": ["1"],
        "nas_5gs.sm.qos_rule_id": ["1"], "nas_5gs.sm.rop": ["1"], "nas_5gs.sm.dqr": ["1"],
        "nas_5gs.sm.pf_type": ["1"], "nas_5gs.sm.qos_rule_precedence": ["255"],
        "nas_5gs.sm.qfi": ["5", "5"], "nas_5gs.sm.unit_for_session_ambr_dl": ["3"],
        "nas_5gs.sm.session_ambr_dl": ["62500"], "nas_5gs.sm.unit_for_session_ambr_ul": ["1"],
        "nas_5gs.sm.session_ambr_ul": ["50000"], "nas_5gs.sm.5gsm_cause": ["50"],
        "nas_5gs.sm.pdu_addr_inf_ipv4": ["10.46.0.2"], "nas_5gs.sm.apsi": ["0"],
        "nas_5gs.sm.5qi": ["5"], "gsm_a.gm.sm.pco.dns.ipv4": ["8.8.4.4"],
        "gsm_a.gm.sm.pco.ipv4_link_mtu_size": ["1400"],
        "gsm_a.gm.sm.pco.pcscf.ipv4": ["10.46.0.1"], "nas_5gs.cmn.dnn": ["ims"]},
    "dl_nas_transport": {
        "nas_5gs.mm.message_type": ["0x68"], "nas_5gs.sm.message_type": ["0xc2"],
        "nas_5gs.pdu_session_id": ["5", "5"]},
    "dl_nas_transport_not_forwarded": {
        "nas_5gs.sm.message_type": ["0xc1"], "nas_5gs.mm.5gmm_cause": ["90"],
        "gsm_a.gm.gmm.gprs_timer3_unit": ["3"], "gsm_a.gm.gmm.gprs_timer3_value": ["30"]},
    "establishment_reject": {
        "nas_5gs.sm.5gsm_cause": ["68"], "nas_5gs.sm.all_ssc_mode_b0": ["1"],
        "nas_5gs.sm.all_ssc_mode_b1": ["0"], "gsm_a.gm.gmm.gprs_timer3_unit": ["3"],
        "gsm_a.gm.gmm.gprs_timer3_value": ["15"]},
    "modification_command_create": {
        "nas_5gs.proc_trans_id": ["0"], "nas_5gs.sm.qos_rule_id": ["2", "3"],
        "nas_5gs.sm.rop": ["1", "1"], "nas_5gs.sm.dqr": ["0", "0"],
        "nas_5gs.sm.pkt_flt_dir": ["2", "2"], "nas_5gs.sm.pf_type": ["16", "48", "80"] * 2,
        "nas_5gs.sm.pdu_addr_inf_ipv4": ["10.46.0.3"] * 2,
        "nas_5gs.sm.qos_rule_precedence": ["10", "11"], "nas_5gs.sm.qfi": ["2", "2", "2"],
        "nas_5gs.sm.5qi": ["1"], "nas_5gs.sm.gfbr_ul": ["41"], "nas_5gs.sm.gfbr_dl": ["42"],
        "nas_5gs.sm.mfbr_ul": ["43"], "nas_5gs.sm.mfbr_dl": ["44"]},
    "modification_command_remove": {
        "nas_5gs.sm.rop": ["2"], "nas_5gs.sm.nof_pkt_filters": ["0"],
        "nas_5gs.sm.unit_for_session_ambr_dl": ["2"], "nas_5gs.sm.session_ambr_dl": ["25000"],
        "nas_5gs.sm.unit_for_session_ambr_ul": ["9"], "nas_5gs.sm.session_ambr_ul": ["31250"],
        "nas_5gs.sm.nof_params": ["0"]},
    "modification_complete": {"nas_5gs.sm.message_type": ["0xcc"]},
    "modification_command_reject": {"nas_5gs.sm.5gsm_cause": ["84"]},
    "modification_request": {"nas_5gs.proc_trans_id": ["3"], "nas_5gs.sm.5gsm_cause": ["44"]},
    "modification_reject": {"nas_5gs.sm.5gsm_cause": ["32"]},
    "release_request": {"nas_5gs.sm.5gsm_cause": ["36"]},
    "release_reject": {"nas_5gs.sm.5gsm_cause": ["43"]},
    "release_command": {"nas_5gs.sm.5gsm_cause": ["39"]},
    "release_complete": {"nas_5gs.sm.message_type": ["0xd4"]},
    "sm_status": {"nas_5gs.sm.5gsm_cause": ["47"]},
}


def write_capture(path, messages):
    with path.open("wb") as file:
        file.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, DLT_USER0))
        for pdu in messages:
            file.write(struct.pack("<IIII", 0, 0, len(pdu), len(pdu)) + pdu)


def dissect(tshark, directory, messages):
    """Fields of every message: name -> values in their order."""
    capture = directory / "nas.pcap"
    write_capture(capture, messages)
    dissector = f'uat:user_dlts:"User 0 (DLT={DLT_USER0})","nas-5gs","0","","0",""'
    # Without the preferences and plugins of the user
    environment = {**os.environ, "HOME": str(directory), "XDG_CONFIG_HOME": str(directory)}
    run = subprocess.run([tshark, "-r", str(capture), "-o", dissector, "-T", "pdml"],
                         env=environment, capture_output=True, check=False)
    if run.returncode != 0:
        sys.exit(f"tshark: {run.stderr.decode(errors='replace')}")
    packets = []
    for packet in ElementTree.fromstring(run.stdout).iter("packet"):
        fields = {}
        for element in packet.iter():
            name = element.get("name", "").replace("nas-5gs.", "nas_5gs.")
            if element.tag == "field" or name.startswith("_ws."):
                fields.setdefault(name, []).append(element.get("show") or element.get("showname"))
        packets.append(fields)
    return packets


def main():
    tshark = os.environ.get("GSTACK_TSHARK") or shutil.which("tshark")
    if not tshark:
        print("skipped: no tshark in GSTACK_TSHARK or PATH")
        return 77
    lines = subprocess.run([sys.argv[1]], check=True, capture_output=True, text=True).stdout
    samples = [line.split() for line in lines.splitlines()]
    if {name for name, _ in samples} != set(EXPECTED):
        sys.exit("samples.cpp and EXPECTED do not have the same messages")
    with tempfile.TemporaryDirectory() as directory:
        packets = dissect(tshark, Path(directory), [bytes.fromhex(pdu) for _, pdu in samples])
    if len(packets) != len(samples):
        sys.exit(f"{len(samples)} messages, but {len(packets)} packets")
    failures = 0
    compared = 0
    for (name, pdu), fields in zip(samples, packets):
        wrong = [f"{field}: {fields.get(field)}, expected {values}"
                 for field, values in EXPECTED[name].items() if fields.get(field) != values]
        wrong += [f"{field}: {values}" for field, values in fields.items()
                  if field.startswith(("_ws.expert", "_ws.malformed"))]
        compared += len(EXPECTED[name])
        failures += bool(wrong)
        for line in wrong:
            print(f"{name}: {line}")
        if wrong:
            print(f"{name}: {pdu}")
    print(f"{len(samples)} messages, {compared} fields, {failures} messages differ")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
