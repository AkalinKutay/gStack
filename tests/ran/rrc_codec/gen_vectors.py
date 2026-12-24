#!/usr/bin/env python3
"""Encode the RRC messages of the gNB and of a UE with pycrate, an independent ASN.1 codec.

  gen_vectors.py --pycrate <pycrate checkout> --out tests/vectors/rrc

pycrate: https://github.com/pycrate-org/pycrate, commit 5c35da0587416585d537de0d0b646f1ab9a57627.
Its RRC module is Rel-18: drop_release_18() below. The vectors are committed, so neither the build
nor the tests need it.

The values are written down here from ran-protocols.md (2.5, 2.8, 2.13, 3.6, 6.1, 6.3, 6.8) and
from TS 38.331 V17.18.0, not taken from the encoder under test. tests/ran/rrc_codec/support.h has
the same cell and the same UE in the types of src/ran/api.

Output, one message per line: <name> <ASN.1 type> <octets in hex>
  downlink.txt     what the gNB must encode, octet by octet
  uplink.txt       what a UE sends
"""

import argparse
import sys
from math import ceil, log10
from pathlib import Path


class Vectors:
    def __init__(self):
        self.lines = []

    def add(self, name, asn1_type, value):
        asn1_type.set_val(value)
        encoded = asn1_type.to_uper()
        self.lines.append(f"{name} {asn1_type._name} {encoded.hex()}")
        return encoded

    def write(self, path):
        path.write_text("\n".join(self.lines) + "\n", encoding="ascii")


def drop_release_18(rrc):
    """Encode PDCP-Config as TS 38.331 V17.18.0 has it: three extension groups, not four.

    An encoder writes one bit per group that it knows, so the octets depend on the release. In
    downlink.txt only PDCP-Config has a group present and gets another one in Rel-18.
    """
    groups = rrc.PDCP_Config._ext_nest
    assert [names[0][-4:] for names in groups[1:]] == ["-r16", "-r17", "-r18"]
    del groups[3:]
    drb = rrc.RadioBearerConfig._cont["drb-ToAddModList"]._cont
    assert len(drb._cont["pdcp-Config"]._ext_nest) == 3


# --- Cell: ran-protocols.md 6.1, two columns -----------------------------------------------------

PCI = 1
CELLS = {
    20: {"n_rb": 51, "offset_to_point_a": 32, "k_ssb": 0},
    40: {"n_rb": 106, "offset_to_point_a": 86, "k_ssb": 12},
}


def sliv(start, length):
    """TS 38.214 5.1.2.1."""
    if length - 1 <= 7:
        return 14 * (length - 1) + start
    return 14 * (14 - length + 1) + (14 - 1 - start)


def bits(text):
    """BIT STRING from its bits, the first one first."""
    return int(text, 2), len(text)


def mib(cell):
    return {"message": ("mib", {
        "systemFrameNumber": (0, 6), "subCarrierSpacingCommon": "scs30or120",
        "ssb-SubcarrierOffset": cell["k_ssb"] % 16, "dmrs-TypeA-Position": "pos2",
        "pdcch-ConfigSIB1": {"controlResourceSetZero": 12, "searchSpaceZero": 0},
        "cellBarred": "notBarred", "intraFreqReselection": "allowed", "spare": (0, 1),
    })}


def common_search_space(number):
    """2.4: every slot, symbol 0, AL4 x 1, AL8 x 1, fallback DCIs, CORESET 0."""
    return {
        "searchSpaceId": number, "controlResourceSetId": 0,
        "monitoringSlotPeriodicityAndOffset": ("sl1", 0),
        "monitoringSymbolsWithinSlot": bits("10000000000000"),
        "nrofCandidates": {
            "aggregationLevel1": "n0", "aggregationLevel2": "n0", "aggregationLevel4": "n1",
            "aggregationLevel8": "n1", "aggregationLevel16": "n0",
        },
        "searchSpaceType": ("common", {"dci-Format0-0-AndFormat1-0": {}}),
    }


