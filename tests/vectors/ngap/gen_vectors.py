#!/usr/bin/env python3
"""Encode the NGAP messages for the tests of src/ran/ngap/codec with pycrate, an independent codec.

  gen_vectors.py --pycrate <pycrate checkout> [--out tests/vectors/ngap]

pycrate: https://github.com/pycrate-org/pycrate, commit
5c35da0587416585d537de0d0b646f1ab9a57627. Criticality, presence and order of the IEs come from its
NGAP module (Rel-18; what is used here did not change since Rel-17). The vectors are committed, so
neither the build nor the tests need pycrate.

Output, one message per line:
  downlink.txt     <name> <octets>  messages of the AMF; the tests know their contents
  uplink.txt       <name> <octets>  messages of the gNB; the tests build the same ones
  criticality.txt  <name> <executed> <report> <cause> <IEs> <octets>
                   what TS 38.413 V17.15.0 10 demands of the gNB for faulty messages; see expect()
"""

import argparse
import copy
import sys
from pathlib import Path

LATER_IE = 65000  # an IE ID that no release has
RAW = "_unk_004"  # pycrate's name for the contents of an unknown open type

# Class of the procedures that the AMF starts (8.1): with a failure message, with a response only,
# or without an answer. An "outcome" ends a procedure of the gNB.
DOWNLINK = [
    ("nGSetup", "SuccessfulOutcome", "outcome"),
    ("nGSetup", "UnsuccessfulOutcome", "outcome"),
    ("rANConfigurationUpdate", "SuccessfulOutcome", "outcome"),
    ("rANConfigurationUpdate", "UnsuccessfulOutcome", "outcome"),
    ("aMFConfigurationUpdate", "InitiatingMessage", "failure"),
    ("nGReset", "InitiatingMessage", "response"),
    ("nGReset", "SuccessfulOutcome", "outcome"),
    ("errorIndication", "InitiatingMessage", "error indication"),
    ("aMFStatusIndication", "InitiatingMessage", "none"),
    ("overloadStart", "InitiatingMessage", "none"),
    ("overloadStop", "InitiatingMessage", "none"),
    ("downlinkNASTransport", "InitiatingMessage", "none"),
    ("initialContextSetup", "InitiatingMessage", "failure"),
    ("uEContextRelease", "InitiatingMessage", "response"),
    ("uEContextModification", "InitiatingMessage", "failure"),
    ("pDUSessionResourceSetup", "InitiatingMessage", "response"),
    ("pDUSessionResourceRelease", "InitiatingMessage", "response"),
    ("pDUSessionResourceModify", "InitiatingMessage", "response"),
    ("paging", "InitiatingMessage", "none"),
    ("uERadioCapabilityCheck", "InitiatingMessage", "response"),
]

# Extensible types whose values outside the root the gNB can use or has no use for: quantities,
# texts, algorithms behind the first 16, and a cause, which becomes "unspecified". Everything else
# is a code that makes its IE not comprehended (10.3.2).
HARMLESS = {
    "AMFName", "BitRate", "AveragingWindow", "PacketDelayBudget", "NRencryptionAlgorithms",
    "NRintegrityProtectionAlgorithms", "EUTRAencryptionAlgorithms",
    "EUTRAintegrityProtectionAlgorithms", "CauseRadioNetwork", "CauseTransport", "CauseNas",
    "CauseProtocol", "CauseMisc", "ReflectiveQosAttribute", "AdditionalQosFlowInformation",
    "E-RAB-ID", "MaximumDataBurstVolume", "PacketLossRate", "TimerApproachForGUAMIRemoval",
}


def plmn(mcc, mnc):
    """9.3.3.5: digit 2n-1 in the low bits of octet n; a filler in front of a short MNC."""
    digits = mcc + ("f" + mnc if len(mnc) == 2 else mnc)
    return bytes(int(digits[i + 1] + digits[i], 16) for i in range(0, 6, 2))


def snssai(sst, sd=None):
    return {"sST": bytes([sst]), **({"sD": sd.to_bytes(3, "big")} if sd is not None else {})}


def slices(*items):
    return [{"s-NSSAI": item} for item in items]


def guami(number, network=plmn("001", "01")):
    return {"pLMNIdentity": network, "aMFRegionID": (0x80 + number, 8),
            "aMFSetID": (0x200 + number, 10), "aMFPointer": (0x20 + number, 6)}


def tai(tac, network=plmn("001", "01")):
    return {"pLMNIdentity": network, "tAC": tac.to_bytes(3, "big")}


def tunnel(address, teid):
    bits = 8 * len(address)
    return ("gTPTunnel", {"transportLayerAddress": (int.from_bytes(address, "big"), bits),
                          "gTP-TEID": teid.to_bytes(4, "big")})


def arp(level, preempt=False, preemptable=False):
    return {
        "priorityLevelARP": level,
        "pre-emptionCapability": ("may-trigger-pre-emption" if preempt
                                  else "shall-not-trigger-pre-emption"),
        "pre-emptionVulnerability": "pre-emptable" if preemptable else "not-pre-emptable",
    }


def gbr(guaranteed_dl, guaranteed_ul, maximum_dl, maximum_ul, **more):
    return {"maximumFlowBitRateDL": maximum_dl, "maximumFlowBitRateUL": maximum_ul,
            "guaranteedFlowBitRateDL": guaranteed_dl, "guaranteedFlowBitRateUL": guaranteed_ul,
            **more}


def flow(qfi, five_qi, priority=None, rates=None, retention=None, **more):
    descriptor = {"fiveQI": five_qi, **more}
    if priority is not None:
        descriptor["priorityLevelQos"] = priority
    parameters = {"qosCharacteristics": ("nonDynamic5QI", descriptor),
                  "allocationAndRetentionPriority": retention or arp(8)}
    if rates:
        parameters["gBR-QosInformation"] = rates
    return {"qosFlowIdentifier": qfi, "qosFlowLevelQosParameters": parameters}


def dynamic_flow(qfi, rates=None, **more):
    descriptor = {"priorityLevelQos": 25, "packetDelayBudget": 121,
                  "packetErrorRate": {"pERScalar": 3, "pERExponent": 4}, **more}
    parameters = {"qosCharacteristics": ("dynamic5QI", descriptor),
                  "allocationAndRetentionPriority": arp(1)}
    if rates:
        parameters["gBR-QosInformation"] = rates
    return {"qosFlowIdentifier": qfi, "qosFlowLevelQosParameters": parameters}


VOICE = gbr(44100, 44101, 88200, 88201, **{"notificationControl": "notification-requested"})
UPF4, UPF6 = bytes([10, 1, 2, 3]), bytes(range(0xA0, 0xB0))
SECURITY = {
    "nRencryptionAlgorithms": (0xE000, 16), "nRintegrityProtectionAlgorithms": (0x6000, 16),
    "eUTRAencryptionAlgorithms": (0x8000, 16),
    "eUTRAintegrityProtectionAlgorithms": (0x4000, 16),
}
KEY = (int.from_bytes(bytes(range(32)), "big"), 256)
PAIR = [("AMF-UE-NGAP-ID", 2**40 - 1), ("RAN-UE-NGAP-ID", 2**32 - 1)]
S_TMSI = {"aMFSetID": (0x3A5, 10), "aMFPointer": (0x2B, 6), "fiveG-TMSI": b"\xde\xad\xbe\xef"}
RELEASE = ("nas", "normal-release")
NO_RESOURCES = ("radioNetwork", "radio-resources-not-available")
REPORT = {"procedureCode": 21, "triggeringMessage": "initiating-message",
          "procedureCriticality": "reject", "iEsCriticalityDiagnostics": [
              {"iECriticality": "notify", "iE-ID": 82, "typeOfError": "not-understood"},
              {"iECriticality": "reject", "iE-ID": 102, "typeOfError": "missing"},
          ]}
