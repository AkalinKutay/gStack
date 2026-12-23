#!/usr/bin/env python3
"""Encode the reference messages with pycrate, an independent NAS codec.

  gen_vectors.py --pycrate <pycrate checkout> > pycrate_vectors.txt

pycrate: https://github.com/pycrate-org/pycrate, commit 5c35da0587416585d537de0d0b646f1ab9a57627.
The vectors are committed, so neither the build nor the tests need pycrate. vectors_test.cpp builds
the same messages; every element of every message is in one of them.

Output, one message per line: <name> <octets in hex>

Where the identifiers of pycrate differ from the tables of TS 24.501 V17.18.1, IEI below has those
of the tables.
Elements that gStack hands on as octets carry the filler of filler().
"""

import argparse
import contextlib
import sys

HOME = "00101"
OTHER = "310410"
# Table 8.2.6.1.1: N5GC indication, type 1 with the value 1 (pycrate: type 2). Table 8.2.7.1.1:
# Negotiated WUS assistance information, Negotiated PEIPS assistance information, 5GS additional
# request result. Tables 8.3.3.1.1 and 8.3.8.1.1: Re-attempt indicator (pycrate has none there).
IEI = {
    "FGMMRegistrationRequest": {"N5GCInd": 0xA1},
    "FGMMRegistrationAccept": {"WUSAssistInfo": 0x1C, "PEIPSAssistInfo": 0x33,
                               "5GSAddReqResult": 0x35},
    "FGSMPDUSessionEstabReject": {"ReattemptInd": 0x1D},
    "FGSMPDUSessionModifReject": {"ReattemptInd": 0x1D},
}


def filler(iei, size):
    return bytes((iei + i) & 0xFF for i in range(size))


def suci(output, scheme=0, key=0, routing="0", home=HOME):
    digits = routing.ljust(4, "f")  # pycrate drops the second octet of a routing indicator of "0"
    return {"Fmt": 0, "Type": 1, "Value": {
        "PLMN": home, "RoutingInd": bytes.fromhex(digits[1] + digits[0] + digits[3] + digits[2]),
        "ProtSchemeID": scheme, "HNPKID": key, "Output": output}}


def guti(plmn=HOME, region=0x80, amf_set=0x155, pointer=0x2A, tmsi=0xC0DE1234):
    return {"Type": 2, "PLMN": plmn, "AMFRegionID": region, "AMFSetID": amf_set, "AMFPtr": pointer,
            "5GTMSI": tmsi}


def sessions(*ids):
    return {f"PSI_{i}": 1 for i in ids}


def slices(*values):
    keys = ("SST", "SD", "MappedHPLMNSST", "MappedHPLMNSD")
    return [{"SNSSAI": {k: v for k, v in zip(keys, value) if v is not None}} for value in values]


def slice_id(*value):
    return slices(value)[0]["SNSSAI"]


def rejected(*values):
    return [{"Cause": cause, "SNSSAI": slice_id(*value)} for cause, value in values]


def tacs(plmn, *values):
    return {"Type": 0, "PTAI": {"PLMN": plmn, "TACs": list(values)}}


def pco(*units):
    return {"Config": [{"ID": i, "Cont": bytes.fromhex(content)} for i, content in units]}


def rate(kind, unit, value):
    return {"Type": kind, "Content": {"Unit": unit, "Value": value}}


SEC_CAP = {"5G-EA0": 1, "5G-EA1_128": 1, "5G-EA2_128": 1, "5G-IA1_128": 1, "5G-IA2_128": 1,
           "EEA0": 1, "EEA2_128": 1, "EIA2_128": 1}
RESULT = {"SMSAllowed": 0, "NSSAAPerformed": 0, "Emergency": 0, "Value": 1}