def sib1(cell, sib2=False, emergency=False):
    n_rb = cell["n_rb"]
    carrier = [{"offsetToCarrier": 0, "subcarrierSpacing": "kHz30", "carrierBandwidth": n_rb}]
    # RIV of the whole carrier with N = 275: L - 1 <= 137
    bwp = {"locationAndBandwidth": 275 * (n_rb - 1), "subcarrierSpacing": "kHz30"}
    # controlResourceSetZero and searchSpaceZero: absent in system information, only in the MIB
    # (PDCCH-ConfigCommon, Cond InitialBWP-Only)
    pdcch = {
        "commonSearchSpaceList": [common_search_space(1)], "searchSpaceSIB1": 0,
        "pagingSearchSpace": 0, "ra-SearchSpace": 1,
    }
    if sib2:
        pdcch["searchSpaceOtherSystemInformation"] = 1
    message = {
        "cellSelectionInfo": {"q-RxLevMin": -65},
        "cellAccessRelatedInfo": {"plmn-IdentityInfoList": [{
            "plmn-IdentityList": [{"mcc": [0, 0, 1], "mnc": [0, 1]}],
            "trackingAreaCode": (1, 24),
            # gNB id 1 in 22 bits, cell 1 in 14 bits
            "cellIdentity": bits(format(1, "022b") + format(1, "014b")),
            "cellReservedForOperatorUse": "notReserved",
        }]},
        "servingCellConfigCommon": {
            "downlinkConfigCommon": {
                "frequencyInfoDL": {
                    "frequencyBandList": [{"freqBandIndicatorNR": 78}],
                    "offsetToPointA": cell["offset_to_point_a"],
                    "scs-SpecificCarrierList": carrier,
                },
                "initialDownlinkBWP": {
                    "genericParameters": bwp,
                    "pdcch-ConfigCommon": ("setup", pdcch),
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
                "frequencyInfoUL": {"scs-SpecificCarrierList": carrier},
                "initialUplinkBWP": {
                    "genericParameters": bwp,
                    "rach-ConfigCommon": ("setup", {
                        "rach-ConfigGeneric": {
                            "prach-ConfigurationIndex": 100, "msg1-FDM": "one",
                            "msg1-FrequencyStart": 4, "zeroCorrelationZoneConfig": 14,
                            "preambleReceivedTargetPower": -104, "preambleTransMax": "n10",
                            "powerRampingStep": "dB4", "ra-ResponseWindow": "sl20",
                        },
                        "ssb-perRACH-OccasionAndCB-PreamblesPerSSB": ("one", "n64"),
                        "ra-ContentionResolutionTimer": "sf64",
                        "prach-RootSequenceIndex": ("l139", 1),
                        "msg1-SubcarrierSpacing": "kHz30",
                        "restrictedSetConfig": "unrestrictedSet",
                    }),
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
            "ssb-PositionsInBurst": {"inOneGroup": bits("10000000")},
            "ssb-PeriodicityServingCell": "ms20",
            "tdd-UL-DL-ConfigurationCommon": {
                "referenceSubcarrierSpacing": "kHz30",
                "pattern1": {
                    "dl-UL-TransmissionPeriodicity": "ms5", "nrofDownlinkSlots": 7,
                    "nrofDownlinkSymbols": 6, "nrofUplinkSlots": 2, "nrofUplinkSymbols": 4,
                },
            },
            # 0 dBm in 12 N_RB subcarriers of equal power
            "ss-PBCH-BlockPower": round(0 - 10 * log10(12 * n_rb)),
        },
        "ue-TimersAndConstants": {
            "t300": "ms1000", "t301": "ms1000", "t310": "ms1000", "n310": "n10",
            "t311": "ms3000", "n311": "n1", "t319": "ms1000",
        },
    }
    if sib2:
        message["si-SchedulingInfo"] = {
            "schedulingInfoList": [{
                "si-BroadcastStatus": "broadcasting", "si-Periodicity": "rf32",
                "sib-MappingInfo": [{"type": "sibType2", "valueTag": 0}],
            }],
            "si-WindowLength": "s20",
        }
    if emergency:
        message["ims-EmergencySupport"] = "true"
    return {"message": ("c1", ("systemInformationBlockType1", message))}


def sib2_message():
    return {"message": ("c1", ("systemInformation", {"criticalExtensions": ("systemInformation", {
        "sib-TypeAndInfo": [("sib2", {
            "cellReselectionInfoCommon": {"q-Hyst": "dB4"},
            "cellReselectionServingFreqInfo": {
                "s-NonIntraSearchP": 0, "threshServingLowP": 0, "cellReselectionPriority": 7,
            },
            "intraFreqCellReselectionInfo": {
                "q-RxLevMin": -65, "s-IntraSearchP": 0, "t-ReselectionNR": 1,
                "smtc": {"periodicityAndOffset": ("sf20", 0), "duration": "sf5"},
                "ssb-ToMeasure": ("mediumBitmap", bits("10000000")),
                "deriveSSB-IndexFromCell": True,
            },
        })],
    })}))}


# --- CSI-RS: phy.md 2.4 and TS 38.214 5.1.6.1.1 --------------------------------------------------

def csi_rs_mapping(cell, allocation, ports, symbol, cdm, density):
    return {
        "frequencyDomainAllocation": allocation, "nrofPorts": ports,
        "firstOFDMSymbolInTimeDomain": symbol, "cdm-Type": cdm, "density": (density, 0),
        # the whole BWP, rounded up to a multiple of 4
        "freqBand": {"startingRB": 0, "nrofRBs": 4 * ceil(cell["n_rb"] / 4)},
    }


ZERO_POWER_PLACE = {"symbol": 12, "slot": ("slots40", 11)}  # subcarriers 4-7


def csi_meas_config(cell, report):
    resources = [
        {
            "nzp-CSI-RS-ResourceId": number,
            "resourceMapping": csi_rs_mapping(cell, ("row1", bits("0001")), "p1", symbol, "noCDM",
                                              "three"),
            "powerControlOffset": 0, "powerControlOffsetSS": "db0", "scramblingID": PCI,
            "periodicityAndOffset": ("slots40", slot), "qcl-InfoPeriodicCSI-RS": 0,
        }
        for number, (slot, symbol) in enumerate([(11, 4), (11, 8), (12, 4), (12, 8)])
    ] + [{
        "nzp-CSI-RS-ResourceId": 4,
        "resourceMapping": csi_rs_mapping(cell, ("row2", bits("000000000001")), "p1", 12, "noCDM",
                                          "one"),
        "powerControlOffset": 0, "powerControlOffsetSS": "db0", "scramblingID": PCI,
        "periodicityAndOffset": ("slots40", 11), "qcl-InfoPeriodicCSI-RS": 1,
    }]

    def resource_config(number, sets):
        return {"csi-ResourceConfigId": number, "csi-RS-ResourceSetList": sets, "bwp-Id": 0,
                "resourceType": "periodic"}

    return {
        "nzp-CSI-RS-ResourceToAddModList": resources,
        "nzp-CSI-RS-ResourceSetToAddModList": [
            {"nzp-CSI-ResourceSetId": 0, "nzp-CSI-RS-Resources": [4]},
            {"nzp-CSI-ResourceSetId": 1, "nzp-CSI-RS-Resources": [0, 1, 2, 3],
             "trs-Info": "true"},
        ],
        "csi-IM-ResourceToAddModList": [{
            "csi-IM-ResourceId": 0,
            "csi-IM-ResourceElementPattern": ("pattern1", {
                "subcarrierLocation-p1": "s4", "symbolLocation-p1": ZERO_POWER_PLACE["symbol"],
            }),
            "freqBand": {"startingRB": 0, "nrofRBs": 4 * ceil(cell["n_rb"] / 4)},
            "periodicityAndOffset": ZERO_POWER_PLACE["slot"],
        }],
        "csi-IM-ResourceSetToAddModList": [
            {"csi-IM-ResourceSetId": 0, "csi-IM-Resources": [0]},
        ],
        "csi-ResourceConfigToAddModList": [
            resource_config(0, ("nzp-CSI-RS-SSB", {"nzp-CSI-RS-ResourceSetList": [0]})),
            resource_config(2, ("nzp-CSI-RS-SSB", {"nzp-CSI-RS-ResourceSetList": [1]})),
            resource_config(1, ("csi-IM-ResourceSetList", [0])),
        ],
        "csi-ReportConfigToAddModList": [report],
    }


def csi_report(cell, table):
    # TS 38.214 Table 5.2.1.4-2, the larger size: 8 for 24-72 PRBs, 16 for 73-144
    n_subbands = ceil(cell["n_rb"] / (8 if cell["n_rb"] <= 72 else 16))
    return {
        "reportConfigId": 0, "resourcesForChannelMeasurement": 0,
        "csi-IM-ResourcesForInterference": 1,
        "reportConfigType": ("periodic", {
            "reportSlotConfig": ("slots40", UE["csi_offset"]),
            "pucch-CSI-ResourceList": [{"uplinkBandwidthPartId": 0, "pucch-Resource": 4}],
        }),
        "reportQuantity": ("cri-RI-PMI-CQI", 0),
        "reportFreqConfiguration": {
            "cqi-FormatIndicator": "widebandCQI", "pmi-FormatIndicator": "widebandPMI",
            "csi-ReportingBand": (f"subbands{n_subbands}", bits("1" * n_subbands)),
        },
        "timeRestrictionForChannelMeasurements": "notConfigured",
        "timeRestrictionForInterferenceMeasurements": "notConfigured",
        "groupBasedBeamReporting": ("disabled", {}),
        "cqi-Table": table, "subbandSize": "value2",
    }


# --- UE: PUCCH index 13 of ran-protocols.md 2.13 -------------------------------------------------

G, Q = 13 % 6, 13 // 6  # 1, 2
UE = {
    "symbol": 2 * G, "sr_shift": 4 * (Q // 2), "sr_offset": 8 + Q % 2,
    "csi_offset": [8, 9, 18, 19, 28, 29, 38, 39][Q],
}


def pucch_resources(cell):
    last = cell["n_rb"] - 1

    def resource(number, first, second, pucch_format):
        return {"pucch-ResourceId": number, "startingPRB": first,
                "intraSlotFrequencyHopping": "enabled", "secondHopPRB": second,
                "format": pucch_format}

    def format0(shift):
        return ("format0", {"initialCyclicShift": shift, "nrofSymbols": 2,
                            "startingSymbolIndex": UE["symbol"]})

    format2 = ("format2", {"nrofPRBs": 2, "nrofSymbols": 2, "startingSymbolIndex": UE["symbol"]})
    return [
        resource(0, 0, last, format0(UE["sr_shift"])), resource(1, last, 0, format0(0)),
        resource(2, 1, last - 1, format0(0)), resource(3, last - 1, 1, format0(0)),
        resource(4, 2, last - 3, format2), resource(5, last - 3, 2, format2),
    ]


SR_RESOURCE = {"schedulingRequestResourceId": 1, "schedulingRequestID": 0,
               "periodicityAndOffset": ("sl10", UE["sr_offset"]), "resource": 0}


def pdsch_config(cell, table, new=True):
    config = {
        "dataScramblingIdentityPDSCH": 13,
        "dmrs-DownlinkForPDSCH-MappingTypeA": ("setup", {
            "dmrs-AdditionalPosition": "pos1", "scramblingID0": 12,
        }),
        "resourceAllocation": "resourceAllocationType1", "rbg-Size": "config1",
        "prb-BundlingType": ("staticBundling", {"bundleSize": "wideband"}),
    }
    if table != "qam64":
        config["mcs-Table"] = table
    if new:
        config["tci-StatesToAddModList"] = [
            {"tci-StateId": 0, "qcl-Type1": {"referenceSignal": ("ssb", 0), "qcl-Type": "typeC"}},
            {"tci-StateId": 1, "qcl-Type1": {"bwp-Id": 0, "referenceSignal": ("csi-rs", 0),
                                             "qcl-Type": "typeA"}},
        ]
        config["zp-CSI-RS-ResourceToAddModList"] = [{
            "zp-CSI-RS-ResourceId": 0,
            "resourceMapping": csi_rs_mapping(cell, ("row4", bits("010")), "p4",
                                              ZERO_POWER_PLACE["symbol"], "fd-CDM2", "one"),
            "periodicityAndOffset": ZERO_POWER_PLACE["slot"],
        }]
        config["p-ZP-CSI-RS-ResourceSet"] = ("setup", {
            "zp-CSI-RS-ResourceSetId": 0, "zp-CSI-RS-ResourceIdList": [0],
        })
    return config


SRS_RESOURCE = {
    "srs-ResourceId": 0, "nrofSRS-Ports": "port1",
    "transmissionComb": ("n2", {"combOffset-n2": 1, "cyclicShift-n2": 3}),
    # the last symbol of the slot
    "resourceMapping": {"startPosition": 0, "nrofSymbols": "n1", "repetitionFactor": "n1"},
    "freqDomainPosition": 0, "freqDomainShift": 0, "groupOrSequenceHopping": "neither",
    "resourceType": ("periodic", {"periodicityAndOffset-p": ("sl40", 17)}), "sequenceId": 16,
}


def srs_resource(cell):
    # c-SRS: 48 PRBs or 104 PRBs without hopping
    c_srs = 13 if cell["n_rb"] == 51 else 25
    return {**SRS_RESOURCE, "freqHopping": {"c-SRS": c_srs, "b-SRS": 0, "b-hop": 0}}


def serving_cell(cell, table="qam64", cqi_table="table1"):
    """The dedicated configuration of a UE that has none."""
    # all whole groups of 6 RBs of the carrier
    n_groups = cell["n_rb"] // 6
    return {
        "initialDownlinkBWP": {
            "pdcch-Config": ("setup", {
                "controlResourceSetToAddModList": [{
                    "controlResourceSetId": 1,
                    "frequencyDomainResources": bits(("1" * n_groups).ljust(45, "0")),
                    "duration": 1, "cce-REG-MappingType": ("nonInterleaved", 0),
                    "precoderGranularity": "sameAsREG-bundle",
                    "tci-StatesPDCCH-ToAddList": [1], "pdcch-DMRS-ScramblingID": 11,
                }],
                "searchSpacesToAddModList": [
                    {
                        "searchSpaceId": 2, "controlResourceSetId": 1,
                        "monitoringSlotPeriodicityAndOffset": ("sl1", 0),
                        "monitoringSymbolsWithinSlot": bits("10000000000000"),
                        "nrofCandidates": {
                            "aggregationLevel1": "n0", "aggregationLevel2": "n2",
                            "aggregationLevel4": "n2", "aggregationLevel8": "n1",
                            "aggregationLevel16": "n0",
                        },
                        "searchSpaceType": ("ue-Specific", {"dci-Formats": "formats0-1-And-1-1"}),
                    },
                    common_search_space(3),
                ],
            }),
            "pdsch-Config": ("setup", pdsch_config(cell, table)),
            "radioLinkMonitoringConfig": ("setup", {
                "failureDetectionResourcesToAddModList": [{
                    "radioLinkMonitoringRS-Id": 0, "purpose": "rlf",
                    "detectionResource": ("ssb-Index", 0),
                }],
            }),
        },
        "firstActiveDownlinkBWP-Id": 0,
        "uplinkConfig": {
            "initialUplinkBWP": {
                "pucch-Config": ("setup", {
                    "resourceSetToAddModList": [
                        {"pucch-ResourceSetId": 0, "resourceList": [1, 2, 3]},
                        {"pucch-ResourceSetId": 1, "resourceList": [4, 5]},
                    ],
                    "resourceToAddModList": pucch_resources(cell),
                    "format2": ("setup", {"maxCodeRate": "zeroDot25",
                                          "simultaneousHARQ-ACK-CSI": "true"}),
                    "schedulingRequestResourceToAddModList": [SR_RESOURCE],
                    "dl-DataToUL-ACK": [1, 2, 3, 4, 5, 6, 7, 8],
                    "pucch-PowerControl": {
                        "deltaF-PUCCH-f0": -1, "deltaF-PUCCH-f2": 2,
                        "p0-Set": [{"p0-PUCCH-Id": 1, "p0-PUCCH-Value": -3}],
                    },
                }),
                "pusch-Config": ("setup", {
                    "dataScramblingIdentityPUSCH": 15, "txConfig": "codebook",
                    "dmrs-UplinkForPUSCH-MappingTypeA": ("setup", {
                        "dmrs-AdditionalPosition": "pos1",
                        "transformPrecodingDisabled": {"scramblingID0": 14},
                    }),
                    "pusch-PowerControl": {
                        "p0-AlphaSets": [{"p0-PUSCH-AlphaSetId": 0, "p0": 4, "alpha": "alpha08"}],
                        "deltaMCS": "enabled",
                    },
                    "resourceAllocation": "resourceAllocationType1",
                    "codebookSubset": "nonCoherent", "maxRank": 1,
                    "uci-OnPUSCH": ("setup", {
                        "betaOffsets": ("semiStatic", {
                            "betaOffsetACK-Index1": 9, "betaOffsetACK-Index2": 7,
                            "betaOffsetACK-Index3": 5, "betaOffsetCSI-Part1-Index1": 6,
                            "betaOffsetCSI-Part1-Index2": 8,
                        }),
                        "scaling": "f0p8",
                    }),
                }),
                "srs-Config": ("setup", {
                    "srs-ResourceSetToAddModList": [{
                        "srs-ResourceSetId": 0, "srs-ResourceIdList": [0],
                        "resourceType": ("periodic", {}), "usage": "codebook", "alpha": "alpha09",
                        "p0": -98,
                    }],
                    "srs-ResourceToAddModList": [srs_resource(cell)],
                }),
            },
            "firstActiveUplinkBWP-Id": 0,
        },
        "pdsch-ServingCellConfig": ("setup", {
            "nrofHARQ-ProcessesForPDSCH": "n16", "maxMIMO-Layers": 1,
        }),
        "csi-MeasConfig": ("setup", csi_meas_config(cell, csi_report(cell, cqi_table))),
        "tag-Id": 0,
    }


MAC = {
    "schedulingRequestConfig": {"schedulingRequestToAddModList": [
        {"schedulingRequestId": 0, "sr-TransMax": "n64"},
    ]},
    "bsr-Config": {"periodicBSR-Timer": "sf10", "retxBSR-Timer": "sf80"},
    "tag-Config": {"tag-ToAddModList": [{"tag-Id": 0, "timeAlignmentTimer": "ms10240"}]},
    "phr-Config": ("setup", {
        "phr-PeriodicTimer": "sf100", "phr-ProhibitTimer": "sf20",
        "phr-Tx-PowerFactorChange": "dB3", "multiplePHR": False, "dummy": False,
        "phr-Type2OtherCell": False, "phr-ModeOtherCG": "real",
    }),
    "skipUplinkTxDynamic": False,
}
PHYSICAL = {"pdsch-HARQ-ACK-Codebook": "dynamic"}


# --- Bearers: ran-protocols.md 3.6 and 6.8.2 -----------------------------------------------------

def am_rlc(sn_field, poll_pdu, poll_byte, max_retx, status_prohibit):
    return ("am", {
        "ul-AM-RLC": {"sn-FieldLength": sn_field, "t-PollRetransmit": "ms45", "pollPDU": poll_pdu,
                      "pollByte": poll_byte, "maxRetxThreshold": max_retx},
        "dl-AM-RLC": {"sn-FieldLength": sn_field, "t-Reassembly": "ms35",
                      "t-StatusProhibit": status_prohibit},
    })


SRB_RLC = am_rlc("size12", "infinity", "infinity", "t8", "ms0")
DRB_RLC = am_rlc("size18", "p64", "kB500", "t32", "ms10")
VOICE_RLC = ("um-Bi-Directional", {
    "ul-UM-RLC": {"sn-FieldLength": "size6"},
    "dl-UM-RLC": {"sn-FieldLength": "size6", "t-Reassembly": "ms35"},
})


def channel(priority, bit_rate, bucket, group):
    return {"ul-SpecificParameters": {
        "priority": priority, "prioritisedBitRate": bit_rate, "bucketSizeDuration": bucket,
        "logicalChannelGroup": group, "schedulingRequestID": 0, "logicalChannelSR-Mask": False,
        "logicalChannelSR-DelayTimerApplied": False,
    }}


SRB1_CHANNEL = channel(1, "infinity", "ms5", 0)


def bearer(lcid, served, rlc, mac):
    return {"logicalChannelIdentity": lcid, "servedRadioBearer": served, "rlc-Config": rlc,
            "mac-LogicalChannelConfig": mac}


def kept(lcid, **fields):
    return {"logicalChannelIdentity": lcid, "reestablishRLC": "true", **fields}


def sdap(session, default, header_ul, **flows):
    return ("sdap-Config", {
        "pdu-Session": session, "sdap-HeaderDL": "absent",
        "sdap-HeaderUL": "present" if header_ul else "absent", "defaultDRB": default,
        **{name.replace("_", "-"): value for name, value in flows.items()},
    })


SECURITY = {
    "securityAlgorithmConfig": {"cipheringAlgorithm": "nea2", "integrityProtAlgorithm": "nia2"},
    "keyToUse": "master",
}
DATA_DRB = {  # 5QI 9 of session 1
    "cnAssociation": sdap(1, True, True, **{"mappedQoS-FlowsToAdd": [9]}), "drb-Identity": 1,
    "pdcp-Config": {
        "drb": {"discardTimer": "ms150", "pdcp-SN-SizeUL": "len18bits",
                "pdcp-SN-SizeDL": "len18bits", "headerCompression": ("notUsed", 0),
                "statusReportRequired": "true"},
        "t-Reordering": "ms80",
    },
}
VOICE_DRB = {  # 5QI 1, flow 2 of session 2, next to its default DRB; protected, not ciphered
    "cnAssociation": sdap(2, False, False, **{"mappedQoS-FlowsToAdd": [2]}), "drb-Identity": 3,
    "pdcp-Config": {
        "drb": {
            "discardTimer": "ms75", "pdcp-SN-SizeUL": "len12bits", "pdcp-SN-SizeDL": "len12bits",
            "headerCompression": ("rohc", {
                "maxCID": 7,
                "profiles": {f"profile0x{number}": number in ("0001", "0002") for number in (
                    "0001", "0002", "0003", "0004", "0006", "0101", "0102", "0103", "0104")},
            }),
            "integrityProtection": "enabled",
        },
        "t-Reordering": "ms40", "cipheringDisabled": "true",
    },
}
DRX = {  # 2.11
    "drx-onDurationTimer": ("milliSeconds", "ms10"), "drx-InactivityTimer": "ms10",
    "drx-HARQ-RTT-TimerDL": 56, "drx-HARQ-RTT-TimerUL": 56, "drx-RetransmissionTimerDL": "sl16",
    "drx-RetransmissionTimerUL": "sl16", "drx-LongCycleStartOffset": ("ms40", 3),
    "drx-SlotOffset": 0,
}


def ul_resources(cell, cqi_table):
    """What the UE releases without the timing alignment, TS 38.331 5.3.12."""
    return {
        "pucch-Config": ("setup", {"schedulingRequestResourceToAddModList": [SR_RESOURCE]}),
        "srs-Config": ("setup", {"srs-ResourceToAddModList": [srs_resource(cell)]}),
    }, ("setup", {"csi-ReportConfigToAddModList": [csi_report(cell, cqi_table)]})


# --- Downlink messages ---------------------------------------------------------------------------

def dl_dcch(name, transaction, ies, extension=None):
    return {"message": ("c1", (name, {
        "rrc-TransactionIdentifier": transaction, "criticalExtensions": (extension or name, ies),
    }))}


def downlink(out, rrc):
    def cell_group(value):
        rrc.CellGroupConfig.set_val({"cellGroupId": 0, **value})
        return rrc.CellGroupConfig.to_uper()

    def reconfiguration(name, transaction, bearers=None, group=None, **v1530):
        ies = {}
        if bearers is not None:
            ies["radioBearerConfig"] = bearers
        if group is not None:
            v1530["masterCellGroup"] = cell_group(group)
        if v1530:
            ies["nonCriticalExtension"] = {key.replace("_", "-"): value
                                           for key, value in v1530.items()}
        out.add(name, rrc.DL_DCCH_Message, dl_dcch("rrcReconfiguration", transaction, ies))

    for width, cell in CELLS.items():
        out.add(f"mib_{width}mhz", rrc.BCCH_BCH_Message, mib(cell))
        out.add(f"sib1_{width}mhz", rrc.BCCH_DL_SCH_Message, sib1(cell))
        out.add(f"rrc_setup_{width}mhz", rrc.DL_CCCH_Message, {"message": ("c1", ("rrcSetup", {
            "rrc-TransactionIdentifier": 0, "criticalExtensions": ("rrcSetup", {
                "radioBearerConfig": {"srb-ToAddModList": [{"srb-Identity": 1}]},
                "masterCellGroup": cell_group({
                    "rlc-BearerToAddModList": [
                        bearer(1, ("srb-Identity", 1), SRB_RLC, SRB1_CHANNEL)],
                    "mac-CellGroupConfig": MAC, "physicalCellGroupConfig": PHYSICAL,
                    "spCellConfig": {"spCellConfigDedicated": serving_cell(cell)},
                }),
            }),
        }))})
    out.add("sib1_with_sib2", rrc.BCCH_DL_SCH_Message, sib1(CELLS[20], sib2=True, emergency=True))
    out.add("si_sib2", rrc.BCCH_DL_SCH_Message, sib2_message())
    # AMF set 1, pointer 0, 5G-TMSI 0x12345678; set 1023, pointer 63, 5G-TMSI 0xFFFFFFFE
    out.add("paging", rrc.PCCH_Message, {"message": ("c1", ("paging", {"pagingRecordList": [
        {"ue-Identity": ("ng-5G-S-TMSI", (0x004012345678, 48))},
        {"ue-Identity": ("ng-5G-S-TMSI", (0xFFFFFFFFFFFE, 48))},
    ]}))})

    def reject(ies):
        return {"message": ("c1", ("rrcReject", {"criticalExtensions": ("rrcReject", ies)}))}
    out.add("rrc_reject", rrc.DL_CCCH_Message, reject({"waitTime": 16}))

    out.add("security_mode_command", rrc.DL_DCCH_Message, dl_dcch("securityModeCommand", 1, {
        "securityConfigSMC": {"securityAlgorithmConfig": SECURITY["securityAlgorithmConfig"]},
    }))
    rrc.UE_CapabilityRequestFilterNR.set_val({
        "frequencyBandListFilter": [("bandInformationNR", {"bandNR": 78})]})
    rrc.UECapabilityEnquiry_v1560_IEs.set_val({
        "nonCriticalExtension": {"rrc-SegAllowed-r16": "enabled"}})
    out.add("ue_capability_enquiry", rrc.DL_DCCH_Message, dl_dcch("ueCapabilityEnquiry", 2, {
        "ue-CapabilityRAT-RequestList": [{
            "rat-Type": "nr",
            "capabilityRequestFilter": rrc.UE_CapabilityRequestFilterNR.to_uper(),
        }],
        "ue-CapabilityEnquiryExt": rrc.UECapabilityEnquiry_v1560_IEs.to_uper(),
    }))
    out.add("dl_information_transfer", rrc.DL_DCCH_Message, dl_dcch(
        "dlInformationTransfer", 3, {"dedicatedNAS-Message": bytes(range(40))}))
    out.add("rrc_reestablishment", rrc.DL_DCCH_Message, dl_dcch(
        "rrcReestablishment", 2, {"nextHopChainingCount": 0}))
    out.add("rrc_release", rrc.DL_DCCH_Message, dl_dcch("rrcRelease", 1, {}))

    cell = CELLS[20]
    # Step 20 of 6.3: SRB2, the default DRB of session 1, 256QAM in both directions, NAS
    pusch = serving_cell(cell)["uplinkConfig"]["initialUplinkBWP"]["pusch-Config"][1]
    reconfiguration(
        "reconfiguration_default_drb", 3,
        {"srb-ToAddModList": [{"srb-Identity": 2}], "drb-ToAddModList": [DATA_DRB],
         "securityConfig": SECURITY},
        {
            "rlc-BearerToAddModList": [
                bearer(2, ("srb-Identity", 2), SRB_RLC, channel(3, "infinity", "ms5", 0)),
                bearer(4, ("drb-Identity", 1), DRB_RLC, channel(12, "kBps8", "ms100", 4)),
            ],
            "spCellConfig": {"spCellConfigDedicated": {
                "initialDownlinkBWP": {
                    "pdsch-Config": ("setup", pdsch_config(cell, "qam256", new=False))},
                "uplinkConfig": {"initialUplinkBWP": {
                    "pusch-Config": ("setup", {**pusch, "mcs-Table": "qam256"})}},
                "csi-MeasConfig": ("setup", {
                    "csi-ReportConfigToAddModList": [csi_report(cell, "table2")]}),
                "tag-Id": 0,
            }},
        },
        dedicatedNAS_MessageList=[bytes(range(64, 104)), b"\x7e\x00"])
    # A call: the DRB of 5QI 1 and DRX. The session has its default DRB 2 already.
    reconfiguration(
        "reconfiguration_voice_drb", 0,
        {"drb-ToAddModList": [VOICE_DRB], "securityConfig": SECURITY},
        {
            "rlc-BearerToAddModList": [
                bearer(6, ("drb-Identity", 3), VOICE_RLC, channel(5, "kBps8", "ms100", 2))],
            "mac-CellGroupConfig": {"drx-Config": ("setup", DRX), "skipUplinkTxDynamic": False},
        },
        dedicatedNAS_MessageList=[bytes(range(16))])
    reconfiguration(
        "reconfiguration_voice_end", 1, {"drb-ToReleaseList": [3]},
        {
            "rlc-BearerToReleaseList": [6],
            "mac-CellGroupConfig": {"drx-Config": ("release", 0), "skipUplinkTxDynamic": False},
        })
    # 6.8.6: every bearer again with the new keys, a new C-RNTI, T304
    bwp, csi = ul_resources(cell, "table2")
    reconfiguration(
        "reconfiguration_key_refresh", 2,
        {
            "srb-ToAddModList": [{"srb-Identity": srb, "reestablishPDCP": "true"}
                                 for srb in (1, 2)],
            "drb-ToAddModList": [{"drb-Identity": 1, "reestablishPDCP": "true"}],
        },
        {
            "rlc-BearerToAddModList": [kept(1), kept(2), kept(4)],
            "spCellConfig": {
                "reconfigurationWithSync": {"newUE-Identity": 0xF001, "t304": "ms1000"},
                "spCellConfigDedicated": {
                    "firstActiveDownlinkBWP-Id": 0,
                    "uplinkConfig": {"initialUplinkBWP": bwp, "firstActiveUplinkBWP-Id": 0},
                    "csi-MeasConfig": csi, "tag-Id": 0,
                },
            },
        },
        masterKeyUpdate={"keySetChangeIndicator": True, "nextHopChainingCount": 0})
    # 2.6: SR, CSI and SRS resources again
    reconfiguration(
        "reconfiguration_ul_resources", 3, None,
        {"spCellConfig": {"spCellConfigDedicated": {
            "uplinkConfig": {"initialUplinkBWP": bwp}, "csi-MeasConfig": csi, "tag-Id": 0,
        }}})
    # 6.5, step 7. SRB1 runs with the default configuration, which has no SR configuration.
    full = serving_cell(cell, "qam256", "table2")
    full["uplinkConfig"]["initialUplinkBWP"]["pusch-Config"][1]["mcs-Table"] = "qam256"
    reconfiguration(
        "reconfiguration_after_reestablishment", 0,
        {
            "srb-ToAddModList": [{"srb-Identity": 2, "reestablishPDCP": "true"}],
            "drb-ToAddModList": [{"drb-Identity": 1, "reestablishPDCP": "true"}],
        },
        {
            "rlc-BearerToAddModList": [
                {"logicalChannelIdentity": 1, "mac-LogicalChannelConfig": SRB1_CHANNEL},
                kept(2), kept(4),
            ],
            "mac-CellGroupConfig": MAC, "physicalCellGroupConfig": PHYSICAL,
            "spCellConfig": {"spCellConfigDedicated": full},
        })
    # Session 1 gets a second DRB for flow 7 that was in the default DRB, which also loses flow 8
    # and takes a longer discardTimer.
    reconfiguration(
        "reconfiguration_flows", 1,
        {
            "drb-ToAddModList": [
                {
                    "cnAssociation": sdap(1, True, True, **{"mappedQoS-FlowsToRelease": [8]}),
                    "drb-Identity": 1,
                    "pdcp-Config": {
                        "drb": {"discardTimer": "ms300", "headerCompression": ("notUsed", 0),
                                "statusReportRequired": "true"},
                        "t-Reordering": "ms80",
                    },
                },
                {**DATA_DRB, "drb-Identity": 4,
                 "cnAssociation": sdap(1, False, True, **{"mappedQoS-FlowsToAdd": [7, 10]})},
            ],
            "securityConfig": SECURITY,
        },
        {"rlc-BearerToAddModList": [
            bearer(7, ("drb-Identity", 4), DRB_RLC, channel(13, "kBps0", "ms100", 4))]})


# --- Uplink messages -----------------------------------------------------------------------------

def ul_ccch(name, ies):
    return {"message": ("c1", (name, {name: ies}))}


def capability(band_layers, **more):
    """A UE-NR-Capability with one single-carrier combination per band."""
    features = {
        "featureSetsDownlink": [{"featureSetListPerDownlinkCC": [i + 1]}
                                for i in range(len(band_layers))],
        "featureSetsDownlinkPerCC": [
            {"supportedSubcarrierSpacingDL": "kHz30", "supportedBandwidthDL": ("fr1", "mhz40"),
             **({"maxNumberMIMO-LayersPDSCH": layers} if layers else {})}
            for _, layers in band_layers],
        "featureSetsUplink": [{"featureSetListPerUplinkCC": [1]}],
        "featureSetsUplinkPerCC": [
            {"supportedSubcarrierSpacingUL": "kHz30", "supportedBandwidthUL": ("fr1", "mhz40")}],
    }
    return {
        "accessStratumRelease": "rel17",
        "pdcp-Parameters": {
            "supportedROHC-Profiles": {f"profile0x{number}": number in ("0000", "0001", "0002")
                                       for number in ("0000", "0001", "0002", "0003", "0004",
                                                      "0006", "0101", "0102", "0103", "0104")},
            "maxNumberROHC-ContextSessions": "cs16", "shortSN": "supported",
        },
        "rlc-Parameters": {"am-WithShortSN": "supported", "um-WithShortSN": "supported",
                           "um-WithLongSN": "supported"},
        "mac-Parameters": {
            "mac-ParametersCommon": {"recommendedBitRate": "supported"},
            "mac-ParametersXDD-Diff": {"longDRX-Cycle": "supported"},
        },
        "phy-Parameters": {"phy-ParametersFR1": {"pdsch-256QAM-FR1": "supported"}},
        "rf-Parameters": {
            "supportedBandListNR": [
                {"bandNR": band, **({"pusch-256QAM": "supported"} if band == 78 else {})}
                for band, _ in band_layers],
            "supportedBandCombinationList": [
                {"bandList": [("nr", {"bandNR": band, "ca-BandwidthClassDL-NR": "a",
                                      "ca-BandwidthClassUL-NR": "a"})],
                 "featureSetCombination": i}
                for i, (band, _) in enumerate(band_layers)],
        },
        "featureSets": features,
        "featureSetCombinations": [
            [[("nr", {"downlinkSetNR": i + 1, "uplinkSetNR": 1})]]
            for i in range(len(band_layers))],
        **more,
    }


VOICE = {"ims-ParametersFRX-Diff": {"voiceOverNR": "supported"}}


def uplink(out, rrc, inter_node):
    # The low 39 bits of the 5G-S-TMSI 0x5A85DEADBEEF: AMF set 362, pointer 5
    tmsi = 362 << 38 | 5 << 32 | 0xDEADBEEF
    out.add("setup_request_tmsi", rrc.UL_CCCH_Message, ul_ccch("rrcSetupRequest", {
        "ue-Identity": ("ng-5G-S-TMSI-Part1", (tmsi % 2**39, 39)),
        "establishmentCause": "mo-VoiceCall", "spare": (0, 1),
    }))
    out.add("setup_request_random", rrc.UL_CCCH_Message, ul_ccch("rrcSetupRequest", {
        "ue-Identity": ("randomValue", (0x7123456789, 39)),
        "establishmentCause": "mcs-PriorityAccess", "spare": (0, 1),
    }))
    out.add("setup_request_spare_cause", rrc.UL_CCCH_Message, ul_ccch("rrcSetupRequest", {
        "ue-Identity": ("randomValue", (1, 39)), "establishmentCause": "spare6", "spare": (0, 1),
    }))
    for cause in ("reconfigurationFailure", "handoverFailure", "otherFailure", "spare1"):
        out.add(f"reestablishment_request_{cause}", rrc.UL_CCCH_Message,
                ul_ccch("rrcReestablishmentRequest", {
                    "ue-Identity": {"c-RNTI": 0x4601, "physCellId": 1007,
                                    "shortMAC-I": (0xBEEF, 16)},
                    "reestablishmentCause": cause, "spare": (0, 1),
                }))
    for cause in ("mt-Access", "rna-Update", "mps-PriorityAccess", "spare1"):
        out.add(f"resume_request_{cause}", rrc.UL_CCCH_Message, ul_ccch("rrcResumeRequest", {
            "resumeIdentity": (5, 24), "resumeMAC-I": (6, 16), "resumeCause": cause,
            "spare": (0, 1),
        }))
    ies = {"requested-SI-List": (1, 32), "spare": (0, 12)}
    out.add("system_info_request", rrc.UL_CCCH_Message, {"message": ("c1", (
        "rrcSystemInfoRequest", {"criticalExtensions": ("rrcSystemInfoRequest", ies)}))})

    def ul_dcch(name, message, transaction, ies, extension=None):
        out.add(name, rrc.UL_DCCH_Message, dl_dcch(message, transaction, ies, extension))
    nas = bytes(range(30))
    # First registration
    ul_dcch("setup_complete_minimal", "rrcSetupComplete", 1, {
        "selectedPLMN-Identity": 1, "dedicatedNAS-Message": nas})
    # AMF region 0xAB, set 362, pointer 5
    ul_dcch("setup_complete_part2", "rrcSetupComplete", 2, {
        "selectedPLMN-Identity": 1,
        "registeredAMF": {"amf-Identifier": (0xAB << 16 | 362 << 6 | 5, 24)},
        "guami-Type": "native", "s-NSSAI-List": [("sst", (1, 8)), ("sst-SD", (0x02ABCDEF, 32))],
        "dedicatedNAS-Message": nas, "ng-5G-S-TMSI-Value": ("ng-5G-S-TMSI-Part2", (tmsi >> 39, 9)),
    })
    ul_dcch("setup_complete_foreign_amf", "rrcSetupComplete", 3, {
        "selectedPLMN-Identity": 2,
        "registeredAMF": {"plmn-Identity": {"mcc": [3, 1, 0], "mnc": [0, 1, 2]},
                          "amf-Identifier": (0xFFFFFF, 24)},
        "guami-Type": "mapped", "dedicatedNAS-Message": nas,
        "ng-5G-S-TMSI-Value": ("ng-5G-S-TMSI", (tmsi, 48)),
    })
    ul_dcch("setup_complete_future", "rrcSetupComplete", 3, {}, "criticalExtensionsFuture")
    for transaction, message in enumerate((
            "rrcReconfigurationComplete", "rrcReestablishmentComplete", "securityModeComplete",
            "securityModeFailure")):
        ul_dcch(message, message, transaction, {})
    # With an extension of a later release that this gNB does not ask for
    ul_dcch("reconfiguration_complete_extended", "rrcReconfigurationComplete", 3, {
        "nonCriticalExtension": {"uplinkTxDirectCurrentList": [{
            "servCellIndex": 0, "uplinkDirectCurrentBWP": [{
                "bwp-Id": 0, "shift7dot5kHz": False, "txDirectCurrentLocation": 1000}],
        }]},
    }, "rrcReconfigurationComplete")

    def without_transaction(name, message, ies):
        out.add(name, rrc.UL_DCCH_Message, {"message": ("c1", (message, {
            "criticalExtensions": (message, ies)}))})
    without_transaction("ul_information_transfer", "ulInformationTransfer",
                        {"dedicatedNAS-Message": nas})
    without_transaction("ul_information_transfer_empty", "ulInformationTransfer", {})
    without_transaction("measurement_report", "measurementReport", {"measResults": {
        "measId": 1, "measResultServingMOList": [{
            "servCellId": 0, "measResultServingCell": {"measResult": {"cellResults": {}}}}],
    }})
    ul_dcch("counter_check_response", "counterCheckResponse", 2, {"drb-CountInfoList": [
        {"drb-Identity": 1, "count-Uplink": 0xFFFFFFFF, "count-Downlink": 0}]})
    out.add("message_segment", rrc.UL_DCCH_Message, {"message": ("messageClassExtension", (
        "c2", ("ulDedicatedMessageSegment-r16", {"criticalExtensions": (
            "ulDedicatedMessageSegment-r16", {
                "segmentNumber-r16": 15, "rrc-MessageSegmentContainer-r16": bytes(range(200)),
                "rrc-MessageSegmentType-r16": "lastSegment",
            })})))})

    # Capabilities. 4 layers in n78, in neither the first nor the last set; 8 in another band
    ue = rrc.UE_NR_Capability
    full = out.add("capability_full", ue, capability(
        [(41, "eightLayers"), (78, "twoLayers"), (78, "fourLayers"), (78, "twoLayers")],
        nonCriticalExtension={"delayBudgetReporting": "supported", "nonCriticalExtension": {
            "ims-Parameters": VOICE}}))
    # One combination of both bands, n41 first
    combined = capability([(41, "eightLayers"), (78, "twoLayers")])
    radio = combined["rf-Parameters"]
    radio["supportedBandCombinationList"] = [{
        "bandList": [band for combination in radio["supportedBandCombinationList"]
                     for band in combination["bandList"]],
        "featureSetCombination": 0}]
    combined["featureSetCombinations"] = [
        [sets for combination in combined["featureSetCombinations"] for sets in combination]]
    out.add("capability_combined", ue, combined)
    # The same features for TDD and FR1 only
    in_modes = capability(
        [(78, None)],
        **{"tdd-Add-UE-NR-Capabilities": {
            "mac-ParametersXDD-Diff": {"longDRX-Cycle": "supported"}}},
        nonCriticalExtension={"nonCriticalExtension": {"fr1-Add-UE-NR-Capabilities-v1540": VOICE}})
    del in_modes["mac-Parameters"]
    out.add("capability_modes", ue, in_modes)
    out.add("capability_minimal", ue, {
        "accessStratumRelease": "rel15",
        "pdcp-Parameters": {
            "supportedROHC-Profiles": {f"profile0x{number}": False
                                       for number in ("0000", "0001", "0002", "0003", "0004",
                                                      "0006", "0101", "0102", "0103", "0104")},
            "maxNumberROHC-ContextSessions": "cs2",
        },
        "phy-Parameters": {}, "rf-Parameters": {"supportedBandListNR": [{"bandNR": 78}]},
    })
    # Rel-18: every extension this gNB knows, then one that it does not
    mandatory = {
        "1540": {"ims-Parameters": VOICE},
        "1700": {"measAndMobParameters-v1700": {}, "mbs-Parameters-r17": {}},
        "1740": {"redCapParameters-v1740": {}},
    }
    chain = {"airToGroundNetwork-r18": "supported"}
    for release in reversed(
            "1530 1540 1550 1560 1570 1610 1640 1650 1690 1700 1740 1750".split()):
        chain = {**mandatory.get(release, {}), "nonCriticalExtension": chain}
    later = capability([(78, "fourLayers")], nonCriticalExtension=chain)
    later["accessStratumRelease"] = "rel18"
    out.add("capability_later_release", ue, later)

    rat = [{"rat-Type": "nr", "ue-CapabilityRAT-Container": full}]
    ul_dcch("ue_capability_information", "ueCapabilityInformation", 1, {
        "ue-CapabilityRAT-ContainerList": rat})
    ul_dcch("ue_capability_information_empty", "ueCapabilityInformation", 1, {})

    # The UERadioCapability of NGAP, with the three forms of the length: 7 bits, 14 bits, fragments.
    # The contents of "fragments" are two whole ones, after which a length of 0 follows.
    containers = rrc.UE_CapabilityRAT_ContainerList
    for name, size in (("short", 20), ("medium", 5000), ("long", 40000), ("fragments", 32768 - 4)):
        containers.set_val([{"rat-Type": "nr", "ue-CapabilityRAT-Container": bytes(
            (7 * i + i // 256) % 256 for i in range(size))}])
        assert name != "fragments" or len(containers.to_uper()) == 2 * 16384
        out.add(f"radio_capability_{name}", inter_node.UERadioAccessCapabilityInformation, {
            "criticalExtensions": ("c1", ("ueRadioAccessCapabilityInformation", {
                "ue-RadioAccessCapabilityInfo": containers.to_uper()}))})


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pycrate", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    arguments = parser.parse_args()
    sys.path.insert(0, str(arguments.pycrate))
    from pycrate_asn1dir import RRCNR
    drop_release_18(RRCNR.NR_RRC_Definitions)
    for name, function, modules in (
            ("downlink.txt", downlink, [RRCNR.NR_RRC_Definitions]),
            ("uplink.txt", uplink, [RRCNR.NR_RRC_Definitions, RRCNR.NR_InterNodeDefinitions])):
        vectors = Vectors()
        function(vectors, *modules)
        vectors.write(arguments.out / name)


if __name__ == "__main__":
    main()
