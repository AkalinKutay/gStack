#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ran/api/interfaces.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// A toy PDU of an SRB: the message stays readable, and instead of a cipher and a MAC-I it carries
// what they were made with. Real sizes: 2 bytes of header, 4 bytes behind the message.
struct ToySrbPdu {
  uint16_t sn = 0;                           // 12 bits
  std::optional<uint8_t> cipher, integrity;  // first byte of the key; nullopt: not applied
  std::vector<uint8_t> message;
};
std::vector<uint8_t> encode(const ToySrbPdu& pdu);
ToySrbPdu decode_srb_pdu(std::span<const uint8_t> bytes);

// PDCP of the SRBs with toy PDUs, for tests of RRC: the order of SNs, COUNT, epochs and the moment
// at which a security configuration takes effect are those of ran-protocols.md 4 and 9.5.
class FakeSrbPdcp final : public ISrbPdcpFactory {
 public:
  class Entity;

  FakeSrbPdcp(FakeRan& ran, Rings& rings) : ran_(ran), rings_(rings) {}
  std::unique_ptr<ISrbPdcp> create(const BearerId& bearer, ISrbSink& sink) override;
  // The living entity; aborts if there is none.
  Entity& entity(UeKey ue, Lcid lcid);
  size_t count() const noexcept { return entities_.size(); }

 private:
  FakeRan& ran_;
  Rings& rings_;
  std::map<std::pair<UeIndex, Lcid>, Entity*> entities_;
};

class FakeSrbPdcp::Entity final : public ISrbPdcp {
 public:
  Entity(FakeSrbPdcp& owner, const BearerId& bearer, ISrbSink& sink);
  ~Entity() override;
  Entity(const Entity&) = delete;
  Entity& operator=(const Entity&) = delete;

  const BearerId& bearer() const noexcept { return bearer_; }
  bool refresh_waits() const noexcept { return refresh_.has_value(); }

  uint32_t send(BufferPtr rrc_pdu) override;
  void on_sdu(const RlcRxSdu& sdu) override;
  void set_tx_security(const SecurityConfig& config) override;
  void set_rx_security(const SecurityConfig& config) override;
  void reestablish(uint16_t epoch, const SecurityConfig& config, bool at_barrier) override;

 private:
  struct Refresh {
    uint16_t epoch;
    SecurityConfig config;
  };
  void enter(const char* method) const;
  void start_epoch(uint16_t epoch, const SecurityConfig& config);
  void deliver();

  FakeSrbPdcp& owner_;
  BearerId bearer_;
  ISrbSink& sink_;
  bool delivering_ = false;
  SecurityConfig tx_{}, rx_{};
  uint32_t tx_next_ = 0, rx_next_ = 0;                // COUNT
  int unprotected_left_ = 0;                          // ISrbSink::on_srb_unprotected()
  std::map<uint32_t, std::vector<uint8_t>> waiting_;  // by COUNT
  std::optional<Refresh> refresh_;
  bool sent_in_refresh_ = false;
};

}  // namespace gstack::ran::fakes
