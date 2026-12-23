#!/usr/bin/env python3
"""Encode the reference messages with pycrate, an independent ASN.1 codec.

  gen_vectors.py --pycrate <pycrate checkout> --out tests/vectors/asn1

pycrate: https://github.com/pycrate-org/pycrate, commit
5c35da0587416585d537de0d0b646f1ab9a57627. Its RRC and NGAP modules are Rel-18.
The vectors are committed, so neither the build nor the tests need pycrate.

Output, one message per line: <name> <type> <uper|aper> <octets in hex>
  messages.txt       only fields of the release we implement: decoding and
                     encoding again gives the same octets
  later_release.txt  fields, values and procedures of a later release
"""

import argparse
import sys
from pathlib import Path

PLMN = b"\x00\xf1\x10"
CAPABILITY_RELEASES = "1530 1540 1550 1560 1570 1610 1640 1650 1690 1700 1740 1750".split()
LATE_RELEASES = "15c0 15g0 15j0 16a0 16c0 16d0 16j0 17b0 17c0 17d0".split()


class Vectors:
    def __init__(self):
        self.lines = []

    def add(self, name, asn1_type, syntax, value):
        asn1_type.set_val(value)
        encoded = asn1_type.to_uper() if syntax == "uper" else asn1_type.to_aper()
        self.lines.append(f"{name} {asn1_type._name} {syntax} {encoded.hex()}")
        return encoded

    def write(self, path):
        path.write_text("\n".join(self.lines) + "\n", encoding="ascii")


def octets(bits):
    size = (len(bits) + 7) // 8
    return int(bits.ljust(size * 8, "0"), 2).to_bytes(size, "big")


def ie(number, criticality, type_name, value):
    return {"id": number, "criticality": criticality, "value": (type_name, value)}


def initiating(code, criticality, name, ies):
    return ("initiatingMessage", {
        "procedureCode": code, "criticality": criticality, "value": (name, {"protocolIEs": ies}),
    })


# --- RRC -----------------------------------------------------------------------------------------

UE_TIMERS = {
    "t300": "ms1000", "t301": "ms1000", "t310": "ms1000", "n310": "n10", "t311": "ms3000",
    "n311": "n1", "t319": "ms1000",
}
TDD_COMMON = {
    "referenceSubcarrierSpacing": "kHz30",
    "pattern1": {
        "dl-UL-TransmissionPeriodicity": "ms5", "nrofDownlinkSlots": 7, "nrofDownlinkSymbols": 6,
        "nrofUplinkSlots": 2, "nrofUplinkSymbols": 4,
    },
}
SECURITY = {"cipheringAlgorithm": "nea2", "integrityProtAlgorithm": "nia2"}


def sliv(start, length):
    """TS 38.214, 5.1.2.1."""
    if length - 1 <= 7:
        return 14 * (length - 1) + start
    return 14 * (14 - length + 1) + (14 - 1 - start)


def carrier(n_rb):
    return [{"offsetToCarrier": 0, "subcarrierSpacing": "kHz30", "carrierBandwidth": n_rb}]


def bwp(n_rb):
    # RIV of the full carrier, start 0: TS 38.214, 5.1.2.2.2 with N = 275.
    return {"locationAndBandwidth": 275 * (n_rb - 1), "subcarrierSpacing": "kHz30"}


def cell_access(cell_identity):
    return {"plmn-IdentityInfoList": [{
        "plmn-IdentityList": [{"mcc": [0, 0, 1], "mnc": [0, 1]}],
        "trackingAreaCode": (1, 24),
        "cellIdentity": (cell_identity, 36),
        "cellReservedForOperatorUse": "notReserved",
    }]}


def rach_common(config_index, msg1_start, zcz, power, step, preambles):
    return ("setup", {
        "rach-ConfigGeneric": {
            "prach-ConfigurationIndex": config_index, "msg1-FDM": "one",
            "msg1-FrequencyStart": msg1_start, "zeroCorrelationZoneConfig": zcz,
            "preambleReceivedTargetPower": power, "preambleTransMax": "n10",
            "powerRampingStep": step, "ra-ResponseWindow": "sl20",
        },
        "ssb-perRACH-OccasionAndCB-PreamblesPerSSB": ("one", preambles),
        "ra-ContentionResolutionTimer": "sf64",
        "prach-RootSequenceIndex": ("l139", 1),
        "msg1-SubcarrierSpacing": "kHz30",
        "restrictedSetConfig": "unrestrictedSet",
    })