VOICE_RULES = [
    {"ID": 2, "OpCode": 1, "DQR": 0, "Precedence": 10, "Flow": {"QFI": 2}, "PktFilterList": [
        {"Dir": 2, "Id": 1, "PktFilter": [
            {"Type": 16, "Value": {"Addr": bytes([10, 46, 0, 3]), "Mask": b"\xff\xff\xff\xff"}},
            {"Type": 48, "Value": 17}, {"Type": 80, "Value": 50000}]}]},
    {"ID": 3, "OpCode": 1, "DQR": 0, "Precedence": 11, "Flow": {"QFI": 2}, "PktFilterList": [
        {"Dir": 2, "Id": 1, "PktFilter": [
            {"Type": 16, "Value": {"Addr": bytes([10, 46, 0, 3]), "Mask": b"\xff\xff\xff\xff"}},
            {"Type": 48, "Value": 17}, {"Type": 80, "Value": 50001}]}]},
]
DEFAULT_RULE = [{"ID": 1, "OpCode": 1, "DQR": 1, "Precedence": 255, "Flow": {"QFI": 1},
                 "PktFilterList": [{"Dir": 3, "Id": 1, "PktFilter": [{"Type": 1}]}]}]
VOICE_FLOW = [{"QFI": 2, "OpCode": 1, "Params": [
    {"Type": 1, "Content": 1}, rate(2, 1, 42), rate(3, 1, 42), rate(4, 1, 45), rate(5, 1, 45)]}]
UE_RULES = [
    {"ID": 0, "OpCode": 1, "DQR": 0, "Precedence": 20, "Flow": {"Segregation": 1, "QFI": 0},
     "PktFilterList": [{"Dir": 3, "Id": 0, "PktFilter": [
         {"Type": 0x21, "Value": {"Addr": bytes(range(16)), "Pref": 64}},
         {"Type": 0x40, "Value": 5060}, {"Type": 0x51, "Value": {"Low": 1000, "High": 2000}},
         {"Type": 0x70, "Value": {"Class": 0xB8, "Mask": 0xFC}},
         {"Type": 0x80, "Value": {"Value": 0xABCDE}}]}]},
    {"ID": 4, "OpCode": 5, "DQR": 0, "PktFilterList": [{"ID": 1}, {"ID": 2}]},
    {"ID": 5, "OpCode": 2, "DQR": 0},
    {"ID": 6, "OpCode": 6, "DQR": 0, "Precedence": 30},
]