LOCATION = ("userLocationInformationNR", {
    "nR-CGI": {"pLMNIdentity": plmn("001", "01"), "nRCellIdentity": (0x123456789, 36)},
    "tAI": tai(0xABCDEF, plmn("310", "410")),
})


class Ngap:
    """Messages by the names of the standard, encoded by pycrate."""

    def __init__(self, module):
        self.ies = module.NGAP_IEs
        self.contents = module.NGAP_PDU_Contents
        self.descriptions = module.NGAP_PDU_Descriptions
        constants = module.NGAP_Constants
        self.ids = {name[3:].replace("_", "-"): getattr(constants, name)._val
                    for name in dir(constants) if name.startswith("id_")}

    def procedure(self, name, kind):
        """Procedure code, criticality and message name of an elementary procedure."""
        procedure = getattr(self.descriptions, name)._val
        return (procedure["procedureCode"], procedure["criticality"],
                procedure[kind]._typeref.called[1])

    def object_set(self, message):
        name = message.replace("-", "_")
        for module, suffix in ((self.contents, "IEs"), (self.contents, "_IEs"), (self.ies, "IEs")):
            found = getattr(module, name + suffix, None)
            if found is not None:
                return list(found._val.root)
        raise KeyError(message)

    def container(self, message, ies):
        """The IEs in the order of the standard. An item is (name, value) or, with a criticality of
        its own, (name, value, criticality)."""
        objects = self.object_set(message)
        places = {row["id"]: place for place, row in enumerate(objects)}
        out = []
        for name, value, *criticality in ies:
            row = objects[places[self.ids[name]]]
            out.append({"id": row["id"],
                        "criticality": criticality[0] if criticality else row["criticality"],
                        "value": (row["Value"]._typeref.called[1], value)})
        return sorted(out, key=lambda ie: places[ie["id"]])

    def pdu(self, name, kind, container, criticality=None):
        code, own, message = self.procedure(name, kind)
        pdu = self.descriptions.NGAP_PDU
        pdu.set_val((kind[0].lower() + kind[1:], {
            "procedureCode": code, "criticality": criticality or own,
            "value": (message, {"protocolIEs": container}),
        }))
        return pdu.to_aper()

    def transfer(self, name, value):
        kind = getattr(self.ies, name)
        kind.set_val(value)
        return kind.to_aper()

    def request_transfer(self, name, ies):
        return self.transfer(name, {"protocolIEs": self.container(name, ies)})


# --- Messages of the AMF -------------------------------------------------------------------------

def setup_transfer(ngap, ies):
    return ngap.request_transfer("PDUSessionResourceSetupRequestTransfer", ies)


def modify_transfer(ngap, ies):
    return ngap.request_transfer("PDUSessionResourceModifyRequestTransfer", ies)


def ambr(prefix, downlink, uplink):
    return {f"{prefix}AggregateMaximumBitRateDL": downlink,
            f"{prefix}AggregateMaximumBitRateUL": uplink}


def data_session():
    return [
        ("PDUSessionAggregateMaximumBitRate", ambr("pDUSession", 10**9, 2 * 10**8)),
        ("UL-NGU-UP-TNLInformation", tunnel(UPF4, 0x01020304)),
        ("PDUSessionType", "ipv4"),
        ("SecurityIndication", {
            "integrityProtectionIndication": "preferred",
            "confidentialityProtectionIndication": "required",
            "maximumIntegrityProtectedDataRate-UL": "bitrate64kbs",
            "iE-Extensions": [{"id": 151, "criticality": "ignore", "extensionValue": (
                "MaximumIntegrityProtectedDataRate", "maximum-UE-rate")}],
        }),
        ("QosFlowSetupRequestList", [flow(1, 9)]),
    ]


def ims_session():
    return [
        ("PDUSessionAggregateMaximumBitRate", ambr("pDUSession", 10**6, 10**6)),
        ("UL-NGU-UP-TNLInformation", tunnel(UPF6, 0xFFFFFFFE)),
        ("PDUSessionType", "ipv4v6"),
        ("QosFlowSetupRequestList", [
            flow(5, 5, retention=arp(2, True)),
            flow(63, 1, 19, VOICE, arp(1, True, True), averagingWindow=1000),
            dynamic_flow(7, gbr(1, 2, 3, 4), fiveQI=130, averagingWindow=3000),
        ]),
    ]


def call_flows():
    return [
        ("QosFlowAddOrModifyRequestList", [flow(2, 1, None, VOICE), flow(3, 2, None, VOICE)]),
        ("QosFlowToReleaseList", [
            {"qosFlowIdentifier": 4, "cause": ("radioNetwork", "release-due-to-pre-emption")},
        ]),
    ]


def new_path():
    return [
        ("PDUSessionAggregateMaximumBitRate", ambr("pDUSession", 7, 8)),
        ("UL-NGU-UP-TNLModifyList", [{"uL-NGU-UP-TNLInformation": tunnel(UPF6, 9),
                                      "dL-NGU-UP-TNLInformation": tunnel(UPF4, 10)}]),
        ("SecurityIndication", {
            "integrityProtectionIndication": "not-needed",
            "confidentialityProtectionIndication": "not-needed",
        }),
    ]


def slice_extension(item):
    return [{"id": 148, "criticality": "reject", "extensionValue": ("S-NSSAI", item)}]


def setup_items(ngap, nas):
    return [
        {"pDUSessionID": 1, nas: b"\x7e\x01", "s-NSSAI": snssai(1),
         "pDUSessionResourceSetupRequestTransfer": setup_transfer(ngap, data_session())},
        {"pDUSessionID": 255, "s-NSSAI": snssai(2, 0x123456),
         "pDUSessionResourceSetupRequestTransfer": setup_transfer(ngap, ims_session())},
    ]


def modify_items(ngap):
    return [
        {"pDUSessionID": 2, "nAS-PDU": b"\x7e\x02",
         "pDUSessionResourceModifyRequestTransfer": modify_transfer(ngap, call_flows())},
        {"pDUSessionID": 3,
         "pDUSessionResourceModifyRequestTransfer": modify_transfer(ngap, new_path()),
         "iE-Extensions": slice_extension(snssai(3, 0xFFFFFF))},
    ]