def sib1_minimal():
    return {
        "cellSelectionInfo": {"q-RxLevMin": -70},
        "cellAccessRelatedInfo": cell_access(0x19B0 << 12 | 1),
        "connEstFailureControl": {
            "connEstFailCount": "n1", "connEstFailOffsetValidity": "s30", "connEstFailOffset": 1,
        },
        "servingCellConfigCommon": {
            "downlinkConfigCommon": {
                "frequencyInfoDL": {
                    "frequencyBandList": [{"freqBandIndicatorNR": 78}], "offsetToPointA": 24,
                    "scs-SpecificCarrierList": carrier(51),
                },
                "initialDownlinkBWP": {
                    "genericParameters": bwp(51),
                    "pdcch-ConfigCommon": ("setup", {
                        "controlResourceSetZero": 10, "searchSpaceZero": 0, "searchSpaceSIB1": 0,
                        "pagingSearchSpace": 0, "ra-SearchSpace": 0,
                    }),
                    "pdsch-ConfigCommon": ("setup", {"pdsch-TimeDomainAllocationList": [
                        {"mappingType": "typeA", "startSymbolAndLength": 53},
                    ]}),
                },
                "bcch-Config": {"modificationPeriodCoeff": "n4"},
                "pcch-Config": {
                    "defaultPagingCycle": "rf128", "nAndPagingFrameOffset": ("oneT", 0),
                    "ns": "one",
                },
            },
            "uplinkConfigCommon": {
                "frequencyInfoUL": {"scs-SpecificCarrierList": carrier(51)},
                "initialUplinkBWP": {
                    "genericParameters": bwp(51),
                    "rach-ConfigCommon": rach_common(159, 0, 15, -104, "dB2", "n8"),
                    "pusch-ConfigCommon": ("setup", {
                        "pusch-TimeDomainAllocationList": [
                            {"k2": 4, "mappingType": "typeA", "startSymbolAndLength": 41},
                        ],
                        "p0-NominalWithGrant": -76,
                    }),
                    "pucch-ConfigCommon": ("setup", {
                        "pucch-ResourceCommon": 11, "pucch-GroupHopping": "neither",
                        "p0-nominal": -90,
                    }),
                },
                "timeAlignmentTimerCommon": "infinity",
            },
            "n-TimingAdvanceOffset": "n25600",
            "ssb-PositionsInBurst": {"inOneGroup": (0x80, 8)},
            "ssb-PeriodicityServingCell": "ms20",
            "tdd-UL-DL-ConfigurationCommon": TDD_COMMON,
            "ss-PBCH-BlockPower": -10,
        },
        "ue-TimersAndConstants": UE_TIMERS,
    }


def sib1_cell(n_rb, offset_to_point_a, ssb_power):
    """SIB1 of ran-protocols.md 6.1."""
    common_search_space = {
        "searchSpaceId": 1, "controlResourceSetId": 0,
        "monitoringSlotPeriodicityAndOffset": ("sl1", 0),
        "monitoringSymbolsWithinSlot": (1 << 13, 14),
        "nrofCandidates": {
            "aggregationLevel1": "n0", "aggregationLevel2": "n0", "aggregationLevel4": "n1",
            "aggregationLevel8": "n1", "aggregationLevel16": "n0",
        },
        "searchSpaceType": ("common", {"dci-Format0-0-AndFormat1-0": {}}),
    }
    return {
        "cellSelectionInfo": {"q-RxLevMin": -65},
        "cellAccessRelatedInfo": cell_access(1 << 14 | 1),
        "servingCellConfigCommon": {
            "downlinkConfigCommon": {
                "frequencyInfoDL": {
                    "frequencyBandList": [{"freqBandIndicatorNR": 78}],
                    "offsetToPointA": offset_to_point_a,
                    "scs-SpecificCarrierList": carrier(n_rb),
                },
                "initialDownlinkBWP": {
                    "genericParameters": bwp(n_rb),
                    "pdcch-ConfigCommon": ("setup", {
                        "controlResourceSetZero": 12, "searchSpaceZero": 0,
                        "commonSearchSpaceList": [common_search_space], "searchSpaceSIB1": 0,
                        "pagingSearchSpace": 0, "ra-SearchSpace": 1,
                    }),
                    "pdsch-ConfigCommon": ("setup", {"pdsch-TimeDomainAllocationList": [
                        {"mappingType": "typeA", "startSymbolAndLength": sliv(1, 13)},
                        {"mappingType": "typeA", "startSymbolAndLength": sliv(1, 5)},
                    ]}),
                },
                "bcch-Config": {"modificationPeriodCoeff": "n2"},
                "pcch-Config": {
                    "defaultPagingCycle": "rf128", "nAndPagingFrameOffset": ("halfT", 0),
                    "ns": "one",
                },
            },
            "uplinkConfigCommon": {
                "frequencyInfoUL": {"scs-SpecificCarrierList": carrier(n_rb)},
                "initialUplinkBWP": {
                    "genericParameters": bwp(n_rb),
                    "rach-ConfigCommon": rach_common(100, 4, 14, -104, "dB4", "n64"),
                    "pusch-ConfigCommon": ("setup", {
                        "pusch-TimeDomainAllocationList": [
                            {"k2": k2, "mappingType": "typeA", "startSymbolAndLength": sliv(0, 14)}
                            for k2 in range(1, 9)
                        ],
                        "p0-NominalWithGrant": -96,
                    }),
                    "pucch-ConfigCommon": ("setup", {
                        "pucch-ResourceCommon": 1, "pucch-GroupHopping": "neither",
                        "p0-nominal": -100,
                    }),
                },
                "timeAlignmentTimerCommon": "ms10240",
            },
            "n-TimingAdvanceOffset": "n25600",
            "ssb-PositionsInBurst": {"inOneGroup": (0x80, 8)},
            "ssb-PeriodicityServingCell": "ms20",
            "tdd-UL-DL-ConfigurationCommon": TDD_COMMON,
            "ss-PBCH-BlockPower": ssb_power,
        },
        "ue-TimersAndConstants": UE_TIMERS,
    }


