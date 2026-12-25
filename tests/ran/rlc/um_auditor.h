#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace gstack::ran {

// The UM side of the reading of TS 38.322 V17.4.0 that AmAuditor has for AM: it makes the steps of
// 5.2.2 in the words of the standard, with one flag for each byte and the modulo arithmetic of 7.1.
// CheckedUm gives it the same PDUs and slots as the UM entity and compares state() and the SDUs.
// Aborts if a PDU of the entity is wrong. Of the limits of the entity (ran-protocols.md 3.4, 3.5)
// it knows those that do not depend on the pools.
class UmAuditor {
 public:
  using Bytes = std::vector<uint8_t>;
  struct State {  // 7.1
    uint32_t tx_next, rx_next_reassembly, rx_timer_trigger, rx_next_highest;
    bool reassembly_running;  // rx_timer_trigger has a meaning only then
  };

  UmAuditor(uint8_t sn_bits, uint16_t t_reassembly_ms);

  static constexpr size_t kMaxSdusInParts = 64, kMaxRanges = 16, kMaxSduBytes = 9344;

  // Transmitting side: the SDUs and every PDU of the entity.
  void push(Bytes sdu) { waiting_.push_back(std::move(sdu)); }
  // true: the PDU has the last byte of its SDU.
  bool check_sent(std::span<const uint8_t> pdu, size_t room);
  // 5.4: the first n SDUs of which nothing was submitted
  void discard(size_t n);

  // Receiving side; slots count up. Returns the SDU that the entity has to deliver now.
  std::optional<Bytes> receive(std::span<const uint8_t> pdu, int64_t slot);
  void tick(int64_t slot);

  void set_t_reassembly(uint16_t ms) { t_reassembly_ms_ = ms; }  // for the next start

  State state() const;

 private:
  using Sn = uint32_t;
  struct Umd {
    unsigned si;
    std::optional<Sn> sn;
    uint32_t so;
    std::span<const uint8_t> data;
  };
  struct Segments {
    Bytes bytes;
    std::vector<bool> received;
    std::optional<size_t> size;
  };

  std::optional<Umd> parse(std::span<const uint8_t> pdu) const;
  Sn mod(int64_t value) const;
  // Distance to the modulus base of 7.1, RX_Next_Highest - UM_Window_Size.
  uint32_t position(Sn sn) const { return mod(int64_t{sn} - rx_next_highest_ + modulus_ / 2); }
  bool in_window(Sn sn) const { return position(sn) < modulus_ / 2; }
  Sn first_not_delivered(Sn sn) const;
  bool something_is_missing() const;
  bool missing_before_last_received(Sn sn) const;
  void give_up_before(Sn sn);
  bool place(Sn sn, const Umd& umd);  // in the reception buffer

  const uint8_t sn_bits_;
  const uint32_t modulus_;
  uint16_t t_reassembly_ms_;

  std::deque<Bytes> waiting_;
  size_t sent_ = 0;  // bytes of the first one
  Sn tx_next_ = 0;

  std::map<Sn, Segments> buffer_;
  std::set<Sn> delivered_;  // in the window
  Sn rx_next_reassembly_ = 0, rx_timer_trigger_ = 0, rx_next_highest_ = 0;
  std::optional<int64_t> t_reassembly_;  // when it expires
};

}  // namespace gstack::ran