def downlink_messages(ngap):
    """Every message of the AMF with all the IEs that the gNB supports."""
    release_transfer = ngap.transfer("PDUSessionResourceReleaseCommandTransfer",
                                     {"cause": ("nas", "deregister")})
    connections = [{"aMF-UE-NGAP-ID": 5, "rAN-UE-NGAP-ID": 6}, {"aMF-UE-NGAP-ID": 7},
                   {"rAN-UE-NGAP-ID": 8}, {}]
    ue_ambr = ("UEAggregateMaximumBitRate", ambr("uE", 3 * 10**9, 4 * 10**12))
    served = [{"gUAMI": guami(1), "backupAMFName": "other"},
              {"gUAMI": guami(2, plmn("310", "410"))}]
    support = [
        {"pLMNIdentity": plmn("001", "01"), "sliceSupportList": slices(snssai(1), snssai(1, 7))},
        {"pLMNIdentity": plmn("310", "410"), "sliceSupportList": slices(snssai(255, 0xFFFFFE))},
    ]
    amf = [("AMFName", "gstack-amf"), ("ServedGUAMIList", served), ("RelativeAMFCapacity", 255),
           ("PLMNSupportList", support)]
    failure = [("Cause", ("misc", "unknown-PLMN-or-SNPN")), ("TimeToWait", "v20s"),
               ("CriticalityDiagnostics", REPORT)]
    return {
        ("nGSetup", "SuccessfulOutcome"): amf + [("CriticalityDiagnostics", REPORT)],
        ("nGSetup", "UnsuccessfulOutcome"): failure,
        ("rANConfigurationUpdate", "SuccessfulOutcome"): [("CriticalityDiagnostics", REPORT)],
        ("rANConfigurationUpdate", "UnsuccessfulOutcome"): failure,
        ("aMFConfigurationUpdate", "InitiatingMessage"): amf,
        ("nGReset", "InitiatingMessage"): [
            ("Cause", ("transport", "transport-resource-unavailable")),
            ("ResetType", ("partOfNG-Interface", connections)),
        ],
        ("nGReset", "SuccessfulOutcome"): [
            ("UE-associatedLogicalNG-connectionList", connections),
            ("CriticalityDiagnostics", REPORT),
        ],
        ("errorIndication", "InitiatingMessage"): PAIR + [
            ("Cause", ("protocol", "semantic-error")), ("CriticalityDiagnostics", REPORT),
        ],
        ("aMFStatusIndication", "InitiatingMessage"): [("UnavailableGUAMIList", [
            {"gUAMI": guami(3), "timerApproachForGUAMIRemoval": "apply-timer"},
            {"gUAMI": guami(4), "backupAMFName": "other"},
        ])],
        ("overloadStart", "InitiatingMessage"): [
            ("AMFOverloadResponse", ("overloadAction", "reject-rrc-cr-signalling")),
            ("AMFTrafficLoadReductionIndication", 99),
        ],
        ("overloadStop", "InitiatingMessage"): [],
        ("downlinkNASTransport", "InitiatingMessage"): PAIR + [
            ("OldAMF", "old-amf"), ("NAS-PDU", b"\x7e\x00\x56"), ue_ambr,
            ("AllowedNSSAI", slices(snssai(1))), ("UERadioCapability", b"\x04\x05"),
            ("UECapabilityInfoRequest", "requested"),
        ],
        ("initialContextSetup", "InitiatingMessage"): PAIR + [
            ("OldAMF", "old-amf"), ue_ambr, ("GUAMI", guami(5)),
            ("PDUSessionResourceSetupListCxtReq", setup_items(ngap, "nAS-PDU")),
            ("AllowedNSSAI", slices(snssai(1), snssai(2, 0x123456))),
            ("UESecurityCapabilities", SECURITY), ("SecurityKey", KEY),
            ("UERadioCapability", b"\x01\x02\x03"), ("NAS-PDU", b"\x7e\x02\x42"),
        ],
        ("uEContextRelease", "InitiatingMessage"): [
            ("UE-NGAP-IDs", ("uE-NGAP-ID-pair", {"aMF-UE-NGAP-ID": 70000,
                                                 "rAN-UE-NGAP-ID": 300})),
            ("Cause", RELEASE),
        ],
        ("uEContextModification", "InitiatingMessage"): PAIR + [
            ("SecurityKey", KEY), ue_ambr, ("UESecurityCapabilities", SECURITY),
            ("NewAMF-UE-NGAP-ID", 2**32), ("NewGUAMI", guami(6)),
        ],
        ("pDUSessionResourceSetup", "InitiatingMessage"): PAIR + [
            ("NAS-PDU", b"\x7e\x03"),
            ("PDUSessionResourceSetupListSUReq", setup_items(ngap, "pDUSessionNAS-PDU")), ue_ambr,
        ],
        ("pDUSessionResourceRelease", "InitiatingMessage"): PAIR + [
            ("NAS-PDU", b"\x7e\x04"), ("PDUSessionResourceToReleaseListRelCmd", [
                {"pDUSessionID": session,
                 "pDUSessionResourceReleaseCommandTransfer": release_transfer}
                for session in (1, 9)
            ]),
        ],
        ("pDUSessionResourceModify", "InitiatingMessage"): PAIR + [
            ("PDUSessionResourceModifyListModReq", modify_items(ngap)),
        ],
        ("paging", "InitiatingMessage"): [
            ("UEPagingIdentity", ("fiveG-S-TMSI", S_TMSI)), ("PagingDRX", "v256"),
            ("TAIListForPaging", [{"tAI": tai(1)}, {"tAI": tai(0xABCDEF, plmn("310", "410"))}]),
            ("PagingPriority", "priolevel8"),
        ],
        ("uERadioCapabilityCheck", "InitiatingMessage"): PAIR + [
            ("UERadioCapability", b"\x06\x07"),
        ],
    }


def one_session(ngap, ies, session=1):
    return [{"pDUSessionID": session, "s-NSSAI": snssai(1),
             "pDUSessionResourceSetupRequestTransfer": setup_transfer(ngap, ies)}]


def one_modify(ngap, ies, session=1):
    return [{"pDUSessionID": session,
             "pDUSessionResourceModifyRequestTransfer": modify_transfer(ngap, ies)}]


def with_flows(ies, name, flows, without=()):
    kept = [ie for ie in ies if ie[0] != name and ie[0] not in without]
    return kept + [(name, flows)]


def extended(value, criticality):
    """A SEQUENCE with an extension of a later release."""
    return {**value, "iE-Extensions": [
        {"id": LATER_IE, "criticality": criticality, "extensionValue": (RAW, b"\x01")}]}


def extended_flow(item, criticality):
    parameters = extended(item["qosFlowLevelQosParameters"], criticality)
    return {**item, "qosFlowLevelQosParameters": parameters}