def am_rlc(sn_field, poll_pdu, poll_byte, max_retx, status_prohibit):
    return ("am", {
        "ul-AM-RLC": {
            "sn-FieldLength": sn_field, "t-PollRetransmit": "ms45", "pollPDU": poll_pdu,
            "pollByte": poll_byte, "maxRetxThreshold": max_retx,
        },
        "dl-AM-RLC": {
            "sn-FieldLength": sn_field, "t-Reassembly": "ms35", "t-StatusProhibit": status_prohibit,
        },
    })


SRB_RLC = am_rlc("size12", "infinity", "infinity", "t8", "ms0")
DRB_RLC = am_rlc("size18", "p64", "kB500", "t32", "ms10")


def logical_channel(priority, bit_rate, bucket, group, sr=None):
    parameters = {
        "priority": priority, "prioritisedBitRate": bit_rate, "bucketSizeDuration": bucket,
        "logicalChannelGroup": group, "logicalChannelSR-Mask": False,
        "logicalChannelSR-DelayTimerApplied": False,
    }
    if sr is not None:
        parameters["schedulingRequestID"] = sr
    return {"ul-SpecificParameters": parameters}


def cell_group_setup():
    return {
        "cellGroupId": 0,
        "rlc-BearerToAddModList": [{
            "logicalChannelIdentity": 1, "servedRadioBearer": ("srb-Identity", 1),
            "rlc-Config": SRB_RLC,
            "mac-LogicalChannelConfig": logical_channel(1, "infinity", "ms5", 0),
        }],
        "mac-CellGroupConfig": {
            "bsr-Config": {"periodicBSR-Timer": "sf10", "retxBSR-Timer": "sf80"},
            "tag-Config": {"tag-ToAddModList": [{"tag-Id": 0, "timeAlignmentTimer": "infinity"}]},
            "phr-Config": ("setup", {
                "phr-PeriodicTimer": "sf20", "phr-ProhibitTimer": "sf20",
                "phr-Tx-PowerFactorChange": "dB1", "multiplePHR": False, "dummy": False,
                "phr-Type2OtherCell": False, "phr-ModeOtherCG": "real",
            }),
            "skipUplinkTxDynamic": False,
        },
        "physicalCellGroupConfig": {"p-NR-FR1": 23, "pdsch-HARQ-ACK-Codebook": "dynamic"},
    }


def cell_group_data():
    pdcch = {
        "controlResourceSetToAddModList": [{
            "controlResourceSetId": 1, "frequencyDomainResources": (0xFF << 37, 45), "duration": 1,
            "cce-REG-MappingType": ("nonInterleaved", 0),
            "precoderGranularity": "sameAsREG-bundle",
        }],
        "searchSpacesToAddModList": [{
            "searchSpaceId": 2, "controlResourceSetId": 1,
            "monitoringSlotPeriodicityAndOffset": ("sl1", 0),
            "monitoringSymbolsWithinSlot": (1 << 13, 14),
            "nrofCandidates": {
                "aggregationLevel1": "n0", "aggregationLevel2": "n2", "aggregationLevel4": "n2",
                "aggregationLevel8": "n1", "aggregationLevel16": "n0",
            },
            "searchSpaceType": ("ue-Specific", {"dci-Formats": "formats0-1-And-1-1"}),
        }],
    }
    pdsch = {
        "dmrs-DownlinkForPDSCH-MappingTypeA": ("setup", {"dmrs-AdditionalPosition": "pos1"}),
        "resourceAllocation": "resourceAllocationType1", "rbg-Size": "config1",
        "mcs-Table": "qam256",
        "prb-BundlingType": ("staticBundling", {"bundleSize": "wideband"}),
    }
    return {
        "cellGroupId": 0,
        "rlc-BearerToAddModList": [
            {
                "logicalChannelIdentity": 2, "servedRadioBearer": ("srb-Identity", 2),
                "rlc-Config": SRB_RLC,
                "mac-LogicalChannelConfig": logical_channel(3, "infinity", "ms50", 0, 0),
            },
            {
                "logicalChannelIdentity": 4, "servedRadioBearer": ("drb-Identity", 1),
                "rlc-Config": DRB_RLC,
                "mac-LogicalChannelConfig": logical_channel(12, "kBps8", "ms50", 1, 0),
            },
        ],
        "spCellConfig": {"spCellConfigDedicated": {
            "initialDownlinkBWP": {
                "pdcch-Config": ("setup", pdcch), "pdsch-Config": ("setup", pdsch),
            },
            "firstActiveDownlinkBWP-Id": 0,
            "pdsch-ServingCellConfig": ("setup", {"nrofHARQ-ProcessesForPDSCH": "n16"}),
            "tag-Id": 0,
        }},
    }