def messages(mm, sm):
    """(name, pycrate class, values); 5GSM messages carry PDU session 5 and PTI 7."""
    eap = filler(0x78, 9)
    tais = [tacs(HOME, 1, 0xABCDEF)]
    yield "authentication_request", mm.FGMMAuthenticationRequest, {
        "NAS_KSI": {"Value": 3}, "ABBA": b"\0\0", "RAND": filler(0x21, 16),
        "AUTN": filler(0x20, 16), "EAPMsg": eap}
    yield "authentication_response", mm.FGMMAuthenticationResponse, {
        "RES": filler(0x2D, 16), "EAPMsg": eap}
    yield "authentication_failure", mm.FGMMAuthenticationFailure, {
        "5GMMCause": b"\x15", "AUTS": filler(0x30, 14)}
    yield "authentication_reject", mm.FGMMAuthenticationReject, {"EAPMsg": eap}

    yield "registration_request_suci_null", mm.FGMMRegistrationRequest, {
        "NAS_KSI": {"Value": 7}, "5GSRegType": {"FOR": 1, "Value": 1},
        "5GSID": suci("0123456789"), "UESecCap": SEC_CAP}
    yield "registration_request_suci_odd", mm.FGMMRegistrationRequest, {
        "NAS_KSI": {"Value": 7}, "5GSRegType": {"FOR": 0, "Value": 1},
        "5GSID": suci("012345678", routing="567", home=OTHER)}
    yield "registration_request_suci_a", mm.FGMMRegistrationRequest, {
        "NAS_KSI": {"Value": 7}, "5GSRegType": {"FOR": 1, "Value": 1},
        "5GSID": suci({"ECCEphemPK": filler(0x10, 32), "CipherText": filler(0x40, 5),
                       "MAC": filler(0x80, 8)}, scheme=1, key=27, routing="1234")}
    yield "registration_request_suci_b", mm.FGMMRegistrationRequest, {
        "NAS_KSI": {"Value": 7}, "5GSRegType": {"FOR": 1, "Value": 1},
        "5GSID": suci({"ECCEphemPK": filler(0x02, 33), "CipherText": filler(0x40, 5),
                       "MAC": filler(0x80, 8)}, scheme=2, key=254, routing="12")}
    yield "registration_request_full", mm.FGMMRegistrationRequest, {
        "NAS_KSI": {"TSC": 1, "Value": 2}, "5GSRegType": {"FOR": 0, "Value": 2}, "5GSID": guti(),
        "NonCurrentNativeNAS_KSI": {"Value": 4}, "5GMMCap": filler(0x10, 3), "UESecCap": SEC_CAP,
        "NSSAI": slices((1,), (2, None, 3), (1, 0x010203), (1, 0x010203, 4), (1, 5, 6, 0x070809)),
        "TAI": {"PLMN": OTHER, "TAC": 0x123456}, "S1UENetCap": filler(0x17, 7),
        "ULDataStat": sessions(1, 9), "PDUSessStat": sessions(1, 2, 15),
        "MICOInd": {"SPRTI": 1, "RAAI": 0}, "UEStatus": b"\x03",
        "AddGUTI": guti(OTHER, 1, 2, 3, 4), "AllowedPDUSessStat": sessions(7, 8),
        "UEUsage": {"Value": 1}, "5GSDRXParam": {"Value": 3}, "EPSNASContainer": filler(0x70, 5),
        "LADNInd": filler(0x74, 0), "PayloadContainerType": 5, "PayloadContainer": filler(0x7B, 6),
        "NetSlicingInd": {"DCNI": 1, "NSSCI": 0},
        "5GSUpdateType": {"EPS-PNB-CIoT": 2, "5GS-PNB-CIoT": 1, "NG-RAN-RCU": 1, "SMSRequested": 1},
        "MSCm2": filler(0x41, 3), "SuppCodecs": filler(0x42, 4), "NASContainer": filler(0x71, 7),
        "EPSBearerCtxtStat": filler(0x60, 2), "ExtDRXParam": filler(0x6E, 2),
        "T3324": {"Unit": 3, "Value": 5}, "UERadioCapID": filler(0x67, 2),
        "MappedNSSAI": filler(0x35, 4), "AddInfoReq": filler(0x48, 1),
        "WUSAssistInfo": filler(0x1A, 2), "N5GCInd": None, "NBN1ModeDRXParam": filler(0x30, 1),
        "UEReqType": filler(0x29, 1), "PagingRestriction": filler(0x28, 3),
        "ServiceLevelAAContainer": filler(0x72, 4), "NID": filler(0x32, 6),
        "MSDetPLMNDistasterCond": filler(0x16, 3), "PEIPSAssistInfo": filler(0x2A, 2),
        "T3512": {"Unit": 0, "Value": 5}}
    yield "registration_accept_full", mm.FGMMRegistrationAccept, {
        "5GSRegResult": {"DisasterRoaming": 1, "Emergency": 0, "NSSAAPerformed": 1, "SMSAllowed": 1,
                         "Value": 3},
        "GUTI": guti(), "EquivPLMNList": filler(0x4A, 3), "5GSTAIList": tais,
        "AllowedNSSAI": slices((1,), (1, 0x010203)), "RejectedNSSAI": rejected((0, (9,)),
                                                                              (1, (8, 7))),
        "ConfiguredNSSAI": slices((1, 0x010203)),
        "5GSNetFeat": {"IMS-VoPS-3GPP": 1, "EMC": 1, "EMF": 2, "IWK_N26": 1, "N3Data": 1,
                       "ATS-IND": 1},
        "PDUSessStat": sessions(5), "PDUSessReactResult": sessions(6),
        "PDUSessReactResultErr": [[5, 28], [6, 92]], "LADNInfo": filler(0x79, 9),
        "MICOInd": {"RAAI": 1}, "NetSlicingInd": {"NSSCI": 1}, "SAList": filler(0x27, 4),
        "T3512": {"Unit": 1, "Value": 1}, "Non3GPPDeregTimer": {"Unit": 1, "Value": 2},
        "T3502": {"Unit": 1, "Value": 12}, "EmergNumList": filler(0x34, 3),
        "ExtEmergNumList": filler(0x7A, 4), "SORTransContainer": filler(0x73, 17), "EAPMsg": eap,
        "NSSAIInclMode": 2, "OperatorAccessCatDefs": filler(0x76, 0), "5GSDRXParam": {"Value": 4},
        "Non3GPPNWProvPol": 1, "EPSBearerCtxtStat": filler(0x60, 2),
        "ExtDRXParam": filler(0x6E, 1), "T3447": {"Unit": 4, "Value": 3},
        "T3448": {"Unit": 0, "Value": 4}, "T3324": b"\x65", "UERadioCapID": filler(0x67, 2),
        "UERadioCapIDDelInd": 1, "PendingNSSAI": slices((3,)),
        "CipheringKeyData": filler(0x74, 31), "CAGInfoList": filler(0x75, 0),
        "Trunc5GSTMSIConfig": filler(0x1B, 1), "WUSAssistInfo": filler(0x1C, 2),
        "NBN1ModeDRXParam": filler(0x29, 1), "ExtRejectedNSSAI": filler(0x68, 3),
        "ServiceLevelAAContainer": filler(0x7B, 4), "PEIPSAssistInfo": filler(0x33, 2),
        "5GSAddReqResult": filler(0x35, 1), "NSSRGInfo": filler(0x70, 5),
        "DisasterRoamingWaitRange": filler(0x14, 2), "DisasterReturnWaitRange": filler(0x2C, 2),
        "DisasterPLMNList": filler(0x13, 0), "ForbiddenTAIListRoaming": [tacs(HOME, 2)],
        "ForbiddenTAIListRegional": [tacs(OTHER, 3)], "ExtCAGInfoList": filler(0x71, 1),
        "NSAGInfo": filler(0x7C, 7)}
    yield "registration_accept", mm.FGMMRegistrationAccept, {
        "5GSRegResult": RESULT, "GUTI": guti(), "5GSTAIList": [
            {"Type": 2, "PTAI": {"TAIs": [[HOME, 1], [OTHER, 2]]}}],
        "AllowedNSSAI": slices((1,)), "5GSNetFeat": b"\x01"}
    yield "registration_complete", mm.FGMMRegistrationComplete, {
        "SORTransContainer": filler(0x73, 17)}
    yield "registration_reject", mm.FGMMRegistrationReject, {
        "5GMMCause": b"\x16", "T3346": {"Unit": 1, "Value": 1}, "T3502": {"Unit": 7, "Value": 0},
        "EAPMsg": eap, "RejectedNSSAI": rejected((2, (1, 2))), "CAGInfoList": filler(0x75, 1),
        "ExtRejectedNSSAI": filler(0x68, 3), "DisasterReturnWaitRange": filler(0x2C, 2),
        "ExtCAGInfoList": filler(0x71, 1), "LowerBoundTimer": {"Unit": 5, "Value": 6},
        "ForbiddenTAIListRoaming": [tacs(HOME, 2)], "ForbiddenTAIListRegional": [tacs(HOME, 3)]}

    yield "ul_nas_transport", mm.FGMMULNASTransport, {
        "PayloadContainerType": 1, "PayloadContainer": filler(0xC1, 5), "PDUSessID": b"\x05",
        "OldPDUSessID": b"\x04", "RequestType": {"Value": 1}, "SNSSAI": slice_id(1, 0x010203),
        "DNN": "internet.mnc001.mcc001.gprs", "AddInfo": filler(0x24, 2), "MAPDUSessInfo": 1,
        "ReleaseAssistInd": 2}
    yield "dl_nas_transport", mm.FGMMDLNASTransport, {
        "PayloadContainerType": 1, "PayloadContainer": filler(0xC2, 5), "PDUSessID": b"\x05",
        "AddInfo": filler(0x24, 2), "5GMMCause": b"\x5a", "BackOffTimer": {"Unit": 4, "Value": 1},
        "LowerBoundTimer": {"Unit": 5, "Value": 2}}

    yield "ue_deregistration_request", mm.FGMMMODeregistrationRequest, {
        "NAS_KSI": {"Value": 1}, "DeregistrationType": {"SwitchOff": 1, "AccessType": 1},
        "5GSID": guti()}
    yield "ue_deregistration_accept", mm.FGMMMODeregistrationAccept, {}
    yield "network_deregistration_request", mm.FGMMMTDeregistrationRequest, {
        "DeregistrationType": {"ReregistrationRequired": 1, "AccessType": 3}, "5GMMCause": b"\x07",
        "T3346": {"Unit": 2, "Value": 3}, "RejectedNSSAI": rejected((0, (1,))),
        "CAGInfoList": filler(0x75, 1), "ExtRejectedNSSAI": filler(0x68, 3),
        "DisasterReturnWaitRange": filler(0x2C, 2), "ExtCAGInfoList": filler(0x71, 1),
        "LowerBoundTimer": {"Unit": 5, "Value": 6}, "ForbiddenTAIListRoaming": [tacs(HOME, 2)],
        "ForbiddenTAIListRegional": [tacs(HOME, 3)]}
    yield "network_deregistration_accept", mm.FGMMMTDeregistrationAccept, {}

    yield "service_request", mm.FGMMServiceRequest, {
        "NAS_KSI": {"Value": 1}, "ServiceType": 1,
        "5GSID": {"Type": 4, "AMFSetID": 0x155, "AMFPtr": 0x2A, "5GTMSI": 0xC0DE1234},
        "ULDataStat": sessions(1), "PDUSessStat": sessions(1, 5), "AllowedPDUSessStat": sessions(5),
        "NASContainer": filler(0x71, 6), "UEReqType": filler(0x29, 1),
        "PagingRestriction": filler(0x28, 1)}
    yield "service_accept", mm.FGMMServiceAccept, {
        "PDUSessStat": sessions(1), "PDUSessReactResult": sessions(5),
        "PDUSessReactResultErr": [[5, 43]], "EAPMsg": eap, "T3448": {"Unit": 0, "Value": 4},
        "5GSAddReqResult": filler(0x34, 1), "ForbiddenTAIListRoaming": [tacs(HOME, 2)],
        "ForbiddenTAIListRegional": [tacs(HOME, 3)]}
    yield "service_reject", mm.FGMMServiceReject, {
        "5GMMCause": b"\x09", "PDUSessStat": sessions(1), "T3346": {"Unit": 1, "Value": 1},
        "EAPMsg": eap, "T3448": {"Unit": 0, "Value": 4}, "CAGInfoList": filler(0x75, 1),
        "DisasterReturnWaitRange": filler(0x2C, 2), "ExtCAGInfoList": filler(0x71, 1),
        "LowerBoundTimer": {"Unit": 5, "Value": 6}, "ForbiddenTAIListRoaming": [tacs(HOME, 2)],
        "ForbiddenTAIListRegional": [tacs(HOME, 3)]}

    yield "configuration_update_command", mm.FGMMConfigurationUpdateCommand, {
        "ConfigUpdateInd": {"RED": 1, "ACK": 1}, "GUTI": guti(), "5GSTAIList": tais,
        "AllowedNSSAI": slices((1,)), "SAList": filler(0x27, 4), "NetFullName": filler(0x43, 5),
        "NetShortName": filler(0x45, 4), "LocalTimeZone": filler(0x46, 1),
        "UnivTimeAndTimeZone": filler(0x47, 7), "DLSavingTime": filler(0x49, 1),
        "LADNInfo": filler(0x79, 0), "MICOInd": 0, "NetSlicingInd": {"NSSCI": 1},
        "ConfiguredNSSAI": slices((2,)), "RejectedNSSAI": rejected((1, (3,))),
        "OperatorAccessCatDefs": filler(0x76, 0), "SMSInd": 1, "T3447": {"Unit": 4, "Value": 3},
        "CAGInfoList": filler(0x75, 0), "UERadioCapID": filler(0x67, 2), "UERadioCapIDDelInd": 1,
        "5GSRegResult": {"Emergency": 1, "Value": 1}, "Trunc5GSTMSIConfig": filler(0x1B, 1),
        "AddConfigInd": 1, "ExtRejectedNSSAI": filler(0x68, 3),
        "ServiceLevelAAContainer": filler(0x72, 4), "NSSRGInfo": filler(0x70, 5),
        "DisasterRoamingWaitRange": filler(0x14, 2), "DisasterReturnWaitRange": filler(0x2C, 2),
        "DisasterPLMNList": filler(0x13, 0), "ExtCAGInfoList": filler(0x71, 1),
        "PEIPSAssistInfo": filler(0x1F, 2), "NSAGInfo": filler(0x73, 7), "PriorityInd": 1}
    yield "configuration_update_complete", mm.FGMMConfigurationUpdateComplete, {}

    yield "identity_request", mm.FGMMIdentityRequest, {"5GSIDType": {"Value": 5}}
    for name, identity in (
            ("none", {"Type": 0}),
            ("imei", {"Type": 3, "Digits": "490154203237518"}),
            ("imeisv", {"Type": 5, "Digits": "4901542032375186"}),
            ("s_tmsi", {"Type": 4, "AMFSetID": 1023, "AMFPtr": 63, "5GTMSI": 1}),
            ("mac", {"Type": 6, "MAURI": 1, "MAC": filler(0x02, 6)}),
            ("eui64", {"Type": 7, "EUI64": filler(0x64, 8)})):
        yield "identity_response_" + name, mm.FGMMIdentityResponse, {"5GSID": identity}

    yield "security_mode_command", mm.FGMMSecurityModeCommand, {
        "NASSecAlgo": {"CiphAlgo": 2, "IntegAlgo": 1}, "NAS_KSI": {"Value": 0},
        "UESecCap": SEC_CAP, "IMEISVReq": 1, "EPSNASSecAlgo": filler(0x57, 1),
        "Add5GSecInfo": {"RINMR": 1, "HDP": 0}, "EAPMsg": eap, "ABBA": b"\0\0",
        "S1UESecCap": filler(0x19, 4)}
    yield "security_mode_complete", mm.FGMMSecurityModeComplete, {
        "IMEISV": {"Type": 5, "Digits": "4901542032375186"}, "NASContainer": filler(0x71, 6),
        "PEI": {"Type": 6, "MAURI": 0, "MAC": filler(0x02, 6)}}
    yield "security_mode_reject", mm.FGMMSecurityModeReject, {"5GMMCause": b"\x17"}
    yield "mm_status", mm.FGMMStatus, {"5GMMCause": b"\x61"}

    data_pco = pco((0x8021, "01000010810600000000830600000000"), (0x000A, ""), (0x000D, ""),
                   (0x0010, ""), (0x0023, ""), (0x0024, ""))
    yield "establishment_request", sm.FGSMPDUSessionEstabRequest, {
        "IntegrityProtMaxDataRate": b"\xff\x00", "PDUSessType": {"Value": 3},
        "SSCMode": {"Value": 1}, "5GSMCap": filler(0x28, 2), "MaxPktFilters": {"Value": 1024},
        "AlwaysOnPDUSess": {"Value": 1}, "SMPDUDNReqContainer": filler(0x39, 4),
        "ExtProtConfig": data_pco, "IPHdrCompConfig": filler(0x66, 3),
        "DSTTEthernetMAC": filler(0x6E, 6), "UEDSTTResidenceTime": filler(0x6F, 8),
        "PortMgmtInfoContainer": filler(0x74, 5), "EthHdrCompConfig": filler(0x1F, 1),
        "SuggestedInterfaceID": {"Type": 2, "Addr": filler(0x29, 8)},
        "ServiceLevelAAContainer": filler(0x72, 4), "RequestedMBSContainer": filler(0x70, 5),
        "PDUSessionPairID": filler(0x34, 1), "RSN": filler(0x35, 1)}
    yield "establishment_accept", sm.FGSMPDUSessionEstabAccept, {
        "SSCMode": {"Value": 1}, "PDUSessType": {"Value": 1}, "QoSRules": DEFAULT_RULE,
        "SessAMBR": {"DLUnit": 3, "DL": 62500, "ULUnit": 1, "UL": 50000}, "5GSMCause": b"\x32",
        "PDUAddress": {"Type": 1, "Addr": bytes([10, 45, 0, 2])}, "RQTimer": b"\x21",
        "SNSSAI": slice_id(1), "AlwaysOnPDUSess": {"Value": 0},
        "MappedEPSBearerCtxt": filler(0x75, 4), "EAPMsg": eap,
        "QoSFlowDesc": [{"QFI": 1, "OpCode": 1, "Params": [{"Type": 1, "Content": 9}]}],
        "ExtProtConfig": pco((0x000D, "08080808"), (0x0010, "05a0")), "DNN": "internet",
        "5GSMNetFeat": filler(0x17, 1), "ServingPLMNRateCtrl": filler(0x18, 2),
        "ATSSSContainer": filler(0x77, 0), "CtrlPlaneOnlyInd": 1,
        "IPHdrCompConfig": filler(0x66, 3), "EthHdrCompConfig": filler(0x1F, 1),
        "ServiceLevelAAContainer": filler(0x72, 4), "ReceivedMBSContainer": filler(0x71, 6)}
    yield "establishment_reject", sm.FGSMPDUSessionEstabReject, {
        "5GSMCause": b"\x1b", "BackOffTimer": {"Unit": 4, "Value": 1},
        "AllowedSSCMode": {"SSC1": 1}, "EAPMsg": eap, "CongestReattemptInd": filler(0x61, 1),
        "ExtProtConfig": pco((0x000C, "0a2e0001")), "ReattemptInd": {"RATC": 1, "EPLMNC": 0},
        "ServiceLevelAAContainer": filler(0x72, 4)}
    yield "modification_request", sm.FGSMPDUSessionModifRequest, {
        "5GSMCap": filler(0x28, 1), "5GSMCause": b"\x2c", "MaxPktFilters": {"Value": 17},
        "AlwaysOnPDUSess": {"Value": 0}, "IntegrityProtMaxDataRate": b"\x01\xff",
        "QoSRules": UE_RULES,
        "QoSFlowDesc": [{"QFI": 0, "OpCode": 1, "Params": [{"Type": 1, "Content": 1},
                                                           {"Type": 6, "Content": 2000}]},
                        {"QFI": 7, "OpCode": 2, "Params": []}],
        "MappedEPSBearerCtxt": filler(0x75, 4), "ExtProtConfig": pco((0x000C, "")),
        "PortMgmtInfoContainer": filler(0x74, 1), "IPHdrCompConfig": filler(0x66, 3),
        "EthHdrCompConfig": filler(0x1F, 1), "RequestedMBSContainer": filler(0x70, 5),
        "ServiceLevelAAContainer": filler(0x72, 4)}
    yield "modification_reject", sm.FGSMPDUSessionModifReject, {
        "5GSMCause": b"\x1f", "BackOffTimer": {"Unit": 5, "Value": 2},
        "CongestReattemptInd": filler(0x61, 1), "ExtProtConfig": pco((0x0002, "")),
        "ReattemptInd": {"RATC": 0, "EPLMNC": 1}}
    yield "modification_command", sm.FGSMPDUSessionModifCommand, {
        "5GSMCause": b"\x27", "SessAMBR": {"DLUnit": 1, "DL": 512, "ULUnit": 1, "UL": 256},
        "RQTimer": b"\xe0", "AlwaysOnPDUSess": {"Value": 1}, "QoSRules": VOICE_RULES,
        "MappedEPSBearerCtxt": filler(0x75, 4), "QoSFlowDesc": VOICE_FLOW,
        "ExtProtConfig": pco((0x000C, "0a2e0001")), "ATSSSContainer": filler(0x77, 0),
        "IPHdrCompConfig": filler(0x66, 3), "PortMgmtInfoContainer": filler(0x74, 1),
        "ServingPLMNRateCtrl": filler(0x1E, 2), "EthHdrCompConfig": filler(0x1F, 1),
        "ReceivedMBSContainer": filler(0x71, 6), "ServiceLevelAAContainer": filler(0x72, 4)}
    yield "modification_complete", sm.FGSMPDUSessionModifComplete, {
        "ExtProtConfig": pco((0x0012, "")), "PortMgmtInfoContainer": filler(0x74, 1)}
    yield "modification_command_reject", sm.FGSMPDUSessionModifCommandReject, {
        "5GSMCause": b"\x54", "ExtProtConfig": pco((0x0012, ""))}
    yield "release_request", sm.FGSMPDUSessionReleaseRequest, {
        "5GSMCause": b"\x24", "ExtProtConfig": pco((0x0012, ""))}
    yield "release_reject", sm.FGSMPDUSessionReleaseReject, {
        "5GSMCause": b"\x2b", "ExtProtConfig": pco((0x000C, "0a2e0001"))}
    yield "release_command", sm.FGSMPDUSessionReleaseCommand, {
        "5GSMCause": b"\x27", "BackOffTimer": {"Unit": 3, "Value": 9}, "EAPMsg": eap,
        "CongestReattemptInd": filler(0x61, 1), "ExtProtConfig": pco((0x000C, "0a2e0001")),
        "AccessType": 1, "ServiceLevelAAContainer": filler(0x72, 4)}
    yield "release_complete", sm.FGSMPDUSessionReleaseComplete, {
        "5GSMCause": b"\x24", "ExtProtConfig": pco((0x0012, ""))}
    yield "sm_status", sm.FGSMStatus, {"5GSMCause": b"\x2f"}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pycrate", required=True)
    sys.path.insert(0, parser.parse_args().pycrate)
    with contextlib.redirect_stdout(sys.stderr):  # pycrate prints a warning about cryptography
        from pycrate_mobile import TS24501_FGMM as mm
        from pycrate_mobile import TS24501_FGSM as sm

    for name, message_class, values in messages(mm, sm):
        if message_class.__name__.startswith("FGSM"):
            values["5GSMHeader"] = {"PDUSessID": 5, "PTI": 7}
        # An element that pycrate does not have would only be missing.
        known = {element._name for element in message_class()._content}
        if not set(values) <= known:
            sys.exit(f"{name}: {set(values) - known}")
        message = message_class(val=values)
        for element, iei in IEI.get(message_class.__name__, {}).items():
            if element in values:
                message[element]["T"].set_val(iei)
        print(name, message.to_bytes().hex())


if __name__ == "__main__":
    main()