def downlink_variants(ngap):
    """(name, procedure, kind, IEs) of messages with other contents. The ones under "Faults" are not
    valid; the tests know what becomes of them."""
    initiating = "InitiatingMessage"
    setup, setups = "pDUSessionResourceSetup", "PDUSessionResourceSetupListSUReq"
    modify, modifies = "pDUSessionResourceModify", "PDUSessionResourceModifyListModReq"
    release_transfer = ngap.transfer("PDUSessionResourceReleaseCommandTransfer",
                                     {"cause": RELEASE})
    flows, flow_list = "QosFlowSetupRequestList", "QosFlowAddOrModifyRequestList"
    aggregate = "PDUSessionAggregateMaximumBitRate"
    data = data_session()

    def setup_case(name, items):
        return (name, setup, initiating, PAIR + [(setups, items)])

    def modify_case(name, items):
        return (name, modify, initiating, PAIR + [(modifies, items)])

    def released(*qfis):
        return ("QosFlowToReleaseList", [{"qosFlowIdentifier": qfi, "cause": RELEASE}
                                         for qfi in qfis])

    four, five = one_session(ngap, data, 4), one_session(ngap, data, 5)
    unusual = [
        ("AdditionalUL-NGU-UP-TNLInformation", [
            {"nGU-UP-TNLInformation": tunnel(UPF4, 11)}]),
        ("DataForwardingNotPossible", "data-forwarding-not-possible"), ("NetworkInstance", 1),
        ("CommonNetworkInstance", b"\1"),
    ]
    restrictions = {"servingPLMN": plmn("001", "01")}
    inactive = {
        "uEIdentityIndexValue": ("indexLength10", (1, 10)), "periodicRegistrationUpdateTimer":
        (0, 8), "tAIListForInactive": [{"tAI": tai(1)}],
    }
    return [
        ("ng_reset_all", "nGReset", initiating,
         [("Cause", ("misc", "om-intervention")), ("ResetType", ("nG-Interface", "reset-all"))]),
        ("ng_reset_acknowledge_all", "nGReset", "SuccessfulOutcome", []),
        ("overload_start_empty", "overloadStart", initiating, []),
        ("release_command_without_ran_id", "uEContextRelease", initiating,
         [("UE-NGAP-IDs", ("aMF-UE-NGAP-ID", 1)),
          ("Cause", ("radioNetwork", "release-due-to-5gc-generated-reason"))]),
        ("paging_smallest", "paging", initiating,
         [("UEPagingIdentity", ("fiveG-S-TMSI", S_TMSI)),
          ("TAIListForPaging", [{"tAI": tai(1)}])]),
        ("amf_configuration_update_empty", "aMFConfigurationUpdate", initiating, []),
        # A first registration, with IEs that the gNB ignores
        ("initial_context_setup_without_session", "initialContextSetup", initiating, PAIR + [
            ("CoreNetworkAssistanceInformationForInactive", inactive), ("GUAMI", guami(5)),
            ("AllowedNSSAI", slices(snssai(1))), ("UESecurityCapabilities", SECURITY),
            ("SecurityKey", KEY), ("MobilityRestrictionList", restrictions),
            ("IndexToRFSP", 1), ("MaskedIMEISV", (0x1234, 64)), ("NAS-PDU", b"\x7e\x02\x42"),
        ]),
        ("initial_context_setup_17_algorithms", "initialContextSetup", initiating, PAIR + [
            ("GUAMI", guami(5)), ("AllowedNSSAI", slices(snssai(1))),
            ("UESecurityCapabilities", {**SECURITY, "nRencryptionAlgorithms": (0x1C001, 17)}),
            ("SecurityKey", KEY),
        ]),
        ("ng_setup_response_long_name", "nGSetup", "SuccessfulOutcome", [
            ("AMFName", "a" * 151), ("ServedGUAMIList", [{"gUAMI": guami(1)}]),
            ("RelativeAMFCapacity", 0),
            ("PLMNSupportList", [{"pLMNIdentity": plmn("001", "01"),
                                  "sliceSupportList": slices(snssai(1))}]),
        ]),
        ("release_command_twice", "pDUSessionResourceRelease", initiating, PAIR + [
            ("PDUSessionResourceToReleaseListRelCmd", [
                {"pDUSessionID": session,
                 "pDUSessionResourceReleaseCommandTransfer": release_transfer}
                for session in (3, 4, 3)
            ])]),
        # 8.2.1.4
        setup_case("setup_twice", four + five + four),
        setup_case("setup_without_ambr",
                   one_session(ngap, [ie for ie in data if ie[0] != aggregate])),
        setup_case("setup_gbr_without_rates",
                   one_session(ngap, with_flows(data, flows, [flow(1, 9), flow(2, 1)]))),
        setup_case("setup_delay_critical_without_burst", one_session(ngap, with_flows(
            data, flows, [flow(1, 9), dynamic_flow(2, VOICE, delayCritical="delay-critical")]))),
        setup_case("setup_unknown_5qi",
                   one_session(ngap, with_flows(data, flows, [flow(1, 9), flow(2, 200)]))),
        setup_case("setup_every_flow_refused",
                   one_session(ngap, with_flows(data, flows, [flow(1, 75), flow(2, 1)]))),
        setup_case("setup_flow_twice", one_session(ngap, with_flows(
            data, flows, [flow(1, 9), flow(2, 8), flow(2, 7)]))),
        # 9.3.4.1: the Session-AMBR is ignored, and so is GBR information of a non-GBR flow.
        setup_case("setup_only_gbr",
                   one_session(ngap, with_flows(data, flows, [flow(1, 1, None, VOICE)]))),
        setup_case("setup_non_gbr_with_rates", one_session(ngap, with_flows(
            data, flows, [flow(1, 9, None, VOICE, averagingWindow=7)]))),
        setup_case("setup_dynamic_flows", one_session(ngap, with_flows(data, flows, [
            dynamic_flow(1),
            dynamic_flow(2, VOICE, delayCritical="delay-critical", maximumDataBurstVolume=5000),
            dynamic_flow(3, VOICE, packetDelayBudget=30),
            dynamic_flow(4, packetDelayBudget=40),
            dynamic_flow(5, packetDelayBudget=42),
        ]))),
        setup_case("setup_longest_times", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), flow(2, 1, None, VOICE, averagingWindow=65535),
            dynamic_flow(3, packetDelayBudget=65535)]))),
        setup_case("setup_dual_stack_upf", one_session(ngap, with_flows(
            data, "UL-NGU-UP-TNLInformation", tunnel(UPF4 + UPF6, 12)))),
        setup_case("setup_without_effect", one_session(ngap, data + unusual)),
        setup_case("setup_uplink_limit_only", one_session(ngap, with_flows(
            data, "SecurityIndication", {
                "integrityProtectionIndication": "required",
                "confidentialityProtectionIndication": "not-needed",
                "maximumIntegrityProtectedDataRate-UL": "bitrate64kbs",
            }))),
        setup_case("setup_large_rates", one_session(ngap, with_flows(data, aggregate, ambr(
            "pDUSession", 2**64 - 1, 4 * 10**12 + 1)))),
        # 8.2.3.4
        modify_case("modify_twice",
                    one_modify(ngap, call_flows(), 6) + one_modify(ngap, new_path(), 6)),
        modify_case("modify_gbr_without_rates", one_modify(ngap, [
            (flow_list, [flow(1, 1), flow(2, 5)])])),
        modify_case("modify_every_flow_refused", one_modify(ngap, [
            (flow_list, [flow(1, 1), flow(2, 200)])])),
        modify_case("modify_flow_in_both_lists", one_modify(ngap, [
            (flow_list, [flow(1, 5), flow(2, 5)]), released(2, 3, 3)])),
        modify_case("modify_without_parameters", one_modify(ngap, [
            (flow_list, [{"qosFlowIdentifier": 9, "e-RAB-ID": 5}])])),
        modify_case("modify_release_only", one_modify(ngap, [released(3)])),
        modify_case("modify_two_tunnels", one_modify(ngap, [
            ("UL-NGU-UP-TNLModifyList", [{"uL-NGU-UP-TNLInformation": tunnel(UPF6, 9),
                                          "dL-NGU-UP-TNLInformation": tunnel(UPF4, 10)}] * 2)])),
        # Faults
        setup_case("setup_too_long_window", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), flow(2, 1, None, VOICE, averagingWindow=65536)]))),
        setup_case("setup_too_long_budget", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), dynamic_flow(3, packetDelayBudget=65536)]))),
        # The second transfer is not one; the session of the first one is fine.
        setup_case("setup_undecodable_transfer", four + [
            {**five[0], "pDUSessionResourceSetupRequestTransfer": b"\xff\xff"}]),
        modify_case("modify_undecodable_transfer", one_modify(ngap, call_flows(), 4) + [
            {**one_modify(ngap, call_flows(), 5)[0],
             "pDUSessionResourceModifyRequestTransfer": b"\xff\xff"}]),
        # Session 1 is refused for its only flow, session 5 with the message (8.3.1.3).
        ("initial_context_setup_refused_session", "initialContextSetup", initiating, PAIR + [
            ("UEAggregateMaximumBitRate", ambr("uE", 1, 1)), ("GUAMI", guami(5)),
            ("PDUSessionResourceSetupListCxtReq",
             one_session(ngap, with_flows(data, flows, [flow(1, 75)])) + five),
            ("AllowedNSSAI", slices(snssai(1))), ("UESecurityCapabilities", SECURITY),
            ("SecurityKey", KEY), ("EmergencyFallbackIndicator", {
                "emergencyFallbackRequestIndicator": "emergency-fallback-requested"}),
        ]),
        # What is repeated is read too (10.3.1).
        setup_case("setup_twice_bad_slice", five + four + [
            {**four[0], "s-NSSAI": extended(snssai(1), "reject")}]),
        setup_case("setup_twice_bad_transfer", five + four + one_session(ngap, with_flows(
            data, flows, [extended_flow(flow(1, 9), "reject")]), 4)),
        setup_case("setup_twice_other_faults", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), flow(2, 200)]), 4) + one_session(ngap, with_flows(data, flows, [
                extended_flow(flow(1, 75), "notify")]), 4)),
        setup_case("setup_flow_twice_bad", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), flow(2, 8), extended_flow(flow(2, 7), "reject")]))),
        setup_case("setup_flow_twice_later_5qi", one_session(ngap, with_flows(data, flows, [
            flow(1, 9), flow(2, 256), flow(2, 7)]))),
        modify_case("modify_twice_bad", one_modify(ngap, [
            (flow_list, [extended_flow(flow(1, 5), "reject")])], 6)
                    + one_modify(ngap, call_flows(), 6)),
        modify_case("modify_flow_in_both_lists_bad", one_modify(ngap, [
            (flow_list, [flow(1, 5), extended_flow(flow(2, 5), "reject")]), released(2)])),
    ]