def cell_group_voice():
    um = ("um-Bi-Directional", {
        "ul-UM-RLC": {"sn-FieldLength": "size6"},
        "dl-UM-RLC": {"sn-FieldLength": "size6", "t-Reassembly": "ms35"},
    })

    def format0(resource, prb, symbol):
        return {"pucch-ResourceId": resource, "startingPRB": prb, "format": ("format0", {
            "initialCyclicShift": 0, "nrofSymbols": 1, "startingSymbolIndex": symbol,
        })}

    pucch = {
        "resourceSetToAddModList": [
            {"pucch-ResourceSetId": 0, "resourceList": [0, 1]},
            {"pucch-ResourceSetId": 1, "resourceList": [2]},
        ],
        "resourceToAddModList": [
            format0(0, 0, 13), format0(1, 50, 12),
            {"pucch-ResourceId": 2, "startingPRB": 1, "format": ("format2", {
                "nrofPRBs": 2, "nrofSymbols": 2, "startingSymbolIndex": 12,
            })},
        ],
        "format2": ("setup", {"maxCodeRate": "zeroDot25", "simultaneousHARQ-ACK-CSI": "true"}),
        "schedulingRequestResourceToAddModList": [{
            "schedulingRequestResourceId": 1, "schedulingRequestID": 0,
            "periodicityAndOffset": ("sl10", 8), "resource": 0,
        }],
        "dl-DataToUL-ACK": [1, 2, 3, 4, 5, 6, 7, 8],
    }
    srs = {
        "srs-ResourceSetToAddModList": [{
            "srs-ResourceSetId": 0, "srs-ResourceIdList": [0], "resourceType": ("periodic", {}),
            "usage": "codebook", "p0": -80, "alpha": "alpha1",
            "pathlossReferenceRS": ("ssb-Index", 0),
        }],
        "srs-ResourceToAddModList": [{
            "srs-ResourceId": 0, "nrofSRS-Ports": "port1",
            "transmissionComb": ("n2", {"combOffset-n2": 0, "cyclicShift-n2": 0}),
            "resourceMapping": {
                "startPosition": 0, "nrofSymbols": "n1", "repetitionFactor": "n1",
            },
            "freqDomainPosition": 0, "freqDomainShift": 0,
            "freqHopping": {"c-SRS": 12, "b-SRS": 0, "b-hop": 0},
            "groupOrSequenceHopping": "neither",
            "resourceType": ("periodic", {"periodicityAndOffset-p": ("sl40", 7)}),
            "sequenceId": 1,
        }],
    }
    drx = {
        "drx-onDurationTimer": ("milliSeconds", "ms10"), "drx-InactivityTimer": "ms10",
        "drx-HARQ-RTT-TimerDL": 56, "drx-HARQ-RTT-TimerUL": 56,
        "drx-RetransmissionTimerDL": "sl16", "drx-RetransmissionTimerUL": "sl16",
        "drx-LongCycleStartOffset": ("ms40", 3), "drx-SlotOffset": 0,
    }
    return {
        "cellGroupId": 0,
        "rlc-BearerToAddModList": [{
            "logicalChannelIdentity": 5, "servedRadioBearer": ("drb-Identity", 7),
            "reestablishRLC": "true", "rlc-Config": um,
            "mac-LogicalChannelConfig": logical_channel(5, "kBps8", "ms100", 2, 0),
        }],
        "mac-CellGroupConfig": {"drx-Config": ("setup", drx), "skipUplinkTxDynamic": False},
        "spCellConfig": {
            "reconfigurationWithSync": {"newUE-Identity": 0x4602, "t304": "ms1000"},
            "spCellConfigDedicated": {
                "uplinkConfig": {
                    "initialUplinkBWP": {
                        "pucch-Config": ("setup", pucch), "srs-Config": ("setup", srs),
                    },
                    "firstActiveUplinkBWP-Id": 0,
                    "pusch-ServingCellConfig": ("setup", {}),
                },
                "tag-Id": 0,
            },
        },
    }


def reconfiguration(transaction, radio_bearers, v1530):
    return {"message": ("c1", ("rrcReconfiguration", {
        "rrc-TransactionIdentifier": transaction,
        "criticalExtensions": ("rrcReconfiguration", {
            "radioBearerConfig": radio_bearers, "nonCriticalExtension": v1530,
        }),
    }))}


def data_bearer():
    return {
        "srb-ToAddModList": [{"srb-Identity": 2}],
        "drb-ToAddModList": [{
            "cnAssociation": ("sdap-Config", {
                "pdu-Session": 1, "sdap-HeaderDL": "absent", "sdap-HeaderUL": "present",
                "defaultDRB": True, "mappedQoS-FlowsToAdd": [1],
            }),
            "drb-Identity": 1,
            "pdcp-Config": {
                "drb": {
                    "discardTimer": "ms150", "pdcp-SN-SizeUL": "len18bits",
                    "pdcp-SN-SizeDL": "len18bits", "headerCompression": ("notUsed", 0),
                    "statusReportRequired": "true",
                },
                "t-Reordering": "ms80",
            },
        }],
        "securityConfig": {"securityAlgorithmConfig": SECURITY, "keyToUse": "master"},
    }


def voice_bearer():
    profiles = {f"profile0x{number}": number in ("0001", "0002") for number in
                "0001 0002 0003 0004 0006 0101 0102 0103 0104".split()}
    return {
        "srb-ToAddModList": [{"srb-Identity": 1, "reestablishPDCP": "true"}],
        "drb-ToAddModList": [{
            "cnAssociation": ("sdap-Config", {
                "pdu-Session": 2, "sdap-HeaderDL": "absent", "sdap-HeaderUL": "absent",
                "defaultDRB": False, "mappedQoS-FlowsToAdd": [2],
            }),
            "drb-Identity": 7, "reestablishPDCP": "true",
            "pdcp-Config": {
                "drb": {
                    "discardTimer": "ms75", "pdcp-SN-SizeUL": "len12bits",
                    "pdcp-SN-SizeDL": "len12bits",
                    "headerCompression": ("rohc", {"maxCID": 15, "profiles": profiles}),
                },
                "t-Reordering": "ms40",
            },
        }],
        "drb-ToReleaseList": [5],
        "securityConfig": {"securityAlgorithmConfig": SECURITY, "keyToUse": "master"},
    }


