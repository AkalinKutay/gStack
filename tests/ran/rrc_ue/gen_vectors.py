#!/usr/bin/env python3
"""Encode with pycrate what RRC has to send to the first UE of a cell (messages_test.cpp).

  gen_vectors.py --pycrate <pycrate checkout> --out tests/ran/rrc_ue/vectors.txt

pycrate: https://github.com/pycrate-org/pycrate, commit 5c35da0587416585d537de0d0b646f1ab9a57627.
The values are written down here from ran-protocols.md (2.4, 2.8, 2.13, 3.6, 6.4, 6.8), not taken
from RRC. The cell and the parts that do not depend on the UE are those of
tests/ran/rrc_codec/gen_vectors.py.

The UE: PUCCH index u = 0; NEA2, NIA2; 256QAM both ways. Session 1 has the flow 9 of 5QI 9 and, in a
call, the flow 1 of 5QI 1. Output, one message per line: <name> <ASN.1 type> <octets in hex>
"""

import argparse
import copy
import importlib.util
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_codec_vectors():
    path = HERE.parent / "rrc_codec" / "gen_vectors.py"
    spec = importlib.util.spec_from_file_location("codec_vectors", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


codec = load_codec_vectors()
CELL = codec.CELLS[20]
N_RB, PCI = CELL["n_rb"], codec.PCI

# 2.13 for u = 0: g = 0, q = 0
codec.UE.update({"symbol": 0, "sr_shift": 0, "sr_offset": 8, "csi_offset": 8})
codec.SR_RESOURCE["periodicityAndOffset"] = ("sl10", 8)
codec.SRS_RESOURCE.update({
    "transmissionComb": ("n2", {"combOffset-n2": 0, "cyclicShift-n2": 0}),
    "resourceType": ("periodic", {"periodicityAndOffset-p": ("sl40", 7)}), "sequenceId": PCI,
})


def pdsch_config(table, new):
    """2.3, 2.4: scrambled with the PCI."""
    config = codec.pdsch_config(CELL, table, new)
    config["dataScramblingIdentityPDSCH"] = PCI
    config["dmrs-DownlinkForPDSCH-MappingTypeA"][1]["scramblingID0"] = PCI
    return config


def pusch_config(table):
    config = {
        "dataScramblingIdentityPUSCH": PCI, "txConfig": "codebook",
        "dmrs-UplinkForPUSCH-MappingTypeA": ("setup", {
            "dmrs-AdditionalPosition": "pos1",
            "transformPrecodingDisabled": {"scramblingID0": PCI},
        }),
        "pusch-PowerControl": {
            "p0-AlphaSets": [{"p0-PUSCH-AlphaSetId": 0, "p0": 0, "alpha": "alpha1"}],
        },
        "resourceAllocation": "resourceAllocationType1", "codebookSubset": "nonCoherent",
        "maxRank": 1,
        # TS 38.331 6.3.2, BetaOffsets: what holds if the fields are absent
        "uci-OnPUSCH": ("setup", {
            "betaOffsets": ("semiStatic", {
                "betaOffsetACK-Index1": 11, "betaOffsetACK-Index2": 11, "betaOffsetACK-Index3": 11,
                "betaOffsetCSI-Part1-Index1": 13, "betaOffsetCSI-Part1-Index2": 13,
            }),
            "scaling": "f1",
        }),
    }
    if table != "qam64":
        config["mcs-Table"] = table
    return config


def serving_cell(table, cqi_table):
    cell = copy.deepcopy(codec.serving_cell(CELL, table, cqi_table))
    downlink = cell["initialDownlinkBWP"]
    coreset = downlink["pdcch-Config"][1]["controlResourceSetToAddModList"][0]
    coreset["pdcch-DMRS-ScramblingID"] = PCI
    downlink["pdsch-Config"] = ("setup", pdsch_config(table, new=True))
    uplink = cell["uplinkConfig"]["initialUplinkBWP"]
    uplink["pucch-Config"][1]["pucch-PowerControl"] = {
        "deltaF-PUCCH-f0": 0, "deltaF-PUCCH-f2": 0,
        "p0-Set": [{"p0-PUCCH-Id": 1, "p0-PUCCH-Value": 0}],
    }
    uplink["pusch-Config"] = ("setup", pusch_config(table))
    # 2.13: as p0-NominalWithGrant, alpha 1
    uplink["srs-Config"][1]["srs-ResourceSetToAddModList"][0].update(
        {"alpha": "alpha1", "p0": -96})
    return cell


SRB2_CHANNEL = codec.channel(3, "infinity", "ms5", 0)
# 5QI 9, priority level 90: 8 + 89 // 15
DATA_CHANNEL = codec.channel(13, "kBps8", "ms100", 4)
VOICE_CHANNEL = codec.channel(5, "kBps8", "ms100", 2)


def data_drb(identity):
    return {**codec.DATA_DRB, "drb-Identity": identity}


VOICE_DRB = {
    "cnAssociation": codec.sdap(1, False, False, **{"mappedQoS-FlowsToAdd": [1]}),
    "drb-Identity": 2,
    "pdcp-Config": {
        "drb": {"discardTimer": "ms75", "pdcp-SN-SizeUL": "len12bits",
                "pdcp-SN-SizeDL": "len12bits", "headerCompression": ("notUsed", 0)},
        "t-Reordering": "ms40",
    },
}


def write_messages(out, rrc):
    def cell_group(value):
        rrc.CellGroupConfig.set_val({"cellGroupId": 0, **value})
        return rrc.CellGroupConfig.to_uper()

    def dcch(name, message, transaction, ies):
        out.add(name, rrc.DL_DCCH_Message, codec.dl_dcch(message, transaction, ies))

    def reconfiguration(name, transaction, bearers, group, nas=None, key=None):
        ies = {"nonCriticalExtension": {"masterCellGroup": cell_group(group)}}
        if bearers:
            ies["radioBearerConfig"] = bearers
        if nas:
            ies["nonCriticalExtension"]["dedicatedNAS-MessageList"] = nas
        if key:
            ies["nonCriticalExtension"]["masterKeyUpdate"] = key
        dcch(name, "rrcReconfiguration", transaction, ies)

    # Each message with an answer takes the next transaction identifier; the first one is 1.
    out.add("setup", rrc.DL_CCCH_Message, {"message": ("c1", ("rrcSetup", {
        "rrc-TransactionIdentifier": 1, "criticalExtensions": ("rrcSetup", {
            "radioBearerConfig": {"srb-ToAddModList": [{"srb-Identity": 1}]},
            "masterCellGroup": cell_group({
                "rlc-BearerToAddModList": [
                    codec.bearer(1, ("srb-Identity", 1), codec.SRB_RLC, codec.SRB1_CHANNEL)],
                "mac-CellGroupConfig": codec.MAC, "physicalCellGroupConfig": codec.PHYSICAL,
                "spCellConfig": {"spCellConfigDedicated": serving_cell("qam64", "table1")},
            }),
        }),
    }))})
    dcch("security_mode_command", "securityModeCommand", 2, {
        "securityConfigSMC": {
            "securityAlgorithmConfig": codec.SECURITY["securityAlgorithmConfig"]}})
    rrc.UE_CapabilityRequestFilterNR.set_val({
        "frequencyBandListFilter": [("bandInformationNR", {"bandNR": 78})]})
    rrc.UECapabilityEnquiry_v1560_IEs.set_val({
        "nonCriticalExtension": {"rrc-SegAllowed-r16": "enabled"}})
    dcch("capability_enquiry", "ueCapabilityEnquiry", 3, {
        "ue-CapabilityRAT-RequestList": [{
            "rat-Type": "nr",
            "capabilityRequestFilter": rrc.UE_CapabilityRequestFilterNR.to_uper(),
        }],
        "ue-CapabilityEnquiryExt": rrc.UECapabilityEnquiry_v1560_IEs.to_uper(),
    })

    # 6.3, step 20
    reconfiguration(
        "session", 0,
        {"srb-ToAddModList": [{"srb-Identity": 2}], "drb-ToAddModList": [data_drb(1)],
         "securityConfig": codec.SECURITY},
        {
            "rlc-BearerToAddModList": [
                codec.bearer(2, ("srb-Identity", 2), codec.SRB_RLC, SRB2_CHANNEL),
                codec.bearer(4, ("drb-Identity", 1), codec.DRB_RLC, DATA_CHANNEL),
            ],
            "spCellConfig": {"spCellConfigDedicated": {
                "initialDownlinkBWP": {
                    "pdsch-Config": ("setup", pdsch_config("qam256", new=False))},
                "uplinkConfig": {"initialUplinkBWP": {
                    "pusch-Config": ("setup", pusch_config("qam256"))}},
                "csi-MeasConfig": ("setup", {
                    "csi-ReportConfigToAddModList": [codec.csi_report(CELL, "table2")]}),
                "tag-Id": 0,
            }},
        },
        nas=[b"\x7e\x01"])
    # 6.8.3
    reconfiguration(
        "call", 1, {"drb-ToAddModList": [VOICE_DRB], "securityConfig": codec.SECURITY},
        {"rlc-BearerToAddModList": [
            codec.bearer(5, ("drb-Identity", 2), codec.VOICE_RLC, VOICE_CHANNEL)]},
        nas=[b"\x51"])
    reconfiguration("call_end", 2, {"drb-ToReleaseList": [2]}, {"rlc-BearerToReleaseList": [5]},
                    nas=[b"\x52"])

    # 2.6
    bwp, csi = codec.ul_resources(CELL, "table2")
    reconfiguration(
        "ul_resources", 3, None,
        {"spCellConfig": {"spCellConfigDedicated": {
            "uplinkConfig": {"initialUplinkBWP": bwp}, "csi-MeasConfig": csi, "tag-Id": 0,
        }}})
    # 6.8.6: the first C-RNTI of ran-cp (2.6)
    reconfiguration(
        "key_refresh", 0,
        {
            "srb-ToAddModList": [{"srb-Identity": srb, "reestablishPDCP": "true"}
                                 for srb in (1, 2)],
            "drb-ToAddModList": [{"drb-Identity": 1, "reestablishPDCP": "true"}],
        },
        {
            "rlc-BearerToAddModList": [codec.kept(1), codec.kept(2), codec.kept(4)],
            "spCellConfig": {
                "reconfigurationWithSync": {"newUE-Identity": 0xF000, "t304": "ms1000"},
                "spCellConfigDedicated": {
                    "firstActiveDownlinkBWP-Id": 0,
                    "uplinkConfig": {"initialUplinkBWP": bwp, "firstActiveUplinkBWP-Id": 0},
                    "csi-MeasConfig": csi, "tag-Id": 0,
                },
            },
        },
        key={"keySetChangeIndicator": True, "nextHopChainingCount": 0})

    # 6.5
    dcch("reestablishment", "rrcReestablishment", 1, {"nextHopChainingCount": 0})
    reconfiguration(
        "after_reestablishment", 2,
        {
            "srb-ToAddModList": [{"srb-Identity": 2, "reestablishPDCP": "true"}],
            "drb-ToAddModList": [{"drb-Identity": 1, "reestablishPDCP": "true"}],
        },
        {
            "rlc-BearerToAddModList": [
                {"logicalChannelIdentity": 1, "mac-LogicalChannelConfig": codec.SRB1_CHANNEL},
                codec.kept(2), codec.kept(4),
            ],
            "mac-CellGroupConfig": codec.MAC, "physicalCellGroupConfig": codec.PHYSICAL,
            "spCellConfig": {"spCellConfigDedicated": serving_cell("qam256", "table2")},
        })
    # 6.8.6: the COUNT of DRB 1 comes to its end
    reconfiguration(
        "replacement", 3,
        {"drb-ToReleaseList": [1], "drb-ToAddModList": [data_drb(2)],
         "securityConfig": codec.SECURITY},
        {
            "rlc-BearerToAddModList": [
                codec.bearer(5, ("drb-Identity", 2), codec.DRB_RLC, DATA_CHANNEL)],
            "rlc-BearerToReleaseList": [4],
        })
    dcch("information_transfer", "dlInformationTransfer", 0, {"dedicatedNAS-Message": b"\x7e\x61"})
    dcch("release", "rrcRelease", 1, {})
    out.add("reject", rrc.DL_CCCH_Message, {"message": ("c1", ("rrcReject", {
        "criticalExtensions": ("rrcReject", {"waitTime": 5})}))})


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pycrate", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    arguments = parser.parse_args()
    sys.path.insert(0, str(arguments.pycrate))
    from pycrate_asn1dir import RRCNR
    codec.drop_release_18(RRCNR.NR_RRC_Definitions)
    vectors = codec.Vectors()
    write_messages(vectors, RRCNR.NR_RRC_Definitions)
    vectors.write(arguments.out)


if __name__ == "__main__":
    main()
