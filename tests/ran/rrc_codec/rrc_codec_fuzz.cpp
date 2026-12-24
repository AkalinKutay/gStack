#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <variant>

#include "ran/rrc/codec/capability.h"
#include "ran/rrc/codec/uplink.h"

// Everything that a UE or, for the radio capability, the AMF sends. Input: one octet that selects
// the decoder (write_seeds_fuzz.cpp has the same order), then the message.
namespace gstack::ran::rrc {
namespace {

void require(bool condition, const char* what) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", what);
  std::abort();
}

void check(const UlDcchMessage& message) {
  if (const auto* const setup = std::get_if<SetupComplete>(&message); setup != nullptr) {
    require(setup->transaction <= 3 && setup->selected_plmn >= 1 && setup->selected_plmn <= 12 &&
                setup->slices.size() <= 8,
            "SetupComplete out of range");
    if (setup->registered_amf) {
      require(setup->registered_amf->set <= 1023 && setup->registered_amf->pointer <= 63,
              "RegisteredAmf out of range");
    }
  }
}

void fuzz(uint8_t decoder, std::span<const uint8_t> octets) {
  switch (decoder % 4) {
    case 0:
      if (const auto message = decode_ul_ccch(octets); message) {
        const auto* const setup = std::get_if<SetupRequest>(&message.value());
        require(setup == nullptr || setup->identity >> 39 == 0, "more than 39 bits");
      }
      return;
    case 1:
      if (const auto message = decode_ul_dcch(octets); message) check(message.value());
      return;
    case 2:
      if (const auto ue = read_capabilities(octets, 78); ue) {
        const uint8_t layers = ue.value().max_mimo_layers_dl;
        require(layers == 1 || layers == 2 || layers == 4 || layers == 8, "number of layers");
      }
      return;
    default:
      if (const auto rats = decode_radio_capability(octets); rats) {
        const auto again = encode_radio_capability(rats.value());
        require(static_cast<bool>(again), "a decoded radio capability cannot be encoded");
        const auto second = decode_radio_capability(again.value());
        require(second && second.value().size() == rats.value().size(), "not stable");
        for (size_t i = 0; i < rats.value().size(); ++i) {
          require(second.value()[i].container == rats.value()[i].container, "not stable");
        }
      }
      return;
  }
}

}  // namespace
}  // namespace gstack::ran::rrc

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size > 0) gstack::ran::rrc::fuzz(data[0], {data + 1, size - 1});
  return 0;
}