def capability(release="rel17"):
    profiles = {f"profile0x{number}": False for number in
                "0000 0001 0002 0003 0004 0006 0101 0102 0103 0104".split()}
    return {
        "accessStratumRelease": release,
        "pdcp-Parameters": {
            "supportedROHC-Profiles": profiles, "maxNumberROHC-ContextSessions": "cs16",
        },
        "phy-Parameters": {},
        "rf-Parameters": {"supportedBandListNR": [
            {"bandNR": 78, "mimo-ParametersPerBand": {}, "pusch-256QAM": "supported"},
        ]},
    }


def capability_chain(later=None):
    """Nest the Rel-15 to Rel-17 extensions of UE-NR-Capability; `later` goes into the last one."""
    mandatory = {
        "1700": {"measAndMobParameters-v1700": {}, "mbs-Parameters-r17": {}},
        "1740": {"redCapParameters-v1740": {}},
    }
    value = later
    for release in reversed(CAPABILITY_RELEASES):
        extension = {} if value is None else {"nonCriticalExtension": value}
        value = {**mandatory.get(release, {}), **extension}
    return value


def ul_dcch(name, transaction, ies):
    return {"message": ("c1", (name, {
        "rrc-TransactionIdentifier": transaction, "criticalExtensions": (name, ies),
    }))}


def rrc_messages(out, rrc):
    out.add("mib", rrc.BCCH_BCH_Message, "uper", {"message": ("mib", {
        "systemFrameNumber": (37, 6), "subCarrierSpacingCommon": "scs30or120",
        "ssb-SubcarrierOffset": 6, "dmrs-TypeA-Position": "pos2",
        "pdcch-ConfigSIB1": {"controlResourceSetZero": 10, "searchSpaceZero": 0},
        "cellBarred": "notBarred", "intraFreqReselection": "allowed", "spare": (0, 1),
    })})
    for name, sib1 in (
        ("sib1_minimal", sib1_minimal()),
        ("sib1_20mhz", sib1_cell(51, 32, -28)),
        ("sib1_40mhz", sib1_cell(106, 86, -31)),
    ):
        out.add(name, rrc.BCCH_DL_SCH_Message, "uper",
                {"message": ("c1", ("systemInformationBlockType1", sib1))})
    out.add("paging", rrc.PCCH_Message, "uper", {"message": ("c1", ("paging", {
        "pagingRecordList": [
            {"ue-Identity": ("ng-5G-S-TMSI", (identity, 48))}
            for identity in (0x123456789ABC, 0xFFFFFFFFFFFF)
        ],
    }))})
    out.add("rrc_setup_request", rrc.UL_CCCH_Message, "uper", {"message": ("c1", (
        "rrcSetupRequest", {"rrcSetupRequest": {
            "ue-Identity": ("randomValue", (0x123456789A, 39)), "establishmentCause": "mo-Data",
            "spare": (0, 1),
        }},
    ))})
    out.add("rrc_reestablishment_request", rrc.UL_CCCH_Message, "uper", {"message": ("c1", (
        "rrcReestablishmentRequest", {"rrcReestablishmentRequest": {
            "ue-Identity": {"c-RNTI": 0x4601, "physCellId": 1, "shortMAC-I": (0xABCD, 16)},
            "reestablishmentCause": "otherFailure", "spare": (0, 1),
        }},
    ))})
    setup = out.add("cell_group_setup", rrc.CellGroupConfig, "uper", cell_group_setup())
    data = out.add("cell_group_data", rrc.CellGroupConfig, "uper", cell_group_data())
    voice = out.add("cell_group_voice", rrc.CellGroupConfig, "uper", cell_group_voice())
    out.add("rrc_setup", rrc.DL_CCCH_Message, "uper", {"message": ("c1", ("rrcSetup", {
        "rrc-TransactionIdentifier": 0,
        "criticalExtensions": ("rrcSetup", {
            "radioBearerConfig": {"srb-ToAddModList": [{"srb-Identity": 1}]},
            "masterCellGroup": setup,
        }),
    }))})
    out.add("security_mode_command", rrc.DL_DCCH_Message, "uper",
            ul_dcch("securityModeCommand", 1,
                    {"securityConfigSMC": {"securityAlgorithmConfig": SECURITY}}))
    out.add("rrc_reconfiguration_data", rrc.DL_DCCH_Message, "uper", reconfiguration(
        2, data_bearer(),
        {"masterCellGroup": data, "dedicatedNAS-MessageList": [b"\x7e\x02" + bytes(60)]},
    ))
    out.add("rrc_reconfiguration_voice", rrc.DL_DCCH_Message, "uper", reconfiguration(
        3, voice_bearer(),
        {
            "masterCellGroup": voice, "fullConfig": "true",
            "masterKeyUpdate": {"keySetChangeIndicator": True, "nextHopChainingCount": 0},
        },
    ))
    container = out.add("ue_nr_capability", rrc.UE_NR_Capability, "uper", capability())
    out.add("ue_capability_information", rrc.UL_DCCH_Message, "uper",
            ul_dcch("ueCapabilityInformation", 1, {"ue-CapabilityRAT-ContainerList": [
                {"rat-Type": "nr", "ue-CapabilityRAT-Container": container},
            ]}))
    out.add("rrc_setup_complete", rrc.UL_DCCH_Message, "uper",
            ul_dcch("rrcSetupComplete", 0, {
                "selectedPLMN-Identity": 1, "dedicatedNAS-Message": b"\x7e\x00\x41" + bytes(20),
            }))
    # More than 200 band combinations and feature sets, as multi-band phones send them.
    combination = {"bandList": [("nr", {"bandNR": 78})], "featureSetCombination": 0}
    large = capability()
    large["rf-Parameters"]["supportedBandCombinationList"] = [combination] * 201
    large["featureSets"] = {
        "featureSetsDownlink": [{"featureSetListPerDownlinkCC": [1]}] * 1024,
    }
    out.add("ue_nr_capability_201_combinations", rrc.UE_NR_Capability, "uper", large)
    # Every extension level of the implemented release: the deepest nesting a phone sends.
    out.add("ue_nr_capability_all_levels", rrc.UE_NR_Capability, "uper",
            {**capability(), "nonCriticalExtension": capability_chain()})


