#pragma once

#include "core/nas/ie.h"
#include "core/nas/pco.h"

// Coding of the value part of the information elements, for tables.cpp. A half octet is passed as
// an octet with the value in the low bits.
//
// decode_ie: false if the value is syntactically incorrect; octets after the known ones are
// ignored (TS 24.007 V17.5.0 11.4.2). encode_ie: false if the value has no coding.
namespace gstack::core::nas::detail {

bool decode_ie(Octets in, Direction, uint8_t&) noexcept;
bool encode_ie(Writer& out, Direction, const uint8_t&) noexcept;
bool decode_ie(Octets in, Direction, Octets&) noexcept;
bool encode_ie(Writer& out, Direction, const Octets&) noexcept;
bool decode_ie(Octets in, Direction, Nibble&) noexcept;
bool encode_ie(Writer& out, Direction, const Nibble&) noexcept;
bool decode_ie(Octets in, Direction, MmCause&) noexcept;
bool encode_ie(Writer& out, Direction, const MmCause&) noexcept;
bool decode_ie(Octets in, Direction, SmCause&) noexcept;
bool encode_ie(Writer& out, Direction, const SmCause&) noexcept;
bool decode_ie(Octets in, Direction, Key128&) noexcept;
bool encode_ie(Writer& out, Direction, const Key128&) noexcept;
bool decode_ie(Octets in, Direction, Rand&) noexcept;
bool encode_ie(Writer& out, Direction, const Rand&) noexcept;
bool decode_ie(Octets in, Direction, Autn&) noexcept;
bool encode_ie(Writer& out, Direction, const Autn&) noexcept;
bool decode_ie(Octets in, Direction, Auts&) noexcept;
bool encode_ie(Writer& out, Direction, const Auts&) noexcept;
bool decode_ie(Octets in, Direction, Dnn&) noexcept;
bool encode_ie(Writer& out, Direction, const Dnn&) noexcept;
bool decode_ie(Octets in, Direction, SliceId&) noexcept;
bool encode_ie(Writer& out, Direction, const SliceId&) noexcept;
bool decode_ie(Octets in, Direction, Nssai<8>&) noexcept;
bool encode_ie(Writer& out, Direction, const Nssai<8>&) noexcept;
bool decode_ie(Octets in, Direction, Nssai<16>&) noexcept;
bool encode_ie(Writer& out, Direction, const Nssai<16>&) noexcept;
bool decode_ie(Octets in, Direction, RejectedNssai&) noexcept;
bool encode_ie(Writer& out, Direction, const RejectedNssai&) noexcept;
bool decode_ie(Octets in, Direction, GprsTimer&) noexcept;
bool encode_ie(Writer& out, Direction, const GprsTimer&) noexcept;
bool decode_ie(Octets in, Direction, GprsTimer3&) noexcept;
bool encode_ie(Writer& out, Direction, const GprsTimer3&) noexcept;
bool decode_ie(Octets in, Direction, KeySetId&) noexcept;
bool encode_ie(Writer& out, Direction, const KeySetId&) noexcept;
bool decode_ie(Octets in, Direction, Tai&) noexcept;
bool encode_ie(Writer& out, Direction, const Tai&) noexcept;
bool decode_ie(Octets in, Direction, TaiList&) noexcept;
bool encode_ie(Writer& out, Direction, const TaiList&) noexcept;
bool decode_ie(Octets in, Direction, MobileIdentity&) noexcept;
bool encode_ie(Writer& out, Direction, const MobileIdentity&) noexcept;
bool decode_ie(Octets in, Direction, Guti&) noexcept;
bool encode_ie(Writer& out, Direction, const Guti&) noexcept;
bool decode_ie(Octets in, Direction, STmsi&) noexcept;
bool encode_ie(Writer& out, Direction, const STmsi&) noexcept;
bool decode_ie(Octets in, Direction, Imeisv&) noexcept;
bool encode_ie(Writer& out, Direction, const Imeisv&) noexcept;
bool decode_ie(Octets in, Direction, IdentityType&) noexcept;
bool encode_ie(Writer& out, Direction, const IdentityType&) noexcept;
bool decode_ie(Octets in, Direction, AccessType&) noexcept;
bool encode_ie(Writer& out, Direction, const AccessType&) noexcept;
bool decode_ie(Octets in, Direction, RegistrationType&) noexcept;
bool encode_ie(Writer& out, Direction, const RegistrationType&) noexcept;
bool decode_ie(Octets in, Direction, RegistrationResult&) noexcept;
bool encode_ie(Writer& out, Direction, const RegistrationResult&) noexcept;
bool decode_ie(Octets in, Direction, UpdateType&) noexcept;
bool encode_ie(Writer& out, Direction, const UpdateType&) noexcept;
bool decode_ie(Octets in, Direction, DeregistrationType&) noexcept;
bool encode_ie(Writer& out, Direction, const DeregistrationType&) noexcept;
bool decode_ie(Octets in, Direction, ServiceType&) noexcept;
bool encode_ie(Writer& out, Direction, const ServiceType&) noexcept;
bool decode_ie(Octets in, Direction, UsageSetting&) noexcept;
bool encode_ie(Writer& out, Direction, const UsageSetting&) noexcept;
bool decode_ie(Octets in, Direction, DrxCycle&) noexcept;
bool encode_ie(Writer& out, Direction, const DrxCycle&) noexcept;
bool decode_ie(Octets in, Direction, PduSessionSet&) noexcept;
bool encode_ie(Writer& out, Direction, const PduSessionSet&) noexcept;
bool decode_ie(Octets in, Direction, ReactivationErrors&) noexcept;
bool encode_ie(Writer& out, Direction, const ReactivationErrors&) noexcept;
bool decode_ie(Octets in, Direction, NetworkFeatureSupport&) noexcept;
bool encode_ie(Writer& out, Direction, const NetworkFeatureSupport&) noexcept;
bool decode_ie(Octets in, Direction, ConfigurationUpdateIndication&) noexcept;
bool encode_ie(Writer& out, Direction, const ConfigurationUpdateIndication&) noexcept;
bool decode_ie(Octets in, Direction, UeSecurityCapability&) noexcept;
bool encode_ie(Writer& out, Direction, const UeSecurityCapability&) noexcept;
bool decode_ie(Octets in, Direction, SecurityAlgorithms&) noexcept;
bool encode_ie(Writer& out, Direction, const SecurityAlgorithms&) noexcept;
bool decode_ie(Octets in, Direction, AdditionalSecurityInformation&) noexcept;
bool encode_ie(Writer& out, Direction, const AdditionalSecurityInformation&) noexcept;
bool decode_ie(Octets in, Direction, ImeisvRequest&) noexcept;
bool encode_ie(Writer& out, Direction, const ImeisvRequest&) noexcept;
bool decode_ie(Octets in, Direction, PayloadType&) noexcept;
bool encode_ie(Writer& out, Direction, const PayloadType&) noexcept;
bool decode_ie(Octets in, Direction, RequestKind&) noexcept;
bool encode_ie(Writer& out, Direction, const RequestKind&) noexcept;
bool decode_ie(Octets in, Direction, PduSessionType&) noexcept;
bool encode_ie(Writer& out, Direction, const PduSessionType&) noexcept;
bool decode_ie(Octets in, Direction, SscMode&) noexcept;
bool encode_ie(Writer& out, Direction, const SscMode&) noexcept;
bool decode_ie(Octets in, Direction, AllowedSscModes&) noexcept;
bool encode_ie(Writer& out, Direction, const AllowedSscModes&) noexcept;
bool decode_ie(Octets in, Direction, UpIntegrityRates&) noexcept;
bool encode_ie(Writer& out, Direction, const UpIntegrityRates&) noexcept;
bool decode_ie(Octets in, Direction, PduAddress&) noexcept;
bool encode_ie(Writer& out, Direction, const PduAddress&) noexcept;
bool decode_ie(Octets in, Direction, AlwaysOnIndication&) noexcept;
bool encode_ie(Writer& out, Direction, const AlwaysOnIndication&) noexcept;
bool decode_ie(Octets in, Direction, AlwaysOnRequest&) noexcept;
bool encode_ie(Writer& out, Direction, const AlwaysOnRequest&) noexcept;
bool decode_ie(Octets in, Direction, MaxPacketFilters&) noexcept;
bool encode_ie(Writer& out, Direction, const MaxPacketFilters&) noexcept;
bool decode_ie(Octets in, Direction, ReattemptIndicator&) noexcept;
bool encode_ie(Writer& out, Direction, const ReattemptIndicator&) noexcept;
bool decode_ie(Octets in, Direction, BitRates&) noexcept;
bool encode_ie(Writer& out, Direction, const BitRates&) noexcept;
bool decode_ie(Octets in, Direction, Pco&) noexcept;
bool encode_ie(Writer& out, Direction, const Pco&) noexcept;

}  // namespace gstack::core::nas::detail
