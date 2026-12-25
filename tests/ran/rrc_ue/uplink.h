#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ran/api/ngap.h"
#include "ran/api/types.h"

// What a UE sends, encoded from the generated types of TS 38.331.
namespace gstack::ran::rrc::test {

Bytes setup_request(uint64_t s_tmsi_part1, long cause);
Bytes setup_request_random(uint64_t value, long cause);
Bytes resume_request(long cause);
Bytes reestablishment_request(Rnti c_rnti, uint16_t pci, uint16_t short_mac_i, long cause);

Bytes setup_complete(uint8_t transaction, const Bytes& nas, long selected_plmn = 1,
                     std::optional<uint16_t> s_tmsi_part2 = std::nullopt,
                     std::optional<uint32_t> amf_identifier = std::nullopt);
Bytes reconfiguration_complete(uint8_t transaction);
Bytes reestablishment_complete(uint8_t transaction);
Bytes security_mode_complete(uint8_t transaction);
Bytes security_mode_failure(uint8_t transaction);
Bytes information_transfer(const Bytes& nas);
// capability: UE-NR-Capability; empty: the UE sends no container.
Bytes capability_information(uint8_t transaction, const Bytes& capability);
std::vector<Bytes> in_segments(const Bytes& message, size_t octets);
Bytes message_segment(uint8_t number, bool last, const Bytes& part);
Bytes counter_check_response(uint8_t transaction);
Bytes failure_information();  // a message that the gNB does not use

}  // namespace gstack::ran::rrc::test