# --- NGAP ----------------------------------------------------------------------------------------

def ng_setup_request_ies():
    return [
        ie(27, "reject", "GlobalRANNodeID", ("globalGNB-ID", {
            "pLMNIdentity": PLMN, "gNB-ID": ("gNB-ID", (1, 24)),
        })),
        ie(82, "ignore", "RANNodeName", "gstack-gnb"),
        ie(102, "reject", "SupportedTAList", [{"tAC": b"\0\0\1", "broadcastPLMNList": [{
            "pLMNIdentity": PLMN, "tAISliceSupportList": [{"s-NSSAI": {"sST": b"\1"}}],
        }]}]),
        ie(21, "ignore", "PagingDRX", "v128"),
    ]


def retention(priority, capability_value):
    return {
        "priorityLevelARP": priority, "pre-emptionCapability": capability_value,
        "pre-emptionVulnerability": "not-pre-emptable",
    }


GUAMI = {
    "pLMNIdentity": PLMN, "aMFRegionID": (2, 8), "aMFSetID": (1, 10), "aMFPointer": (0, 6),
}


def ng_setup_response(name, more_ies):
    return ("successfulOutcome", {
        "procedureCode": 21, "criticality": "reject", "value": ("NGSetupResponse", {
            "protocolIEs": [
                ie(1, "reject", "AMFName", name),
                ie(96, "reject", "ServedGUAMIList", [{"gUAMI": GUAMI}]),
                ie(86, "ignore", "RelativeAMFCapacity", 255),
                ie(80, "reject", "PLMNSupportList", [{
                    "pLMNIdentity": PLMN, "sliceSupportList": [{"s-NSSAI": {"sST": b"\1"}}],
                }]),
                *more_ies,
            ],
        }),
    })


def setup_transfer(bit_rate, five_qi, priority=None):
    descriptor = {"fiveQI": five_qi}
    if priority is not None:
        descriptor["priorityLevelQos"] = priority
    return {"protocolIEs": [
        ie(130, "reject", "PDUSessionAggregateMaximumBitRate", {
            "pDUSessionAggregateMaximumBitRateDL": bit_rate,
            "pDUSessionAggregateMaximumBitRateUL": bit_rate,
        }),
        ie(139, "reject", "UPTransportLayerInformation", ("gTPTunnel", {
            "transportLayerAddress": (0x7F000001, 32), "gTP-TEID": b"\0\0\0\1",
        })),
        ie(134, "reject", "PDUSessionType", "ipv4"),
        ie(136, "reject", "QosFlowSetupRequestList", [{
            "qosFlowIdentifier": 1,
            "qosFlowLevelQosParameters": {
                "qosCharacteristics": ("nonDynamic5QI", descriptor),
                "allocationAndRetentionPriority": retention(8, "shall-not-trigger-pre-emption"),
            },
        }]),
    ]}


def initial_context_setup(transfer, nr_encryption):
    return initiating(14, "reject", "InitialContextSetupRequest", [
        ie(10, "reject", "AMF-UE-NGAP-ID", 1),
        ie(85, "reject", "RAN-UE-NGAP-ID", 1),
        ie(110, "reject", "UEAggregateMaximumBitRate", {
            "uEAggregateMaximumBitRateDL": 10**9, "uEAggregateMaximumBitRateUL": 10**9,
        }),
        ie(28, "reject", "GUAMI", GUAMI),
        ie(71, "reject", "PDUSessionResourceSetupListCxtReq", [{
            "pDUSessionID": 1, "nAS-PDU": b"\x7e" * 40, "s-NSSAI": {"sST": b"\1"},
            "pDUSessionResourceSetupRequestTransfer": transfer,
        }]),
        ie(0, "reject", "AllowedNSSAI", [{"s-NSSAI": {"sST": b"\1"}}]),
        ie(119, "reject", "UESecurityCapabilities", {
            "nRencryptionAlgorithms": nr_encryption,
            "nRintegrityProtectionAlgorithms": (0xE000, 16),
            "eUTRAencryptionAlgorithms": (0, 16),
            "eUTRAintegrityProtectionAlgorithms": (0, 16),
        }),
        ie(94, "reject", "SecurityKey", (int.from_bytes(bytes(range(32)), "big"), 256)),
    ])


