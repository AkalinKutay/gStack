#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/api/ue_config.h"
#include "ran/mac/dci/dci.h"
#include "tests/ran/fakes/fake_l1.h"

namespace gstack::ran::test {

class Random {
 public:
  explicit Random(uint64_t seed) : engine_(seed) {}
  bool chance(double p) { return std::uniform_real_distribution<>(0, 1)(engine_) < p; }
  // 0 ... n - 1
  uint32_t below(uint32_t n) { return static_cast<uint32_t>(engine_() % n); }
  uint32_t between(uint32_t low, uint32_t high) { return low + below(high - low + 1); }

 private:
  std::mt19937_64 engine_;
};

// What a test has found wrong; keeps the first ones.
struct Findings {
  void add(const std::string& text) {
    if (++count <= 50) texts.push_back(text);
  }
  std::vector<std::string> texts;
  uint64_t count = 0;
};

// Probabilities of what can go wrong on the air
struct AirChances {
  double dci_missed = 0.02;
  double pdsch_decoded = 0.7, pusch_decoded = 0.7;
  double uci_missed = 0.01, not_processed = 0.004;
  double pool_exhausted = 0.003, deadline_hit = 0.003;
  double uci_late = 0.02, crc_late = 0.02;
  double positive_sr = 0.1;
  uint32_t first_uci_tick = 2;  // after the UL slot; 3 is the last one in time (2.3)
};

// A UE that knows the standards but nothing of the gNB: it decodes the DCIs it receives, keeps the
// rules of TS 38.321, 38.213 and 38.214, and answers on the resources they give. What the gNB asks
// L1 to receive must be what the UE sends, whenever both have seen the same DCIs.
//
// TBs carry a serial number in their first bytes, so both sides can tell them apart.
class UeModel {
 public:
  // config: nullptr before RRCSetup: only the common PUCCH resources
  UeModel(const CellConfig& cell, const UeL2Config* config, Rnti rnti, const AirChances& air,
          Random& random, Findings& findings);

  Rnti rnti() const noexcept { return rnti_; }
  // From this slot on the UE has SR and CSI by this configuration; nullptr: it has none.
  void set_periodic(const UeL2Config* config, int64_t from) {
    periodic_.erase(periodic_.lower_bound(from), periodic_.end());
    periodic_[from] = config;
  }
  // The slots from which on what the gNB asks for must be what the UE sends. all: with SR and CSI
  // alone, which the gNB serves while it does not know yet whether the UE has them. acks: PUSCH and
  // HARQ-ACK, which must fit even then; not in the slots that were planned before the UE has lost
  // its SR and CSI on its own.
  void compare_from(int64_t acks, int64_t all) {
    acks_from_ = acks;
    all_from_ = all;
  }
  void compare_all_from(int64_t slot) { all_from_ = slot; }
  // timeAlignmentTimer: buffers and PUCCH are gone (TS 38.321 5.2). DCIs and L1 requests for slots
  // before `deaf_until` were made when the gNB did not know yet.
  void flush(int64_t deaf_until);

  // The gNB has granted this TB for the slot; it is what the UE sends if it takes the grant for a
  // new transmission.
  void offer_tb(int64_t ul_slot, uint64_t serial) { offered_[ul_slot] = serial; }
  // Msg3, whose grant is in an RAR. received: false: the RAR was not on the air.
  void grant_msg3(int64_t dl_slot, int64_t ul_slot, RbRange rb, bool received);
  // RRCSetup or RRCReconfiguration: all but SR and CSI
  void apply(const UeL2Config& config);
  // HarqRelease in the request for the slot that is received next
  void release_soft_buffers(uint16_t mask);
  // The gNB starts a new DL TB in the process.
  void start_dl_tb(uint8_t harq_id);

  // on_air: false: nothing of the slot was sent. known: and the gNB has been told in time to
  // change its mind for UL slots from this one on.
  void receive(const phy::DlSlotRequest& request, const std::vector<std::span<const uint8_t>>& tbs,
               bool on_air, std::optional<int64_t> known_from);

  fakes::FakeL1::UciOutcome send_pucch(const phy::PucchPdu& pdu, int64_t slot);
  fakes::FakeL1::PuschOutcome send_pusch(const phy::PuschPdu& pdu, int64_t slot);
  // After the last call for this slot: whether the gNB has left something out.
  void finish_slot(int64_t slot);

  // What the UE has on the air in the slot, by its own configuration and the DCIs it has received,
  // whether the gNB asks for it or not. nullopt: nothing, or nothing that the gNB could foresee.
  struct Sent {
    bool is_pusch;
    RbRange rb;              // PUSCH
    phy::PucchPdu pucch;     // place, format
    uint32_t cyclic_shifts;  // PUCCH: all that the UE may send, by its number of bits
  };
  std::optional<Sent> sent(int64_t slot);