# --- Messages of the gNB -------------------------------------------------------------------------

def session_ids(*sessions):
    return [{"pDUSessionID": session} for session in sessions]


def uplink_messages(ngap):
    """(name, procedure, kind, IEs)"""
    initiating, successful = "InitiatingMessage", "SuccessfulOutcome"
    unsuccessful = "UnsuccessfulOutcome"
    location = [("UserLocationInformation", LOCATION)]
    report = [("CriticalityDiagnostics", {"iEsCriticalityDiagnostics": [
        {"iECriticality": "notify", "iE-ID": LATER_IE, "typeOfError": "not-understood"}]})]
    areas = [("SupportedTAList", [
        {"tAC": b"\xab\xcd\xef", "broadcastPLMNList": [
            {"pLMNIdentity": plmn("001", "01"),
             "tAISliceSupportList": slices(snssai(1), snssai(2, 0x123456))},
            {"pLMNIdentity": plmn("310", "410"), "tAISliceSupportList": slices(snssai(1))},
        ]},
    ])]
    node = [("GlobalRANNodeID", ("globalGNB-ID", {
        "pLMNIdentity": plmn("001", "01"), "gNB-ID": ("gNB-ID", (0x2ABCDE, 22))}))]
    failed_flows = [{"qosFlowIdentifier": 3, "cause": NO_RESOURCES},
                    {"qosFlowIdentifier": 4, "cause": ("radioNetwork", "not-supported-5QI-value")}]
    done = ngap.transfer("PDUSessionResourceSetupResponseTransfer", {
        "dLQosFlowPerTNLInformation": {
            "uPTransportLayerInformation": tunnel(UPF4, 0x80000001),
            "associatedQosFlowList": [{"qosFlowIdentifier": 1}, {"qosFlowIdentifier": 2}],
        },
        "securityResult": {"integrityProtectionResult": "not-performed",
                           "confidentialityProtectionResult": "performed"},
        "qosFlowFailedToSetupList": failed_flows,
    })
    done6 = ngap.transfer("PDUSessionResourceSetupResponseTransfer", {
        "dLQosFlowPerTNLInformation": {
            "uPTransportLayerInformation": tunnel(UPF6, 1),
            "associatedQosFlowList": [{"qosFlowIdentifier": 5}],
        },
    })
    not_done = {"cause": ("radioNetwork", "slice-not-supported")}
    refused = {"cause": ("protocol", "abstract-syntax-error-reject"), "criticalityDiagnostics": {
        "iEsCriticalityDiagnostics": [
            {"iECriticality": "reject", "iE-ID": 134, "typeOfError": "not-understood"}]}}
    modified = ngap.transfer("PDUSessionResourceModifyResponseTransfer", {
        "qosFlowAddOrModifyResponseList": [{"qosFlowIdentifier": 1}, {"qosFlowIdentifier": 2}],
        "qosFlowFailedToAddOrModifyList": failed_flows,
    })

    def failed(kind):
        transfer = f"PDUSessionResource{kind}UnsuccessfulTransfer"
        key = f"pDUSessionResource{kind}UnsuccessfulTransfer"
        return [{"pDUSessionID": 7, key: ngap.transfer(transfer, not_done)},
                {"pDUSessionID": 8, key: ngap.transfer(transfer, refused)}]

    setups = [{"pDUSessionID": 1, "pDUSessionResourceSetupResponseTransfer": done},
              {"pDUSessionID": 2, "pDUSessionResourceSetupResponseTransfer": done6}]
    fulfilment = ngap.transfer("PDUSessionResourceNotifyTransfer", {
        "qosFlowNotifyList": [
            {"qosFlowIdentifier": 1, "notificationCause": "not-fulfilled"},
            {"qosFlowIdentifier": 2, "notificationCause": "fulfilled"}],
        "qosFlowReleasedList": [{"qosFlowIdentifier": 3, "cause": (
            "radioNetwork", "release-due-to-pre-emption")}],
    })
    gone = ngap.transfer("PDUSessionResourceNotifyReleasedTransfer", {"cause": NO_RESOURCES})
    released = ngap.transfer("PDUSessionResourceReleaseResponseTransfer", {})
    connections = [{"aMF-UE-NGAP-ID": 5, "rAN-UE-NGAP-ID": 6}, {"aMF-UE-NGAP-ID": 7},
                   {"rAN-UE-NGAP-ID": 8}, {}]
    ran_id, nas = ("RAN-UE-NGAP-ID", 0), ("NAS-PDU", b"\x7e\x00\x41")
    return [
        ("ng_setup_request", "nGSetup", initiating, node + areas + [
            ("RANNodeName", "gStack gNB 1"), ("DefaultPagingDRX", "v128")]),
        ("ng_setup_request_utf8_name", "nGSetup", initiating, node + areas + [
            ("DefaultPagingDRX", "v32"),
            ("Extended-RANNodeName", {"rANNodeNameUTF8String": "gstack_\u011f"})]),
        ("ng_setup_request_without_name", "nGSetup", initiating, areas + [
            ("GlobalRANNodeID", ("globalGNB-ID", {
                "pLMNIdentity": plmn("310", "410"), "gNB-ID": ("gNB-ID", (2**32 - 2, 32))})),
            ("DefaultPagingDRX", "v256")]),
        ("ran_configuration_update", "rANConfigurationUpdate", initiating, areas + [
            ("RANNodeName", "gStack gNB 1"), ("DefaultPagingDRX", "v64")]),
        ("ran_configuration_update_name", "rANConfigurationUpdate", initiating, [
            ("Extended-RANNodeName", {"rANNodeNameUTF8String": "gstack_\u011f"})]),
        ("amf_configuration_update_acknowledge", "aMFConfigurationUpdate", successful, []),
        ("amf_configuration_update_acknowledge_report", "aMFConfigurationUpdate", successful,
         report),
        ("amf_configuration_update_failure", "aMFConfigurationUpdate", unsuccessful, report + [
            ("Cause", ("protocol", "abstract-syntax-error-reject"))]),
        ("ng_reset_all", "nGReset", initiating, [
            ("Cause", ("misc", "hardware-failure")), ("ResetType", ("nG-Interface", "reset-all"))]),
        ("ng_reset_part", "nGReset", initiating, [
            ("Cause", ("transport", "unspecified")),
            ("ResetType", ("partOfNG-Interface", connections))]),
        ("ng_reset_acknowledge", "nGReset", successful, []),
        ("ng_reset_acknowledge_part", "nGReset", successful, report + [
            ("UE-associatedLogicalNG-connectionList", connections)]),
        ("error_indication_cause", "errorIndication", initiating, [
            ("Cause", ("protocol", "transfer-syntax-error"))]),
        ("error_indication", "errorIndication", initiating, PAIR + [
            ("Cause", ("radioNetwork", "unknown-local-UE-NGAP-ID")),
            ("CriticalityDiagnostics", REPORT)]),
        ("initial_ue_message", "initialUEMessage", initiating, location + [
            ran_id, nas, ("RRCEstablishmentCause", "mo-Signalling"),
            ("UEContextRequest", "requested")]),
        ("initial_ue_message_tmsi", "initialUEMessage", initiating, location + [
            ("RAN-UE-NGAP-ID", 2**32 - 1), nas, ("RRCEstablishmentCause", "mcs-PriorityAccess"),
            ("FiveG-S-TMSI", S_TMSI)]),
        ("uplink_nas_transport", "uplinkNASTransport", initiating, PAIR + location + [nas]),
        ("nas_non_delivery_indication", "nASNonDeliveryIndication", initiating, PAIR + [
            nas, ("Cause", ("radioNetwork", "radio-connection-with-ue-lost"))]),
        ("initial_context_setup_response", "initialContextSetup", successful, PAIR),
        ("initial_context_setup_response_sessions", "initialContextSetup", successful,
         PAIR + report + [("PDUSessionResourceSetupListCxtRes", setups),
                          ("PDUSessionResourceFailedToSetupListCxtRes", failed("Setup"))]),
        ("initial_context_setup_failure", "initialContextSetup", unsuccessful, PAIR + report + [
            ("PDUSessionResourceFailedToSetupListCxtFail", failed("Setup")),
            ("Cause", ("radioNetwork",
                       "encryption-and-or-integrity-protection-algorithms-not-supported"))]),
        ("ue_context_release_request", "uEContextReleaseRequest", initiating, PAIR + [
            ("PDUSessionResourceListCxtRelReq", session_ids(1, 255)),
            ("Cause", ("radioNetwork", "user-inactivity"))]),
        ("ue_context_release_request_idle", "uEContextReleaseRequest", initiating, PAIR + [
            ("Cause", ("radioNetwork", "user-inactivity"))]),
        ("ue_context_release_complete", "uEContextRelease", successful, PAIR + location + report + [
            ("PDUSessionResourceListCxtRelCpl", session_ids(1, 255))]),
        ("ue_context_modification_response", "uEContextModification", successful, PAIR + report),
        ("ue_context_modification_failure", "uEContextModification", unsuccessful, PAIR + report + [
            ("Cause", ("radioNetwork", "failure-in-radio-interface-procedure"))]),
        ("pdu_session_resource_setup_response", "pDUSessionResourceSetup", successful,
         PAIR + location + report + [
             ("PDUSessionResourceSetupListSURes", setups),
             ("PDUSessionResourceFailedToSetupListSURes", failed("Setup"))]),
        ("pdu_session_resource_release_response", "pDUSessionResourceRelease", successful,
         PAIR + location + report + [("PDUSessionResourceReleasedListRelRes", [
             {"pDUSessionID": session, "pDUSessionResourceReleaseResponseTransfer": released}
             for session in (1, 9)])]),
        ("pdu_session_resource_modify_response", "pDUSessionResourceModify", successful,
         PAIR + location + report + [
             ("PDUSessionResourceModifyListModRes", [
                 {"pDUSessionID": 1, "pDUSessionResourceModifyResponseTransfer": modified},
                 {"pDUSessionID": 2, "pDUSessionResourceModifyResponseTransfer": ngap.transfer(
                     "PDUSessionResourceModifyResponseTransfer", {})}]),
             ("PDUSessionResourceFailedToModifyListModRes", failed("Modify"))]),
        ("pdu_session_resource_notify", "pDUSessionResourceNotify", initiating, PAIR + location + [
            ("PDUSessionResourceNotifyList", [
                {"pDUSessionID": 1, "pDUSessionResourceNotifyTransfer": fulfilment}]),
            ("PDUSessionResourceReleasedListNot", [
                {"pDUSessionID": 2, "pDUSessionResourceNotifyReleasedTransfer": gone}])]),
        ("ue_radio_capability_info_indication", "uERadioCapabilityInfoIndication", initiating,
         PAIR + [("UERadioCapability", bytes(i % 251 for i in range(20000)))]),
        ("ue_radio_capability_check_response", "uERadioCapabilityCheck", successful,
         PAIR + report + [("IMSVoiceSupportIndicator", "supported")]),
        ("ue_radio_capability_check_response_no", "uERadioCapabilityCheck", successful,
         PAIR + [("IMSVoiceSupportIndicator", "not-supported")]),
    ]