def ngap_messages(out, ngap):
    ies = ngap.NGAP_IEs
    pdu = ngap.NGAP_PDU_Descriptions.NGAP_PDU

    out.add("ng_setup_request", pdu, "aper",
            initiating(21, "reject", "NGSetupRequest", ng_setup_request_ies()))
    out.add("ng_setup_request_extended_name", pdu, "aper",
            initiating(21, "reject", "NGSetupRequest", ng_setup_request_ies() + [
                ie(273, "ignore", "Extended-RANNodeName", {
                    "rANNodeNameVisibleString": "gstack-gnb",
                    "rANNodeNameUTF8String": "gstack-gnb-\u00e7\u015f\u011f",
                }),
            ]))

    setup = out.add("pdu_session_setup_transfer", ies.PDUSessionResourceSetupRequestTransfer,
                    "aper", setup_transfer(10**9, 9))
    out.add("initial_context_setup_request", pdu, "aper",
            initial_context_setup(setup, (0xE000, 16)))

    modify = out.add("pdu_session_modify_transfer", ies.PDUSessionResourceModifyRequestTransfer,
                     "aper", {"protocolIEs": [
        ie(135, "reject", "QosFlowAddOrModifyRequestList", [{
            "qosFlowIdentifier": 2,
            "qosFlowLevelQosParameters": {
                "qosCharacteristics": ("nonDynamic5QI", {"fiveQI": 1}),
                "allocationAndRetentionPriority": retention(2, "may-trigger-pre-emption"),
                "gBR-QosInformation": {
                    "maximumFlowBitRateDL": 44100, "maximumFlowBitRateUL": 44100,
                    "guaranteedFlowBitRateDL": 44100, "guaranteedFlowBitRateUL": 44100,
                    "notificationControl": "notification-requested",
                },
            },
        }]),
        ie(137, "reject", "QosFlowListWithCause", [
            {"qosFlowIdentifier": 3, "cause": ("nas", "normal-release")},
        ]),
    ]})
    out.add("pdu_session_modify_request", pdu, "aper",
            initiating(26, "reject", "PDUSessionResourceModifyRequest", [
                ie(10, "reject", "AMF-UE-NGAP-ID", 2**40 - 1),
                ie(85, "reject", "RAN-UE-NGAP-ID", 2**32 - 1),
                ie(64, "reject", "PDUSessionResourceModifyListModReq", [{
                    "pDUSessionID": 2, "nAS-PDU": b"\x7e" * 300,
                    "pDUSessionResourceModifyRequestTransfer": modify,
                }]),
            ]))
    out.add("ue_context_modification_request", pdu, "aper",
            initiating(40, "reject", "UEContextModificationRequest", [
                ie(10, "reject", "AMF-UE-NGAP-ID", 70000),
                ie(85, "reject", "RAN-UE-NGAP-ID", 300),
                ie(94, "reject", "SecurityKey", (int.from_bytes(bytes(range(32)), "big"), 256)),
            ]))
    out.add("ngap_paging", pdu, "aper", initiating(24, "ignore", "Paging", [
        ie(115, "ignore", "UEPagingIdentity", ("fiveG-S-TMSI", {
            "aMFSetID": (1, 10), "aMFPointer": (0, 6), "fiveG-TMSI": b"\1\2\3\4",
        })),
        ie(50, "ignore", "PagingDRX", "v64"),
        ie(103, "ignore", "TAIListForPaging", [
            {"tAI": {"pLMNIdentity": PLMN, "tAC": b"\0\0\1"}},
        ]),
    ]))

    # usageCountUL and usageCountDL are INTEGER (0..18446744073709551615).
    for name, uplink, downlink in (
        ("release_response_usage_small", 0, 255),
        ("release_response_usage_large", 2**63, 2**64 - 1),
    ):
        report = {"startTimeStamp": b"\1\2\3\4", "endTimeStamp": b"\1\2\3\5",
                  "usageCountUL": uplink, "usageCountDL": downlink}
        out.add(name, ies.PDUSessionResourceReleaseResponseTransfer, "aper", {"iE-Extensions": [{
            "id": 144, "criticality": "ignore", "extensionValue": ("SecondaryRATUsageInformation", {
                "pDUSessionUsageReport": {"rATType": "nr", "pDUSessionTimedReportList": [report]},
            }),
        }]})

    # The SIZE constraint of UTF8String counts characters and is not PER-visible (X.691).
    names = (
        ("extended_ran_name_utf8", ies.Extended_RANNodeName, "rANNodeNameUTF8String", "gstack-gnb"),
        ("extended_ran_name_visible", ies.Extended_RANNodeName, "rANNodeNameVisibleString",
         "gstack-gnb"),
        ("extended_ran_name_utf8_300_octets", ies.Extended_RANNodeName, "rANNodeNameUTF8String",
         "\u011f" * 150),
        ("extended_amf_name_utf8", ies.Extended_AMFName, "aMFNameUTF8String",
         "gstack-amf-\u011f\u00fc"),
        ("extended_amf_name_visible", ies.Extended_AMFName, "aMFNameVisibleString", "gstack-amf"),
    )
    for name, asn1_type, field, value in names:
        out.add(name, asn1_type, "aper", {field: value})