  // --- For the checks of what the gNB made of it -----------------------------------------------

  bool has_decoded(uint64_t serial) const { return decoded_.count(serial) != 0; }
  // It took the TB for a repetition of the one before the last, whose NDI is the same: the last one
  // has never reached it, but the gNB has given it up or has got a false ACK for it.
  bool has_mistaken(uint64_t serial) const { return mistaken_.count(serial) != 0; }
  // Whether gNB and UE have seen the same DCIs for the UL slot
  bool agrees(int64_t slot) const { return disagree_.count(slot) == 0 && slot >= deaf_until_; }
  // The same, and the gNB knows enough of the configuration of the UE, see compare_from()
  bool compares_acks(int64_t slot) const { return agrees(slot) && slot >= acks_from_; }
  bool compares_all(int64_t slot) const { return agrees(slot) && knows_config(slot); }
  // Whatever DCIs the UE has missed
  bool knows_config(int64_t slot) const {
    return slot >= std::max({deaf_until_, acks_from_, all_from_});
  }
  // The HARQ-ACK bits of the slot by process, if they were received
  const std::map<uint8_t, bool>* received_acks(int64_t slot) const;
  std::optional<uint8_t> received_cqi(int64_t slot) const;

  struct Seen {
    uint64_t compared_pucch = 0, compared_pusch = 0, compared_uci_on_pusch = 0;
    uint64_t repetitions = 0, new_tbs = 0, ndi_mistaken = 0;
  };
  const Seen& seen() const noexcept { return seen_; }

 private:
  struct Assignment {  // DCI 1_0, 1_1
    int64_t slot;
    uint8_t harq_id, dai, pucch_resource, first_cce;
    bool ack;
  };
  struct Grant {  // DCI 0_0, 0_1
    int64_t slot = 0;
    uint8_t harq_id = 0;
    RbRange rb{};
    std::optional<uint8_t> ul_dai;
  };
  struct DlProcess {
    bool used = false, ndi = false, decoded = false;
    uint64_t serial = 0;
    uint32_t tb_size = 0;
    std::set<uint8_t> rvs;
    int64_t busy_until = -1;
    bool seen_tb = true, skipped_tb = false;
  };
  struct UlProcess {
    bool full = false, ndi = false;
    uint64_t serial = 0;
    int64_t last_slot = -1;
  };
  struct Uci {
    std::vector<bool> acks;
    std::map<uint8_t, uint32_t> ack_places;  // by process
    std::optional<bool> sr;                  // value, if there is an occasion
    bool csi = false;
    const Assignment* last = nullptr;
  };

  void complain(int64_t slot, const std::string& text);
  bool is_candidate(const phy::PdcchPdu& pdcch, const phy::DciPdu& dci, uint8_t slot) const;
  void take_assignment(const phy::DlSlotRequest& request,
                       const std::vector<std::span<const uint8_t>>& tbs, int64_t now,
                       const Dci11& dci, bool fallback, uint8_t first_cce, bool missed,
                       bool disagree);
  void take_grant(int64_t now, const Dci01& dci, bool fallback, bool missed, bool disagree);
  // sr: false if there is an occasion
  Uci uci_for(int64_t slot, std::optional<uint8_t> ul_dai, bool on_pusch) const;
  std::optional<phy::PucchPdu> pucch_for(const Uci& uci) const;
  const UeL2Config* periodic_at(int64_t slot) const;
  int32_t draw_uci_ticks();
  std::vector<bool> draw_cqi(int64_t slot);

  const CellConfig& cell_;
  const UeL2Config* config_;
  Rnti rnti_;
  const AirChances& air_;
  Random& random_;
  Findings& findings_;
  FallbackDci css_{};
  std::optional<DciSizes> sizes_;

  std::array<DlProcess, kMaxHarq> dl_;
  std::array<UlProcess, kMaxHarq> ul_;
  std::map<int64_t, std::vector<Assignment>> assignments_;  // by UL slot
  std::map<int64_t, Grant> grants_;                         // by UL slot
  std::map<int64_t, uint64_t> offered_;
  std::map<int64_t, std::map<uint8_t, bool>> sent_acks_;
  std::map<int64_t, uint8_t> sent_cqi_;
  std::set<int64_t> disagree_, answered_;
  std::set<uint64_t> decoded_, mistaken_;
  std::map<uint8_t, std::set<uint64_t>> combined_;  // L1: TBs in the soft buffer, by process
  std::map<int64_t, const UeL2Config*> periodic_;   // by the first slot
  int64_t acks_from_ = 0, all_from_ = 0;
  int64_t deaf_until_ = 0;
  int64_t last_ack_slot_ = -1, last_ul_slot_ = -1, last_grant_slot_ = -1;
  Seen seen_;
};

}  // namespace gstack::ran::test
