#include "core/nas/pco.h"

namespace gstack::core::nas {
namespace {

// Table 10.5.154: units whose length field has two octets
constexpr bool has_long_length(uint16_t id, Direction direction) noexcept {
  switch (id) {
    case 0x0041:
      return true;
    case 0x0023:
    case 0x0024:
    case 0x0030:
    case 0x0031:
    case 0x0032:
      return direction == Direction::dl;
    default:
      return false;
  }
}

}  // namespace

PcoReader::PcoReader(const Pco& pco, Direction direction) noexcept
    : in_(pco.contents), direction_(direction) {
  in_.u8();  // extension bit and configuration protocol: every value means PPP
}

bool PcoReader::next(PcoUnit& unit) noexcept {
  if (in_.left() == 0) {
    return false;
  }
  const uint16_t id = in_.u16();
  const size_t length = has_long_length(id, direction_) ? in_.u16() : in_.u8();
  unit = {static_cast<PcoId>(id), in_.octets(length)};
  return in_.ok();
}

Result<size_t> encode_pco(std::span<const PcoUnit> units, Direction direction,
                          std::span<uint8_t> out) {
  Writer writer(out);
  writer.u8(0x80);
  for (const PcoUnit& unit : units) {
    const auto id = static_cast<uint16_t>(unit.id);
    writer.u16(id);
    const bool long_length = has_long_length(id, direction);
    if (unit.contents.size() > (long_length ? 0xFFFFU : 0xFFU)) {
      return Error{Errc::invalid_argument, "PCO unit too long"};
    }
    const auto length = static_cast<uint32_t>(unit.contents.size());
    if (long_length) {
      writer.u16(length);
    } else {
      writer.u8(length);
    }
    writer.octets(unit.contents);
  }
  if (!writer.fits()) {
    return Error{Errc::no_resource, "buffer too small for the PCO"};
  }
  return writer.size();
}

}  // namespace gstack::core::nas