# --- Later release -------------------------------------------------------------------------------

def later_release(out, rrc, ngap):
    pdu = ngap.NGAP_PDU_Descriptions.NGAP_PDU
    # With two bands the Rel-18 extension starts inside the last octet that this release reads,
    # and its first field sets the next bit there.
    rel18 = capability("rel18")
    rel18["rf-Parameters"]["supportedBandListNR"].append({"bandNR": 41})
    rel18["nonCriticalExtension"] = capability_chain({
        "airToGroundNetwork-r18": "supported",
        "nonCriticalExtension": {"nonCriticalExtension": {}},
    })
    container = out.add("capability_rel18", rrc.UE_NR_Capability, "uper", rel18)
    out.add("capability_information_rel18", rrc.UL_DCCH_Message, "uper",
            ul_dcch("ueCapabilityInformation", 1, {"ue-CapabilityRAT-ContainerList": [
                {"rat-Type": "nr", "ue-CapabilityRAT-Container": container},
            ]}))
    # lateNonCriticalExtension is an OCTET STRING (CONTAINING ...) with an extension at its end.
    # Each level holds only optional fields, so it is a bit map with the last bit set. V17.18.0
    # ends with UE-NR-Capability-v17i0, which this pycrate does not know: three optional fields.
    late = "".join(
        "1".zfill(len(getattr(rrc, f"UE_NR_Capability_v{release}")._cont))
        for release in LATE_RELEASES
    ) + "001"
    out.add("capability_late_extension", rrc.UE_NR_Capability, "uper",
            {**capability(), "lateNonCriticalExtension": octets(late + "1011")})
    # A CHOICE alternative that V17.18.0 does not have.
    event = ("eventH1-r18", {
        "h1-Threshold-r18": 100, "h1-Hysteresis-r18": 1, "reportOnLeave-r18": False,
        "timeToTrigger-r18": "ms40", "includeAltitudeUE-r18": False,
        "simulMultiTriggerSingleMeasReport-r18": False,
    })
    reported = {"rsrp": True, "rsrq": False, "sinr": False}
    out.add("reconfiguration_unknown_event", rrc.DL_DCCH_Message, "uper",
            ul_dcch("rrcReconfiguration", 1, {"measConfig": {"reportConfigToAddModList": [{
                "reportConfigId": 1,
                "reportConfig": ("reportConfigNR", {"reportType": ("eventTriggered", {
                    "eventId": event, "rsType": "ssb", "reportInterval": "ms240",
                    "reportAmount": "r1", "reportQuantityCell": reported, "maxReportCells": 1,
                    "includeBeamMeasurements": False,
                })}),
            }]}}))
    out.add("ran_paging_request_unknown_procedure", pdu, "aper",
            initiating(79, "ignore", "RANPagingRequest", [
                ie(10, "ignore", "AMF-UE-NGAP-ID", 1), ie(85, "ignore", "RAN-UE-NGAP-ID", 1),
            ]))
    out.add("ng_setup_response_unknown_ie", pdu, "aper", ng_setup_response(
        "gstack-amf", [ie(404, "ignore", "MobileIAB-Supported", "true")]))
    # Extensible constraints: SIZE (1..150, ...), INTEGER (0..255, ...), INTEGER (1..127, ...),
    # INTEGER (0..4000000000000, ...), BIT STRING (SIZE (16, ...)).
    out.add("ng_setup_response_long_names", pdu, "aper", ng_setup_response("a" * 151, [
        ie(274, "ignore", "Extended-AMFName", {
            "aMFNameVisibleString": "v" * 200, "aMFNameUTF8String": "\u011f" * 151,
        }),
    ]))
    transfer = out.add("setup_transfer_values_outside_root",
                       ngap.NGAP_IEs.PDUSessionResourceSetupRequestTransfer, "aper",
                       setup_transfer(4 * 10**12 + 1, 256, 128))
    out.add("context_setup_values_outside_root", pdu, "aper",
            initial_context_setup(transfer, (1, 17)))
    out.add("release_command_unknown_cause", pdu, "aper",
            initiating(41, "reject", "UEContextReleaseCommand", [
                ie(114, "reject", "UE-NGAP-IDs", ("uE-NGAP-ID-pair", {
                    "aMF-UE-NGAP-ID": 1, "rAN-UE-NGAP-ID": 1,
                })),
                ie(15, "ignore", "Cause", ("radioNetwork", "two-rx-xr-ue-not-supported")),
            ]))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--pycrate", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    sys.path.insert(0, str(args.pycrate.resolve()))
    from pycrate_asn1dir import NGAP, RRCNR  # pylint: disable=import-outside-toplevel

    rrc = RRCNR.NR_RRC_Definitions
    messages = Vectors()
    rrc_messages(messages, rrc)
    ngap_messages(messages, NGAP)
    messages.write(args.out / "messages.txt")
    later = Vectors()
    later_release(later, rrc, NGAP)
    later.write(args.out / "later_release.txt")


if __name__ == "__main__":
    main()