# --- Faulty messages -----------------------------------------------------------------------------

NOT_UNDERSTOOD, MISSING = 0, 1  # TypeOfError
REJECT, NOTIFY, FALSELY_CONSTRUCTED = 1, 2, 5  # CauseProtocol


def expect(kind, faults, falsely=False, ue_known=True):
    """(executed, report, cause) for the faults [(IE ID, criticality, type of error)] of a message.

    report: "none", "error" (ERROR INDICATION), "failure" (the failure message of the procedure) or
    "answer" (the response of the procedure)."""
    if falsely or any(fault[1] == "reject" for fault in faults):  # 10.3.4.2, 10.3.5, 10.3.6
        if kind in ("outcome", "error indication"):  # local error handling; 10.5
            return 0, "none", None
        report = "failure" if kind == "failure" and ue_known else "error"
        return 0, report, FALSELY_CONSTRUCTED if falsely else REJECT
    if any(fault[1] == "notify" for fault in faults):
        if kind in ("failure", "response"):
            return 1, "answer", None
        return 1, "none" if kind == "error indication" else "error", (
            None if kind == "error indication" else NOTIFY)
    return 1, "none", None


class Table:
    """Lines of criticality.txt."""

    def __init__(self):
        self.lines = []

    def add(self, name, expected, faults, octets):
        executed, report, cause = expected
        reported = [f"{ie}:{('reject', 'ignore', 'notify').index(criticality)}:{error}"
                    for ie, criticality, error in faults if criticality != "ignore"]
        if report == "none":
            reported = []
        self.lines.append(" ".join([
            name, str(executed), report, "-" if cause is None else str(cause),
            ",".join(reported) or "-", octets.hex()]))


def later_ie(criticality):
    return {"id": LATER_IE, "criticality": criticality, "value": (RAW, b"\x01\x02")}


def container_faults(ngap, table, name, kind, message, encode, known):
    """Unknown, missing, repeated and misplaced IEs; `known` says whether both UE IDs are there."""
    for criticality in ("reject", "ignore", "notify"):
        faults = [(LATER_IE, criticality, NOT_UNDERSTOOD)]
        # The order counts for the IEs of this release only.
        table.add(f"{name}/later_{criticality}", expect(kind, faults), faults,
                  encode([later_ie(criticality)] + message))
    for row in ngap.object_set(name.split("/", maxsplit=1)[0]):
        rest = [ie for ie in message if ie["id"] != row["id"]]
        if row["presence"] == "mandatory":
            faults = [(row["id"], row["criticality"], MISSING)]
            expected = expect(kind, faults, ue_known=known(rest))
            if name == "Paging" and row["id"] == ngap.ids["UEPagingIdentity"]:
                expected = 0, "none", None  # nobody is left to page
            table.add(f"{name}/missing_{row['id']}", expected, faults, encode(rest))
    for place, ie in enumerate(message):
        table.add(f"{name}/repeated_{ie['id']}", expect(kind, [], True), [],
                  encode(message[:place] + [ie] + message[place:]))
        if place > 0:
            swapped = message[:place - 1] + [ie, message[place - 1]] + message[place + 1:]
            table.add(f"{name}/swapped_{ie['id']}", expect(kind, [], True), [], encode(swapped))


def children(kind, value):
    """(step, type, value) of what is inside a value; IEs bring their id and criticality."""
    if isinstance(value, tuple) and isinstance(value[0], str) and value[0] in (kind._cont or {}):
        yield value[0], kind._cont[value[0]], value[1]
    elif isinstance(value, dict):
        for field, item in value.items():
            if field != "iE-Extensions":
                yield field, kind._cont[field], item
    elif isinstance(value, list):
        for place, item in enumerate(value):
            yield place, kind._cont, item


def replaced(value, path, new):
    if not path:
        return new
    step, rest = path[0], path[1:]
    if isinstance(value, tuple):
        return value[0], replaced(value[1], rest, new)
    changed = copy.copy(value)
    changed[step] = replaced(value[step], rest, new)
    return changed


def places(kind, value, path=()):
    """Every (path, type, value) in a value, the extension containers left out."""
    yield path, kind, value
    for step, inner, item in children(kind, value):
        yield from places(inner, item, path + (step,))


def type_name(kind):
    return kind._typeref.called[1] if kind._typeref is not None else ""


def outside_root(kind):
    """A value that a later release may define, or None if the type is not extensible."""
    if kind.TYPE == "ENUMERATED":
        return "later" if kind._ext is not None else None
    for constraint, size in ((kind._const_val, False), (getattr(kind, "_const_sz", None), True)):
        if constraint is None or constraint.ext is None:
            continue
        bound = getattr(constraint.root[0], "ub", constraint.root[0]) + 1
        if not size:
            return bound
        return (1, bound) if kind.TYPE == "BIT STRING" else "x" * bound
    return None


class LaterValue:
    """Lets pycrate encode "later" as the value behind all it knows of an ENUMERATED type."""

    def __init__(self, kind):
        self.kind = kind

    def __enter__(self):
        if self.kind.TYPE == "ENUMERATED":
            number = len(self.kind._root) + len(self.kind._ext)
            self.kind._ext.append("later")
            self.kind._cont["later"] = number
            self.kind._cont_rev[number] = "later"

    def __exit__(self, *_):
        if self.kind.TYPE == "ENUMERATED":
            self.kind._ext.remove("later")
            del self.kind._cont_rev[self.kind._cont["later"]]
            del self.kind._cont["later"]


def value_faults(rows, message, encode, add):
    """Extensions and values of a later release at every place of the IEs of `message`.

    encode(message) returns the octets, add(name, faults, octets) takes the case."""
    for number, ie in enumerate(message):
        kind = rows[ie["id"]]["Value"]
        own = ie["id"], ie["criticality"], NOT_UNDERSTOOD
        for path, inner, value in places(kind, ie["value"][1]):
            where = f"{ie['id']}/" + "/".join(str(step) for step in path)

            def octets(new, path=path, ie=ie, number=number):
                changed = {**ie, "value": (ie["value"][0], replaced(ie["value"][1], path, new))}
                return encode(message[:number] + [changed] + message[number + 1:])

            if isinstance(value, dict) and "iE-Extensions" in inner._cont:
                for criticality in ("reject", "ignore", "notify"):
                    extension = {"id": LATER_IE, "criticality": criticality,
                                 "extensionValue": (RAW, b"\x01")}
                    extended = {**value, "iE-Extensions":
                                value.get("iE-Extensions", []) + [extension]}
                    add(f"{where}/extension_{criticality}",
                        [(LATER_IE, criticality, NOT_UNDERSTOOD)], octets(extended))
            if inner.TYPE == "CHOICE":  # all of them have the alternative choice-Extensions
                for criticality in ("reject", "ignore", "notify"):
                    extension = {"id": LATER_IE, "criticality": criticality,
                                 "value": (RAW, b"\x01")}
                    # The IE has no value then; only a cause has a substitute.
                    add(f"{where}/choice_{criticality}",
                        [(LATER_IE, criticality, NOT_UNDERSTOOD)]
                        + ([] if type_name(inner) == "Cause" else [own]),
                        octets(("choice-Extensions", extension)))
            later = outside_root(inner)
            if later is not None:
                with LaterValue(inner):
                    add(f"{where}/later_{type_name(inner)}",
                        [] if type_name(inner) in HARMLESS else [own], octets(later))


def session_faults(ngap, table, name, message, list_ie, transfer, ies):
    """Faults in the transfer of session 1, which fail that session and nothing else."""
    objects = {row["id"]: row for row in ngap.object_set(transfer)}
    key = transfer[0].lower() + transfer[1:]

    def encode(container):
        octets = ngap.transfer(transfer, {"protocolIEs": container})
        items = [{**item, key: octets} if place == 0 else item
                 for place, item in enumerate(list_ie[1])]
        code, kind = message
        return ngap.pdu(code, kind, ngap.container(ngap.procedure(code, kind)[2],
                                                   PAIR + [(list_ie[0], items)]))

    def add(case, faults, octets, falsely=False):
        rejected = falsely or any(fault[1] == "reject" for fault in faults)
        notified = any(fault[1] == "notify" for fault in faults)
        report = "session" if rejected else "answer" if notified else "none"
        cause = (FALSELY_CONSTRUCTED if falsely else REJECT) if rejected else None
        table.add(f"{name}/transfer/{case}", (1, report, cause), faults, octets)

    container = ngap.container(transfer, ies)
    value_faults(objects, container, encode, add)
    for criticality in ("reject", "ignore", "notify"):
        add(f"later_{criticality}", [(LATER_IE, criticality, NOT_UNDERSTOOD)],
            encode(container + [later_ie(criticality)]))
    for row in objects.values():
        if row["presence"] == "mandatory":
            add(f"missing_{row['id']}", [(row["id"], row["criticality"], MISSING)],
                encode([ie for ie in container if ie["id"] != row["id"]]))
    add("swapped", [], encode([container[1], container[0]] + container[2:]), True)
    add("repeated", [], encode(container[:1] + container), True)


def release_transfer_faults(ngap, table):
    """The answer cannot refuse to release one session, so the message is what fails."""
    name = "PDUSessionResourceReleaseCommandTransfer"
    key = "pDUSessionResourceRelease", "InitiatingMessage"

    def octets(transfer):
        return ngap.pdu(*key, ngap.container("PDUSessionResourceReleaseCommand", PAIR + [
            ("PDUSessionResourceToReleaseListRelCmd", [{
                "pDUSessionID": 1,
                "pDUSessionResourceReleaseCommandTransfer": ngap.transfer(name, transfer)}])]))

    for criticality in ("reject", "ignore", "notify"):
        faults = [(LATER_IE, criticality, NOT_UNDERSTOOD)]
        extension = {"id": LATER_IE, "criticality": criticality, "extensionValue": (RAW, b"\x01")}
        table.add(f"PDUSessionResourceReleaseCommand/transfer/extension_{criticality}",
                  expect("response", faults), faults,
                  octets({"cause": RELEASE, "iE-Extensions": [extension]}))
        extension = {"id": LATER_IE, "criticality": criticality, "value": (RAW, b"\x01")}
        table.add(f"PDUSessionResourceReleaseCommand/transfer/choice_{criticality}",
                  expect("response", faults), faults,
                  octets({"cause": ("choice-Extensions", extension)}))
    with LaterValue(getattr(ngap.ies, name)._cont["cause"]._cont["nas"]):
        table.add("PDUSessionResourceReleaseCommand/transfer/later_CauseNas",
                  (1, "none", None), [], octets({"cause": ("nas", "later")}))


def unsupported_ies(ngap, table):
    """IEs of this release that the gNB does not have (10.3.2, 10.3.4.2)."""
    messages = downlink_messages(ngap)
    fallback = ("EmergencyFallbackIndicator",
                {"emergencyFallbackRequestIndicator": "emergency-fallback-requested"})
    identity = ("UERadioCapabilityID", b"\x01")
    for procedure, answer, ie in (
        ("initialContextSetup", "failure", fallback), ("initialContextSetup", "failure", identity),
        ("uEContextModification", "failure", fallback),
        ("uEContextModification", "failure", identity),
        ("downlinkNASTransport", "none", identity),
        ("uERadioCapabilityCheck", "response", identity),
    ):
        key = procedure, "InitiatingMessage"
        message = ngap.procedure(*key)[2]
        for criticality in ("reject", "ignore", "notify"):  # the sender's counts
            faults = [(ngap.ids[ie[0]], criticality, NOT_UNDERSTOOD)]
            octets = ngap.pdu(*key, ngap.container(message, messages[key] + [(*ie, criticality)]))
            table.add(f"{message}/unsupported_{faults[0][0]}_{criticality}",
                      expect(answer, faults), faults, octets)
    # The criticality of a mandatory IE in this release counts if the sender lets it go.
    key = "initialContextSetup", "InitiatingMessage"
    broken = [ie for ie in messages[key] if ie[0] != "GUAMI"]
    broken.append(("GUAMI", {**guami(5), "pLMNIdentity": b"\xaa\xaa\xaa"}, "ignore"))
    faults = [(28, "ignore", NOT_UNDERSTOOD), (28, "reject", NOT_UNDERSTOOD)]
    table.add("InitialContextSetupRequest/no_plmn", expect("failure", faults), faults,
              ngap.pdu(*key, ngap.container("InitialContextSetupRequest", broken)))
    # Condition ifPDUsessionResourceSetup (9.2.2.1; 10.3.3, 10.3.6)
    sessions, aggregate = "PDUSessionResourceSetupListCxtReq", "UEAggregateMaximumBitRate"
    for absent, faults, falsely in ((aggregate, [(110, "reject", MISSING)], False),
                                    (sessions, [], True)):
        rest = [ie for ie in messages[key] if ie[0] != absent]
        table.add(f"InitialContextSetupRequest/without_{absent}",
                  expect("failure", faults, falsely), faults,
                  ngap.pdu(*key, ngap.container("InitialContextSetupRequest", rest)))


def unsupported_procedures(ngap, table):
    """10.3.4.1; <IEs> is then empty."""
    kinds = ("InitiatingMessage", "SuccessfulOutcome", "UnsuccessfulOutcome")
    cases = {"reject": (0, "error", REJECT), "notify": (0, "error", NOTIFY),
             "ignore": (0, "none", None)}
    known = [
        ("handoverResourceAllocation", kinds[0], [("AMF-UE-NGAP-ID", 5)]),
        ("rerouteNASRequest", kinds[0], [("RAN-UE-NGAP-ID", 6), ("AMF-UE-NGAP-ID", 5)]),
        ("writeReplaceWarning", kinds[0], []), ("pWSCancel", kinds[0], []),
        ("locationReportingControl", kinds[0], PAIR), ("traceStart", kinds[0], PAIR),
        ("handoverPreparation", kinds[1], PAIR), ("handoverPreparation", kinds[2], PAIR),
        ("pathSwitchRequest", kinds[1], PAIR), ("pathSwitchRequest", kinds[2], PAIR),
        # Messages that only a gNB sends
        ("nGSetup", kinds[0], []), ("uplinkNASTransport", kinds[0], PAIR),
        ("initialContextSetup", kinds[1], PAIR), ("initialContextSetup", kinds[2], PAIR),
    ]
    for name, kind, ies in known:
        _, own, message = ngap.procedure(name, kind)
        for criticality, expected in cases.items():
            mark = "own" if criticality == own else criticality
            table.add(f"procedure/{message}_{mark}", expected, [],
                      ngap.pdu(name, kind, ngap.container(message, ies), criticality))
    for place, kind in enumerate(kinds):
        for criticality, expected in cases.items():
            pdu = ngap.descriptions.NGAP_PDU
            pdu.set_val((kind[0].lower() + kind[1:], {
                "procedureCode": 200, "criticality": criticality, "value": (RAW, b"\0\0\0")}))
            table.add(f"procedure/200_{place}_{criticality}", expected, [], pdu.to_aper())


def faulty_messages(ngap, table):
    messages = downlink_messages(ngap)
    identifiers = {ngap.ids["AMF-UE-NGAP-ID"], ngap.ids["RAN-UE-NGAP-ID"]}
    for procedure, kind, answer in DOWNLINK:
        message = ngap.procedure(procedure, kind)[2]
        container = ngap.container(message, messages[procedure, kind])
        about_ue = identifiers <= {row["id"] for row in ngap.object_set(message)}

        def encode(ies, procedure=procedure, kind=kind):
            return ngap.pdu(procedure, kind, ies)

        def known(ies, about_ue=about_ue):
            return not about_ue or identifiers <= {ie["id"] for ie in ies}

        def add(case, faults, octets, message=message, answer=answer):
            expected = expect(answer, faults)
            if (ngap.ids["UEPagingIdentity"], "ignore", NOT_UNDERSTOOD) in faults:
                expected = 0, *expected[1:]  # nobody is left to page
            table.add(f"{message}/{case}", expected, faults, octets)

        table.add(f"{message}/valid", (1, "none", None), [], encode(container))
        container_faults(ngap, table, message, answer, container, encode, known)
        value_faults({row["id"]: row for row in ngap.object_set(message)}, container, encode, add)
    session_faults(ngap, table, "PDUSessionResourceSetupRequest",
                   ("pDUSessionResourceSetup", "InitiatingMessage"),
                   ("PDUSessionResourceSetupListSUReq", setup_items(ngap, "pDUSessionNAS-PDU")),
                   "PDUSessionResourceSetupRequestTransfer", data_session())
    session_faults(ngap, table, "PDUSessionResourceSetupRequest/ims",
                   ("pDUSessionResourceSetup", "InitiatingMessage"),
                   ("PDUSessionResourceSetupListSUReq", setup_items(ngap, "pDUSessionNAS-PDU")),
                   "PDUSessionResourceSetupRequestTransfer", ims_session())
    for case, ies in (("", call_flows()), ("/path", new_path())):
        session_faults(ngap, table, "PDUSessionResourceModifyRequest" + case,
                       ("pDUSessionResourceModify", "InitiatingMessage"),
                       ("PDUSessionResourceModifyListModReq", modify_items(ngap)),
                       "PDUSessionResourceModifyRequestTransfer", ies)
    release_transfer_faults(ngap, table)
    unsupported_ies(ngap, table)
    unsupported_procedures(ngap, table)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--pycrate", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parent)
    args = parser.parse_args()
    sys.path.insert(0, str(args.pycrate.resolve()))
    from pycrate_asn1dir import NGAP  # pylint: disable=import-outside-toplevel

    ngap = Ngap(NGAP)
    downlink = [(ngap.procedure(*key)[2], *key, ies)
                for key, ies in downlink_messages(ngap).items()] + downlink_variants(ngap)
    for file, messages in (("downlink.txt", downlink), ("uplink.txt", uplink_messages(ngap))):
        lines = [f"{name} "
                 + ngap.pdu(procedure, kind, ngap.container(
                     ngap.procedure(procedure, kind)[2], ies)).hex()
                 for name, procedure, kind, ies in messages]
        (args.out / file).write_text("\n".join(lines) + "\n", encoding="ascii")
    table = Table()
    faulty_messages(ngap, table)
    (args.out / "criticality.txt").write_text("\n".join(table.lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
