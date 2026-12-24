#include "tests/ran/ra/air.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <utility>

#include "common/rt/guard.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran::test {
namespace {

constexpr int kSlotsPerFrameInt = 20;
constexpr int kContentionSlots = 2 * 64;  // ra-ContentionResolutionTimer sf64
constexpr int kWindowSlots = 20;          // ra-ResponseWindow sl20
constexpr int kPrachSlot = 19;            // prach-ConfigurationIndex 100: subframe 9, second slot
constexpr int kPrachSymbol = 9;

bool is_ul_slot(int64_t slot) { return slot % 10 >= 8; }

// Resource allocation type 1, TS 38.214 V17.16.0 6.1.2.2.2, by trying all allocations
std::pair<int, int> rbs_of_riv(int riv, int n_bwp) {
  for (int length = 1; length <= n_bwp; ++length) {
    for (int start = 0; start + length <= n_bwp; ++start) {
      const int value = length - 1 <= n_bwp / 2
                            ? n_bwp * (length - 1) + start
                            : n_bwp * (n_bwp - length + 1) + (n_bwp - 1 - start);
      if (value == riv) {
        return {start, length};
      }
    }
  }
  ADD_FAILURE() << "RIV " << riv;
  return {0, 0};
}

// 11 data symbols, DMRS in 2, 7 and 11
uint32_t pusch_bytes(int n_rb, uint8_t mcs) {
  return reference_tbs(14, 3, static_cast<uint32_t>(n_rb), mcs) / 8;
}

struct Rar {
  uint8_t preamble;
  uint16_t t_a;
  uint32_t grant;
  Rnti tc_rnti;
};
struct RarPdu {
  std::optional<int> backoff_ms;
  std::vector<Rar> rars;
};

// TS 38.321 V17.15.0 6.1.5, 6.2.2 and 6.2.3
RarPdu parse_rar(const Bytes& tb) {
  constexpr std::array<int, 14> kBackoffMs = {5,   10,  20,  30,  40,  60,  80,
                                              120, 160, 240, 320, 480, 960, 1920};
  RarPdu pdu;
  bool more = true;
  size_t at = 0;
  while (more && at < tb.size()) {
    const uint8_t header = tb[at++];
    more = (header & 0x80) != 0;
    if ((header & 0x40) == 0) {
      EXPECT_EQ(at, 1U) << "the backoff indicator comes first";
      EXPECT_EQ(header & 0x30, 0);
      pdu.backoff_ms = kBackoffMs.at(header & 0x0F);
      continue;
    }
    uint64_t bits = 0;  // R 1, timing advance command 12, UL grant 27, TC-RNTI 16
    for (int i = 0; i < 7; ++i) {
      bits = bits << 8 | tb.at(at++);
    }
    EXPECT_EQ(bits >> 55, 0U);
    pdu.rars.push_back({.preamble = static_cast<uint8_t>(header & 0x3F),
                        .t_a = static_cast<uint16_t>(bits >> 43 & 0xFFF),
                        .grant = static_cast<uint32_t>(bits >> 16 & 0x7FFFFFF),
                        .tc_rnti = static_cast<Rnti>(bits & 0xFFFF)});
  }
  EXPECT_FALSE(more) << "RAR without an end";
  EXPECT_TRUE(std::all_of(tb.begin() + static_cast<ptrdiff_t>(at), tb.end(),
                          [](uint8_t byte) { return byte == 0; }));
  return pdu;
}

}  // namespace

// --- UE -----------------------------------------------------------------------------------------

RaUe::RaUe(const CellConfig& cell, Options options, uint32_t seed)
    : cell_(cell),
      dci_(css_fallback_dci(cell).value()),
      options_(options),
      random_(seed),
      c_rnti_(options.c_rnti.value_or(0)) {}

void RaUe::start(int64_t slot, bool by_order) {
  by_order_ = by_order;
  state_ = State::Preamble;
  attempts_ = 1;
  not_before_ = slot;
  backoff_ms.reset();
  times_ = {};
}

void RaUe::lose_timing() {
  for (UlProcess& process : ul_) {
    process.buffer.clear();
  }
  has_timing_ = false;
}

std::optional<uint8_t> RaUe::preamble(int64_t slot) {
  if (state_ != State::Preamble || slot < not_before_ || slot % kSlotsPerFrameInt != kPrachSlot) {
    return std::nullopt;
  }
  preamble_ = attempts_ == 1 && options_.preamble ? *options_.preamble
                                                  : static_cast<uint8_t>(random_() % 64);
  state_ = State::Rar;
  times_ = {.msg1 = slot};
  return preamble_;
}

// The CCCH SDU has LCID 52 and no length; the C-RNTI MAC CE LCID 58. Padding is LCID 63.
Bytes RaUe::msg3() const {
  if (!options_.c_rnti) {
    Bytes tb = {52};
    tb.insert(tb.end(), options_.ccch.begin(), options_.ccch.end());
    return tb;
  }
  // With a Short BSR for LCG 0
  return {58,
          static_cast<uint8_t>(*options_.c_rnti >> 8),
          static_cast<uint8_t>(*options_.c_rnti),
          61,
          0x05,
          63,
          0};
}

void RaUe::on_dl(int64_t slot, const phy::DlSlotRequest& request) {
  if (misses_dl && misses_dl()) {
    return;
  }
  // 5.1.3: 1 + s_id + 14 t_id + ...; the window starts with the slot after the preamble (TS 38.213
  // V17.14.0 8.2).
  if (state_ == State::Rar && slot > times_.msg1 && slot <= times_.msg1 + kWindowSlots) {
    const Rnti ra_rnti = 1 + kPrachSymbol + 14 * kPrachSlot;
    EXPECT_EQ(ra_rnti, 276);
    for (const phy::DciPdu& pdu : dcis(request, ra_rnti)) {
      const Dci10Ra dci = unpack_1_0_ra(dci_, payload_of(pdu)).value();
      EXPECT_EQ(dci.tb_scaling, 0);
      read_rar(slot, receive(cell_, request, ra_rnti, dci.pdsch, Pdsch::Other));
    }
  }
  if (state_ == State::Contention && slot < contention_end_) {
    for (const phy::DciPdu& pdu : ul_dcis(request, tc_rnti_)) {
      // 8.3: a repetition of Msg3, in the slot n + K2 without the additional 3 slots
      const Dci00 dci = unpack_0_0(dci_, payload_of(pdu)).value();
      EXPECT_FALSE(dci.ndi);
      EXPECT_EQ(dci.harq_id, 0);
      EXPECT_EQ(pusch_bytes(dci.rb.n_rb, dci.mcs), 7U);
      const int64_t at = slot + dci.time_alloc + 1;
      EXPECT_TRUE(is_ul_slot(at));
      grants_[at] = {.first_rb = dci.rb.start,
                     .n_rb = dci.rb.n_rb,
                     .rv = dci.rv,
                     .mcs = dci.mcs,
                     .rnti = tc_rnti_,
                     .granted_in = slot,
                     .tb = ul_[0].buffer};
    }
    if (!options_.c_rnti) {
      for (const phy::DciPdu& pdu : dcis(request, tc_rnti_)) {
        const Dci10 dci = unpack_1_0(dci_, payload_of(pdu)).value();
        const Bytes tb = receive(cell_, request, tc_rnti_, dci.pdsch, Pdsch::Other);
        if (!misses_msg4 || !misses_msg4()) {
          read_msg4(slot, dci, pdu, tb);
        }
      }
    }
  } else if (state_ == State::Connected && msg4_decoded_ && c_rnti_ == tc_rnti_) {
    // Its ACK was lost: the same TB comes again and is acknowledged again (5.3.2.2).
    for (const phy::DciPdu& pdu : dcis(request, tc_rnti_)) {
      if (const auto dci = unpack_1_0(dci_, payload_of(pdu))) {
        read_msg4(slot, *dci, pdu, receive(cell_, request, tc_rnti_, dci->pdsch, Pdsch::Other));
      }
    }
    for (const phy::DciPdu& pdu : ul_dcis(request, c_rnti_)) {
      if (options_.config != nullptr) {
        take_grant(slot, unpack_0_0(dci_, payload_of(pdu)).value());
      }
    }
  }
  if (c_rnti_ != 0 && options_.c_rnti) {
    on_c_rnti(slot, request);
  }
}

void RaUe::read_rar(int64_t slot, const Bytes& tb) {
  const RarPdu pdu = parse_rar(tb);
  backoff_ms = pdu.backoff_ms.value_or(0);
  for (const Rar& rar : pdu.rars) {
    if (rar.preamble != preamble_ || state_ != State::Rar) {
      continue;
    }
    ++n_rars_;
    EXPECT_EQ(rar.t_a, options_.delay_ta);
    EXPECT_GE(rar.tc_rnti, 0x4601);
    EXPECT_LE(rar.tc_rnti, 0xEFFF);
    // Table 8.2-1: hopping 1, frequency 14, time 4, MCS 4, TPC 3, CSI request 1
    EXPECT_EQ(rar.grant >> 26, 0U);
    const int n_bwp = cell_.phy.carrier_n_rb;
    const int riv_bits = n_bwp == 51 ? 11 : 13;  // ceil(log2(N (N + 1) / 2)): 1326, 5671
    const auto [start, length] =
        rbs_of_riv(static_cast<int>(rar.grant >> 12 & 0x3FFF) & ((1 << riv_bits) - 1), n_bwp);
    const int k2 = static_cast<int>(rar.grant >> 8 & 0xF) + 1;
    const auto mcs = static_cast<uint8_t>(rar.grant >> 4 & 0xF);
    EXPECT_EQ(rar.grant >> 1 & 0x7, 3U);  // 0 dB
    const int64_t at = slot + k2 + 3;
    EXPECT_TRUE(is_ul_slot(at));
    EXPECT_EQ(pusch_bytes(length, mcs), 7U);
    // 8.3: N_T,1 + N_T,2 + 0.5 ms = 25 symbols + 0.5 ms from the end of the PDSCH, which has 14
    // symbols or 6 in the special slot, to the PUSCH, 13.0 us earlier by N_TA,offset
    const double end_us = slot % 10 == 7 ? 6 * 35.68 + 0.52 : 500;
    EXPECT_GE(500.0 * static_cast<double>(at - slot) - end_us - 13.03, 25 * 35.677 + 500);
    tc_rnti_ = rar.tc_rnti;
    has_timing_ = true;      // 5.2
    ul_[0].buffer = msg3();  // TS 38.321 V17.15.0 5.4.2.1: HARQ process 0, whatever it had
    grants_[at] = {.first_rb = start,
                   .n_rb = length,
                   .rv = 0,
                   .mcs = mcs,
                   .rnti = tc_rnti_,
                   .granted_in = slot,
                   .tb = ul_[0].buffer};
    state_ = State::Msg3;
    msg4_decoded_ = false;
    times_.rar = slot;
  }
}

// 5.1.5 with a CCCH SDU in Msg3; 6.1.2, 6.1.3.3
void RaUe::read_msg4(int64_t slot, const Dci10& dci, const phy::DciPdu& pdcch, const Bytes& tb) {
  EXPECT_EQ(dci.dai, 0);
  if (!msg4_decoded_) {
    ASSERT_GE(tb.size(), 10U);
    if (tb[0] != 62 || !std::equal(options_.ccch.begin(), options_.ccch.end(), tb.begin() + 1)) {
      next_attempt(slot);  // it was for another UE
      return;
    }
    // LCID 0: RRCSetup or RRCReject, 1: RRCReestablishment
    EXPECT_LE(tb[7] & 0x3F, 1);
    const bool long_length = (tb[7] & 0x40) != 0;
    const size_t length = long_length ? size_t{tb[8]} << 8 | tb[9] : tb[8];
    const size_t start = long_length ? 10 : 9;
    ASSERT_LE(start + length, tb.size());
    rrc_.assign(tb.begin() + static_cast<ptrdiff_t>(start),
                tb.begin() + static_cast<ptrdiff_t>(start + length));
    EXPECT_TRUE(start + length == tb.size() || tb[start + length] == 63);
    msg4_decoded_ = true;
    c_rnti_ = tc_rnti_;
    state_ = State::Connected;
    times_.resolved = slot;
    if (options_.config != nullptr) {
      configured_from_ = slot + 1 + options_.setup_slots;
      wants_to_send_ = true;
    }
  }
  plan_ack(slot, dci, pdcch, tc_rnti_);
}

// TS 38.321 V17.15.0 5.3.2.2. Every PDSCH whose DCI is received can be decoded.
void RaUe::read_data(const Dci10& dci, const Bytes& tb) {
  DlProcess& process = dl_.at(dci.harq_id);
  if (process.ndi != dci.ndi) {
    process = {.ndi = dci.ndi, .decoded = false};
  }
  if (!process.decoded) {
    delivered.push_back(static_cast<uint32_t>(tb.at(0) << 8 | tb.at(1)));
  }
  process.decoded = true;
}

namespace {
bool is_due(int64_t slot, uint16_t period, uint16_t offset) { return slot % period == offset; }
}  // namespace

// TS 38.213 V17.14.0 9.2.1: with the common PUCCH resources until the UE has a PUCCH-Config
void RaUe::plan_ack(int64_t slot, const Dci10& dci, const phy::DciPdu& pdcch, Rnti rnti) {
  // 8.4: N_T,1 + 0.5 ms = 13 symbols + 0.5 ms after the end of the slot. K1 = value + 1.
  const int64_t at = slot + dci.harq_timing + 1;
  EXPECT_TRUE(is_ul_slot(at));
  EXPECT_GE(500.0 * static_cast<double>(at - slot - 1) - 13.03, 13 * 35.677 + 500);
  // TS 38.213 V17.14.0 9.2.1, row 1 of Table 9.2.1-1: PRB offset 0, shifts {0, 4, 8}, 8 CCEs
  const int r = 2 * pdcch.cce_index / 8 + 2 * dci.pucch_resource;
  const int n_bwp = cell_.phy.carrier_n_rb;
  constexpr std::array<int, 3> kShifts = {0, 4, 8};
  AckSent ack{.rnti = rnti,
              .first_prb = 0,
              .second_prb = 0,
              .cyclic_shift = 0,
              .first_symbol = 12,
              .is_own = false};
  const int place = r / 8 == 0 ? r / 3 : (r - 8) / 3;
  ack.first_prb = r / 8 == 0 ? place : n_bwp - 1 - place;
  ack.second_prb = r / 8 == 0 ? n_bwp - 1 - place : place;
  ack.cyclic_shift = kShifts.at(static_cast<size_t>((r / 8 == 0 ? r : r - 8) % 3));
  if (at >= configured_from_) {
    // 9.2.1, 9.2.3 and 9.2.5.2: the indicator is the place in the first set, or with a CSI report
    // in the same slot in the second one.
    const UeL2Config& config = *options_.config;
    const bool with_csi =
        config.csi.enabled && is_due(at, config.csi.period_slots, config.csi.offset_slots);
    const auto& set = with_csi ? config.pucch.set1 : config.pucch.set0;
    ASSERT_LT(dci.pucch_resource, set.size()) << "no such resource in the UE";
    const PucchResource& resource = config.pucch.resources[set[dci.pucch_resource]];
    ack.first_prb = resource.start_rb;
    ack.second_prb = resource.second_hop_rb;
    ack.first_symbol = resource.start_symbol;
    ack.is_own = true;
  }
  acks_[at] = ack;
  if (rnti == tc_rnti_) {
    times_.ack = at;
  }
}

// TS 38.321 V17.15.0 5.4.2.1 for a grant on the C-RNTI; whether it is for a new transmission
bool RaUe::take_grant(int64_t slot, const Dci00& dci) {
  const int64_t at = slot + dci.time_alloc + 1;
  EXPECT_TRUE(is_ul_slot(at));
  if (const auto other = grants_.find(at);
      other != grants_.end() && other->second.rnti != c_rnti_) {
    return false;  // 5.4.1: with a grant of the RAR in the same slot the UE may take either
  }
  UlProcess& process = ul_.at(dci.harq_id);
  const bool is_new = process.ndi != dci.ndi || process.buffer.empty();
  process.ndi = dci.ndi;
  const uint32_t tb_bytes = pusch_bytes(dci.rb.n_rb, dci.mcs);
  if (is_new) {
    process.buffer.assign(tb_bytes, 0);
    process.buffer.at(0) = 63;  // padding; behind it a number, so that no two are the same
    ++n_pdus_;
    process.buffer.at(1) = static_cast<uint8_t>(n_pdus_ >> 8);
    process.buffer.at(2) = static_cast<uint8_t>(n_pdus_);
  }
  if (options_.drops_wrong_size && process.buffer.size() != tb_bytes) {
    return false;
  }
  grants_[at] = {.first_rb = dci.rb.start,
                 .n_rb = dci.rb.n_rb,
                 .rv = dci.rv,
                 .mcs = dci.mcs,
                 .rnti = c_rnti_,
                 .granted_in = slot,
                 .tb = process.buffer};
  return is_new;
}

// 5.1.5 with the C-RNTI MAC CE in Msg3
void RaUe::on_c_rnti(int64_t slot, const phy::DlSlotRequest& request) {
  bool new_grant = false;
  bool any = false;
  for (const phy::DciPdu& pdu : ul_dcis(request, c_rnti_)) {
    any = true;
    new_grant = take_grant(slot, unpack_0_0(dci_, payload_of(pdu)).value());
  }
  bool ordered = false;
  for (const phy::DciPdu& pdu : dcis(request, c_rnti_)) {
    any = true;
    if (unpack_pdcch_order(dci_, payload_of(pdu))) {
      ordered = true;
    } else {
      const Dci10 dci = unpack_1_0(dci_, payload_of(pdu)).value();
      read_data(dci, receive(cell_, request, c_rnti_, dci.pdsch, Pdsch::Other));
      plan_ack(slot, dci, pdu, c_rnti_);
    }
  }
  if (any) {
    c_rnti_pdcchs.push_back(slot);
  }
  if (state_ == State::Contention && slot < contention_end_ && (new_grant || (any && by_order_))) {
    state_ = State::Connected;
    times_.resolved = slot;
    if (new_grant) {
      times_.ul_grant = slot;
    }
  } else if (ordered && options_.follows_orders &&
             (state_ == State::Idle || state_ == State::Connected || state_ == State::GivenUp)) {
    start(slot + 2, true);  // N_T,2 + 0.5 ms = 0.93 ms, TS 38.213 V17.14.0 8.1
  }
}

std::optional<PuschSent> RaUe::pusch(int64_t slot) {
  const auto found = grants_.find(slot);
  if (found == grants_.end()) {
    return std::nullopt;
  }
  const Grant grant = found->second;
  grants_.erase(found);
  if (!has_timing_) {
    return std::nullopt;
  }
  last_pusch_ = slot;
  if (grant.rnti == c_rnti_ && state_ == State::Connected && slot >= configured_from_) {
    wants_to_send_ = false;
  }
  if (grant.rnti == tc_rnti_ && (state_ == State::Msg3 || state_ == State::Contention)) {
    if (times_.msg3 < 0) {
      times_.msg3 = slot;
    }
    state_ = State::Contention;
    contention_end_ = slot + 1 + kContentionSlots;  // starts or starts again
  }
  return PuschSent{.rnti = grant.rnti,
                   .first_rb = grant.first_rb,
                   .n_rb = grant.n_rb,
                   .rv = grant.rv,
                   .mcs = grant.mcs,
                   .tb = grant.tb,
                   .granted_in = grant.granted_in};
}

std::optional<AckSent> RaUe::ack(int64_t slot) {
  const auto found = acks_.find(slot);
  if (found == acks_.end()) {
    return std::nullopt;
  }
  const AckSent ack = found->second;
  acks_.erase(found);
  last_pucch_ = slot;
  return has_timing_ ? std::optional(ack) : std::nullopt;
}

// After pusch() and ack(): a UE sends one of them in a slot, with all its UCI. A positive SR on the
// resource of a HARQ-ACK changes only its cyclic shift (TS 38.213 V17.14.0 9.2.5.1).
std::optional<PeriodicSent> RaUe::periodic(int64_t slot) {
  if (slot < configured_from_ || slot == last_pusch_) {
    return std::nullopt;
  }
  const UeL2Config& config = *options_.config;
  const bool sr = wants_to_send_ && is_due(slot, config.sr.period_slots, config.sr.offset_slots);
  const bool csi =
      config.csi.enabled && is_due(slot, config.csi.period_slots, config.csi.offset_slots);
  if (sr && times_.first_sr < 0) {
    times_.first_sr = slot;
  }
  if (slot == last_pucch_ || (!sr && !csi)) {
    return std::nullopt;
  }
  const uint8_t id = csi ? config.csi.pucch_resource : config.sr.pucch_resource;
  return PeriodicSent{.rnti = c_rnti_, .sr = sr, .resource = &config.pucch.resources[id]};
}

void RaUe::end_slot(int64_t slot) {
  if ((state_ == State::Rar && slot >= times_.msg1 + kWindowSlots) ||
      (state_ == State::Contention && slot + 1 >= contention_end_)) {
    next_attempt(slot);
  }
}

void RaUe::next_attempt(int64_t slot) {
  std::erase_if(grants_, [this](const auto& grant) { return grant.second.rnti == tc_rnti_; });
  if (state_ == State::Contention) {
    ul_[0].buffer.clear();  // 5.1.5
  }
  if (++attempts_ > options_.max_attempts) {
    state_ = State::GivenUp;
    return;
  }
  const int backoff = backoff_ms.value_or(0);
  // N_T,1 + 0.75 ms until it can send again (TS 38.213 V17.14.0 8.2)
  not_before_ =
      slot + 3 +
      (backoff == 0 ? 0 : static_cast<int>(random_() % static_cast<unsigned>(2 * backoff)));
  state_ = State::Preamble;
}

// --- Cell ---------------------------------------------------------------------------------------

Cell::Cell(int bandwidth_mhz)
    : config(example_cell(bandwidth_mhz)),
      sched(*config, 128),
      broadcast(sched.layout, sched.pdsch, sched.pdcch),
      ra(sched.layout, sched.tbs, sched.pdsch, sched.pdcch, sched.ul, sched.pucch, sched.harq) {
  const Bytes sib1(88, 1);
  broadcast.set_system_info({.index = 0,
                             .period_frames = 0,
                             .window_slots = 0,
                             .at_next_period = false,
                             .sdu = cp.copy(sib1).release()});
}

Cell::~Cell() {
  for (auto& [slot, air] : air_) {
    drop_tbs(air->dl);
  }
}

void Cell::open(uint8_t backoff_index) {
  const rt::RtScope scope;
  ra.set_admission({.ra_enabled = true, .backoff_index = backoff_index});
}

RaUe& Cell::add(RaUe::Options options) {
  ues.push_back(std::make_unique<RaUe>(*config, options, static_cast<uint32_t>(ues.size() + 1)));
  return *ues.back();
}

UeIndex Cell::connect(Rnti c_rnti) {
  auto index = static_cast<UeIndex>(0);
  while (connected_.contains(index)) {
    index = static_cast<UeIndex>(static_cast<uint16_t>(index) + 1);
  }
  connected_[index] = c_rnti;
  UeL2Config& ue = configs_[index];
  if (ue_config != nullptr) {
    ue = *ue_config;
  } else {
    ue = make_test_ue(*config, static_cast<uint8_t>(index));
    ue.sr.enabled = ue.csi.enabled = ue.srs.enabled = false;
  }
  const rt::RtScope scope;
  ra.add_ue(index, c_rnti, {.dl_processes = 16, .ul_processes = 16, .max_tx = 4});
  sched.pucch.set_ue(index, configs_.at(index), &configs_.at(index));
  return index;
}

UeIndex Cell::index_of(Rnti c_rnti) const {
  for (const auto& [index, rnti] : connected_) {
    if (rnti == c_rnti) {
      return index;
    }
  }
  ADD_FAILURE() << "no UE with C-RNTI " << c_rnti;
  return UeIndex{0};
}

void Cell::run_to(int64_t slot) {
  while (now <= slot) {
    step();
  }
}

bool Cell::run_until(const std::function<bool()>& done, int n) {
  for (int i = 0; i < n && !done(); ++i) {
    step();
  }
  return done();
}

size_t Cell::n_events(const std::string& what) const {
  return static_cast<size_t>(
      std::count_if(events.begin(), events.end(), [&](const Event& e) { return e.what == what; }));
}

std::vector<int64_t> Cell::orders(Rnti rnti) const {
  std::vector<int64_t> slots;
  for (const Pdcch& pdcch : pdcchs) {
    if (pdcch.order && pdcch.rnti == rnti) {
      slots.push_back(pdcch.slot);
    }
  }
  return slots;
}

size_t Cell::srb1_bytes(UeIndex ue, SlotPoint) const noexcept {
  const auto found = srb1.find(ue);
  return found == srb1.end() ? 0 : sdu_with_subheader(found->second.size());
}
void Cell::write_srb1(UeIndex ue, SlotPoint, DlPduWriter& writer) noexcept {
  const rt::RtExemption exemption;
  GSTACK_ASSERT(writer.add_sdu(1, srb1.at(ue)));
  srb1.erase(ue);
}

// The tick at the start of slot `now`, then the slot on the air
void Cell::step() {
  take_results();
  for (size_t i = 0; i < commands.size();) {
    if (commands[i].first <= now) {
      const auto command = commands[i].second;
      commands.erase(commands.begin() + static_cast<ptrdiff_t>(i));
      command();
    } else {
      ++i;
    }
  }
  schedule(now + 3);  // dl_lead_slots = 2

  Air none;
  const auto found = air_.find(now);
  Air& air = found == air_.end() ? none : *found->second;
  if (is_dl_slot(slot_point(now))) {
    transmit(now, air);
  }
  if (is_ul_slot(now)) {
    static const phy::UlTtiRequest kNothing{};
    receive(now, air.ul ? *air.ul : kNothing);
  }
  if (found != air_.end()) {
    air_.erase(found);
  }
  for (const auto& ue : ues) {
    ue->end_slot(now);
  }
  ++now;
}

void Cell::take_results() {
  std::vector<Result> due;
  for (size_t i = 0; i < results_.size();) {
    if (results_[i].tick <= now) {
      due.push_back(std::move(results_[i]));
      results_.erase(results_.begin() + static_cast<ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  // ind_ul, ind_tx, ind_rx
  using Type = phy::PhyIndication::Type;
  for (const Result& result : due) {
    const phy::PhyIndication& indication = result.indication;
    if (indication.type == Type::Crc) {
      CrcResult crc{};
      {
        const rt::RtScope scope;
        crc = sched.harq.on_crc(indication.crc);
        ra.on_crc(crc);
      }
      for (Access& access : accesses_) {
        if (access.tc_rnti == indication.crc.rnti && !access.decoded) {
          access.decoded = indication.crc.tb_ok;
          access.heard |= indication.crc.pusch.state == phy::DetState::Present;
          const bool nobody = !access.heard && indication.crc.pusch.state == phy::DetState::Dtx;
          if (access.decoded || nobody || ++access.n_results == 4) {
            access.last_result = now;
          }
        }
      }
    } else if (indication.type == Type::Uci) {
      std::optional<UeIndex> resolved;
      UciResult uci;
      {
        const rt::RtScope scope;
        uci = sched.harq.on_uci(indication.uci);
        resolved = ra.on_uci(uci);
      }
      if (resolved) {
        event("ContentionResolved", connected_.at(*resolved));
      }
      if (uci.sr == UciResult::Sr::Positive) {
        const auto ue = static_cast<UeIndex>(uci.entity->owner().index);
        event("Sr", connected_.at(ue));
        if (std::find(wait_for_grant_.begin(), wait_for_grant_.end(), ue) ==
            wait_for_grant_.end()) {
          wait_for_grant_.push_back(ue);
        }
      }
    } else if (indication.type == Type::Rach) {
      accesses_.push_back({.rach_tick = now,
                           .preamble = indication.rach.preamble_index,
                           .tc_rnti = 0,
                           .last_result = -1,
                           .n_results = 0,
                           .heard = false,
                           .decoded = false});
      const rt::RtScope scope;
      ra.on_rach(indication.rach, indication.slot);
    }
  }
  for (const Result& result : due) {
    if (result.indication.type == Type::Error) {
      const rt::RtScope scope;
      sched.harq.on_error(result.indication.error, result.indication.slot);
    }
  }
  for (const Result& result : due) {
    if (result.indication.type != Type::RxData) {
      continue;
    }
    const RxDataResult data = sched.harq.on_rx_data(result.indication.rx_data);
    if (data.entity == nullptr) {
      continue;
    }
    if (data.entity->owner().kind == HarqOwner::Kind::RandomAccess) {
      take_msg3(data, result.tb);
      continue;
    }
    const auto ue = static_cast<UeIndex>(data.entity->owner().index);
    RandomAccess::Heard heard{};
    {
      const rt::RtScope scope;
      heard = ra.on_pusch(ue);
    }
    received.emplace_back(now, result.indication.rx_data.harq_id);
    event("Pusch", connected_.at(ue));
    if (heard.recovered) {
      event("RadioLinkRecovered", connected_.at(ue));
    }
    if (heard.contention_resolved) {
      event("ContentionResolved", connected_.at(ue));
    }
  }
}

void Cell::take_msg3(const RxDataResult& result, const Bytes& tb) {
  Msg3 msg3{};
  {
    const rt::RtScope scope;
    msg3 = ra.on_msg3(result, tb);
  }
  if (msg3.kind == Msg3::Kind::Useless) {
    event("Useless", 0);
    return;
  }
  if (msg3.kind == Msg3::Kind::CRnti) {
    if (msg3.recovered) {
      event("RadioLinkRecovered", connected_.at(msg3.ue));
    }
    if (msg3.refreshed) {
      connected_.at(msg3.ue) = sched.harq.ue(msg3.ue).rnti();
      event("Refreshed", connected_.at(msg3.ue));
    }
    const Rnti rnti = connected_.at(msg3.ue);
    if (msg3.contention_resolved) {
      event("ContentionResolved", rnti);
    }
    if (msg3.resources_lost) {
      event("UlResourcesLost", rnti);
    }
    event(msg3.answered ? "Answered" : "Unanswered", rnti);
    if (msg3.answered) {
      wait_for_grant_.push_back(msg3.ue);
    }
    return;
  }
  event("UlCcch", msg3.tc_rnti);
  EXPECT_EQ(msg3.ccch.len, 6U);
  const Bytes sdu(tb.begin() + msg3.ccch.offset, tb.begin() + msg3.ccch.offset + msg3.ccch.len);
  const Rnti tc_rnti = msg3.tc_rnti;
  const Reply reply = on_ccch(tc_rnti, sdu);
  if (reply == Reply::Nothing) {
    return;
  }
  commands.emplace_back(now + reply_ticks, [this, tc_rnti, reply] {
    if (reply == Reply::Setup) {
      connect(tc_rnti);
    }
    const L2Command::CcchMessage message{
        .tc_rnti = tc_rnti,
        .release_rnti = reply == Reply::Reject,
        .sdu = cp.copy(Bytes(reply == Reply::Reject ? 4 : setup_bytes, 0x5A)).release()};
    const rt::RtScope scope;
    ra.answer_ccch(message);
  });
}

void Cell::remove(UeIndex ue) {
  std::erase(wait_for_grant_, ue);
  std::erase(uplink, ue);
  std::erase(downlink, ue);
  last_ack_.erase(ue);
  connected_.erase(ue);
  srb1.erase(ue);
  const rt::RtScope scope;
  ra.remove_ue(ue);
  sched.pucch.remove_ue(ue);
}

// L1 has given all results before the ControlResponse; what was not on the air is not sent.
void Cell::stop_cell() {
  for (Result& result : results_) {
    result.tick = now;
  }
  take_results();
  for (auto& [slot, air] : air_) {
    drop_tbs(air->dl);
  }
  air_.clear();
  stopped_ = true;
  wait_for_grant_.clear();
  const rt::RtScope scope;
  sched.harq.on_stopped();
  ra.on_stopped();
  broadcast.on_stopped();
}

size_t Cell::orders_during_ra() const {
  size_t n = 0;
  for (const Pdcch& pdcch : pdcchs) {
    const int64_t tick = pdcch.slot - 3;
    n += static_cast<size_t>(
        pdcch.order && std::any_of(accesses_.begin(), accesses_.end(), [&](const Access& access) {
          return access.tc_rnti != 0 && access.rach_tick <= tick && tick < access.last_result;
        }));
  }
  return n;
}

void Cell::schedule(int64_t slot) {
  if (stopped_) {
    return;
  }
  auto air = std::make_unique<Air>();
  const SlotPoint at = slot_point(slot);
  clear(air->dl, at);
  uint32_t failed = 0;
  {
    const rt::RtScope scope;
    sched.advance(at);
    failed = ra.advance(at);
  }
  for (const auto& [ue, rnti] : connected_) {
    if ((failed >> static_cast<uint16_t>(ue) & 1U) != 0) {
      event("RadioLinkFailure", rnti);
    }
  }
  if (is_dl_slot(at)) {
    if (occupy) {
      occupy(at);
    }
    {
      const rt::RtScope scope;
      broadcast.schedule(at, air->dl);
    }
    const RbMask held = hold_places ? hold_places(at) : RbMask();
    {
      const rt::RtScope scope;
      ra.schedule_dl(at, *this, listening, held, air->dl);
      ra.schedule_msg3_repetition(at, held, air->dl);
    }
    if (grant_held) {
      grant_held(at);
    }
    grant(at, air->dl);
    send_data(at, air->dl);
  }
  if (is_ul_slot(slot)) {
    air->ul.emplace();
    const rt::RtScope scope;
    sched.pucch.build(at, *air->ul);
    ra.add_prach(at, *air->ul);
  }
  air_[slot] = std::move(air);
}

// What the scheduler does, with DCI 0_0: a UE that has sent its C-RNTI gets new data (2.6), then
// come those with UL data.
void Cell::grant(SlotPoint slot, phy::DlSlotRequest& request) {
  const bool answers = !wait_for_grant_.empty();
  const auto next =
      std::find_if(uplink.begin(), uplink.end(), [&](UeIndex ue) { return ra.links().is_up(ue); });
  if (!answers && next == uplink.end()) {
    return;
  }
  HarqEntity& entity = sched.harq.ue(answers ? wait_for_grant_.front() : *next);
  const auto place = sched.pdsch.find_pdcch(slot, SearchSpace::Common, {8, 4});
  const auto opportunity = next_ul_slot(sched.layout, entity, slot, nullptr);
  const auto rb = opportunity
                      ? first_run(sched.ul.pusch_free(opportunity->ul_slot, entity, slot), 14)
                      : std::nullopt;
  const bool repeats = !answers && entity.ul_repeat() != 0;
  if (!place || !rb || (!repeats && entity.ul_free() == 0)) {
    return;
  }
  constexpr uint8_t kMcs = 4;
  HarqTx tx{};
  if (repeats) {
    tx = entity.repeat_ul(*entity.oldest_ul_repeat(), slot, opportunity->ul_slot);
  } else {
    uint32_t free = entity.ul_free();
    if (answers && free != 1) {  // the NDI that the UE has for process 0 may be unknown
      free &= ~1U;
    }
    tx = entity.start_ul(static_cast<uint8_t>(std::countr_zero(free)), slot, opportunity->ul_slot,
                         {.size_bytes = pusch_bytes(rb->n_rb, kMcs),
                          .ldpc_base_graph = 2,
                          .n_cb = 1,
                          .mcs_table = McsTable::Qam64,
                          .mcs = kMcs,
                          .n_rb = rb->n_rb,
                          .n_data_symbols = 11});
  }
  if (answers) {
    wait_for_grant_.erase(wait_for_grant_.begin());
  }
  PuschGrant grant{};
  grant.rank = repeats ? PuschGrant::Rank::Repetition : PuschGrant::Rank::NewData;
  grant.entity = &entity;
  grant.granted_in = slot;
  grant.n_cb = 1;
  grant.pdu.rnti = entity.rnti();
  grant.pdu.harq_id = tx.harq_id;
  grant.pdu.mcs_index = kMcs;
  grant.pdu.new_data = tx.new_data;
  grant.pdu.rv = tx.rv;
  grant.pdu.tb_size_bytes = entity.ul_tb(tx.harq_id).size_bytes;
  grant.pdu.data_scrambling_id = grant.pdu.dmrs_scrambling_id = kPci;
  grant.pdu.dmrs_symbol_mask = 0b1000'1000'0100;
  grant.pdu.freq.type = phy::kFreqAllocRange;
  grant.pdu.freq.start_vrb = rb->start;
  grant.pdu.freq.n_vrb = rb->n_rb;
  grant.pdu.n_symbols = 14;
  sched.ul.add_pusch(opportunity->ul_slot, grant);
  const DciPayload dci = pack_0_0(sched.pdsch.dci(), {.rb = *rb,
                                                      .time_alloc = opportunity->field_0_0,
                                                      .mcs = kMcs,
                                                      .ndi = tx.ndi,
                                                      .rv = tx.rv,
                                                      .harq_id = tx.harq_id,
                                                      .tpc = 1})
                             .value();
  sched.pdcch.add(slot, *place, entity.rnti(), dci, request.ul_dci.pdcch);
}

void Cell::send_data(SlotPoint slot, phy::DlSlotRequest& request) {
  for (const UeIndex ue : downlink) {
    HarqEntity& entity = sched.harq.ue(ue);
    const auto place = sched.pdsch.find_pdcch(slot, SearchSpace::Common, {8, 4});
    const auto ack = place ? sched.pucch.find_common_ack(slot, place->first_cce) : std::nullopt;
    const std::optional<uint8_t> repeated = entity.oldest_dl_repeat();
    const auto last_ack = last_ack_.find(ue);
    if (!ra.links().is_up(ue) || !ack || (!repeated && (!dl_is_new || entity.dl_free() == 0)) ||
        (last_ack != last_ack_.end() && last_ack->second == ack->ul_slot)) {
      continue;
    }
    const auto plan = repeated ? sched.pdsch.plan_repetition(slot, entity.dl_tb(*repeated))
                               : sched.pdsch.plan(slot, 40);
    if (!plan) {
      continue;
    }
    const uint8_t harq_id =
        repeated ? *repeated : static_cast<uint8_t>(std::countr_zero(entity.dl_free()));
    HarqTx tx{};
    if (repeated) {
      tx = entity.repeat_dl(harq_id, slot);
    } else {
      tx = entity.start_dl(harq_id, slot,
                           {.size_bytes = plan->tb_bytes,
                            .ldpc_base_graph = 2,
                            .n_cb = 1,
                            .mcs_table = McsTable::Qam64,
                            .mcs = plan->alloc.mcs,
                            .n_rb = plan->alloc.rb.n_rb,
                            .n_data_symbols = plan->n_data_symbols});
      BufferPtr tb = sched.pdsch.block(plan->tb_bytes);
      ASSERT_TRUE(tb);
      const std::span<uint8_t> bytes = tb.bytes();
      std::fill(bytes.begin(), bytes.end(), uint8_t{0});
      bytes[0] = static_cast<uint8_t>(dl_sent >> 8);
      bytes[1] = static_cast<uint8_t>(dl_sent);
      ++dl_sent;
      entity.set_dl_block(harq_id, std::move(tb));
    }
    last_ack_[ue] = ack->ul_slot;
    sched.pucch.add_common_ack(entity, *ack, harq_id);
    const DciPayload dci = pack_1_0(sched.pdsch.dci(), {.pdsch = plan->alloc,
                                                        .ndi = tx.ndi,
                                                        .rv = tx.rv,
                                                        .harq_id = harq_id,
                                                        .dai = ack->dai,
                                                        .tpc = 1,
                                                        .pucch_resource = ack->pucch_resource,
                                                        .harq_timing = ack->harq_timing})
                               .value();
    sched.pdcch.add(slot, *place, entity.rnti(), dci, request.dl_tti.pdcch);
    sched.pdsch.add(*plan,
                    {.rnti = entity.rnti(), .sib1 = false, .rv = tx.rv, .new_data = tx.new_data},
                    entity.share_dl_block(harq_id), request);
  }
}

void Cell::transmit(int64_t slot, Air& air) {
  for (const auto* list : {&air.dl.dl_tti.pdcch, &air.dl.ul_dci.pdcch}) {
    for (const phy::PdcchPdu& pdcch : *list) {
      for (const phy::DciPdu& dci : pdcch.dci) {
        const bool ul = list == &air.dl.ul_dci.pdcch;
        const bool order =
            !ul &&
            unpack_pdcch_order(css_fallback_dci(*config).value(), payload_of(dci)).has_value();
        pdcchs.push_back({.slot = slot,
                          .rnti = dci.rnti,
                          .ul = ul,
                          .order = order,
                          .aggregation_level = dci.aggregation_level});
      }
    }
  }
  if (!dcis(air.dl, 276).empty()) {
    const auto dci =
        unpack_1_0_ra(css_fallback_dci(*config).value(), payload_of(dcis(air.dl, 276).front()));
    const RarPdu pdu =
        parse_rar(test::receive(*config, air.dl, 276, dci.value().pdsch, Pdsch::Other));
    rar_pdus.push_back({.slot = slot, .backoff_ms = pdu.backoff_ms, .n_rars = pdu.rars.size()});
    for (const Rar& rar : pdu.rars) {
      const auto access = std::find_if(
          accesses_.rbegin(), accesses_.rend(),
          [&](const Access& each) { return each.preamble == rar.preamble && each.tc_rnti == 0; });
      EXPECT_NE(access, accesses_.rend()) << "RAR without a preamble";
      if (access != accesses_.rend()) {
        access->tc_rnti = rar.tc_rnti;
        access->last_result = INT64_MAX;  // until there is one
      }
    }
  }
  if (dl_lost && dl_lost(slot)) {
    phy::PhyIndication indication{};
    indication.type = phy::PhyIndication::Type::Error;
    indication.slot = slot_point(slot);
    indication.error = {.message = phy::MessageId::DlTti,
                        .code = phy::ErrorCode::SlotMissed,
                        .pdu_type = phy::PduType::None,
                        .rnti = 0,
                        .pdu = 0};
    results_.push_back({.tick = slot + 1, .indication = indication, .tb = {}});
  } else {
    for (const auto& ue : ues) {
      ue->on_dl(slot, air.dl);
    }
  }
  drop_tbs(air.dl);
}

void Cell::receive(int64_t slot, const phy::UlTtiRequest& request) {
  // PRACH: one RachEntry for each preamble, however many UEs have chosen it
  std::map<uint8_t, uint16_t> preambles;
  for (const auto& ue : ues) {
    if (const auto preamble = ue->preamble(slot)) {
      preambles[*preamble] = ue->delay_ta();
    }
  }
  std::vector<phy::RachEntry> entries;
  entries.reserve(preambles.size());
  for (const auto& [preamble, ta] : preambles) {
    entries.push_back({.start_symbol = 9,
                       .fd_occasion = 0,
                       .preamble_index = preamble,
                       .timing_advance = ta,
                       .snr_db = 10,
                       .power_dbfs = -30});
  }
  for (const auto& [at, entry] : false_preambles) {
    if (at == slot) {
      entries.push_back(entry);
    }
  }
  if (!request.prach.empty()) {
    EXPECT_EQ(slot % 20, 19);
    EXPECT_EQ(request.prach.size(), 1U);
    EXPECT_EQ(request.prach[0].format, phy::kPrachFormatA2);
    EXPECT_EQ(request.prach[0].start_symbol, 9);
    EXPECT_EQ(request.prach[0].n_occasions_time, 1);
    EXPECT_EQ(request.prach[0].fd_occasion, 0);
    for (const phy::RachEntry& entry : entries) {
      phy::PhyIndication indication{};
      indication.type = phy::PhyIndication::Type::Rach;
      indication.slot = slot_point(slot);
      indication.rach = entry;
      results_.push_back({.tick = slot + 2, .indication = indication, .tb = {}});
    }
  }
  // PRACH has RBs 4 to 15 (ran-protocols.md 2.13). A PUSCH may be on the RBs of the PUCCH band if
  // no PUCCH is there.
  for (const phy::PuschPdu& pusch : request.pusch) {
    const int first = pusch.freq.start_vrb;
    const int end = first + pusch.freq.n_vrb;
    EXPECT_LE(end, config->phy.carrier_n_rb);
    EXPECT_TRUE(request.prach.empty() || end <= 4 || first >= 16);
    for (const phy::PucchPdu& pucch : request.pucch) {
      EXPECT_NE(pucch.rnti, pusch.rnti) << "PUSCH and PUCCH of one UE in slot " << slot;
      for (const int rb : {int{pucch.start_prb}, int{pucch.second_hop_prb}}) {
        EXPECT_FALSE(rb >= first && rb < end) << "PUSCH on the RB of a PUCCH";
      }
    }
  }
  for (const phy::HarqRelease& release : request.harq_release) {  // before the PDUs (phy.md 6.1)
    releases.emplace_back(slot, release);
    std::erase_if(soft_, [&](const auto& process) {
      return process.first.first == release.rnti &&
             (release.harq_mask >> process.first.second & 1U) != 0;
    });
  }
  receive_pusch(slot, request);
  receive_pucch(slot, request);
}

void Cell::receive_pusch(int64_t slot, const phy::UlTtiRequest& request) {
  std::vector<PuschSent> sent;
  for (const auto& ue : ues) {
    if (auto pusch = ue->pusch(slot)) {
      sent.push_back(std::move(*pusch));
    }
  }
  std::vector<bool> heard(sent.size());
  std::vector<bool> used(config->phy.carrier_n_rb);
  for (const phy::PuschPdu& pdu : request.pusch) {
    puschs.emplace_back(slot, pdu);
    for (int rb = pdu.freq.start_vrb; rb < pdu.freq.start_vrb + pdu.freq.n_vrb; ++rb) {
      EXPECT_FALSE(used.at(static_cast<size_t>(rb))) << "RB " << rb << " used twice";
      used.at(static_cast<size_t>(rb)) = true;
    }
    EXPECT_EQ(pdu.start_symbol, 0);
    EXPECT_EQ(pdu.n_symbols, 14);
    EXPECT_EQ(pdu.dmrs_symbol_mask, 0b1000'1000'0100);
    EXPECT_EQ(pdu.data_scrambling_id, kPci);
    EXPECT_EQ(pdu.dmrs_scrambling_id, kPci);

    if (pdu.tb_size_bytes == 7) {  // Msg3; the others are by grant() above
      check_basics(*config, pdu, pdu.mcs_index);
      EXPECT_EQ(pdu.tb_size_bytes, pusch_bytes(pdu.freq.n_vrb, pdu.mcs_index));
      EXPECT_EQ(pdu.freq.type, phy::kFreqAllocRange);
      EXPECT_FALSE(pdu.freq_hopping);
      EXPECT_EQ(pdu.tbs_lbrm_bytes, 0U);
    }
    std::vector<size_t> on_these_rbs;
    for (size_t i = 0; i < sent.size(); ++i) {
      if (sent[i].rnti == pdu.rnti && sent[i].first_rb == pdu.freq.start_vrb &&
          sent[i].n_rb == pdu.freq.n_vrb) {
        EXPECT_EQ(sent[i].rv, pdu.rv);
        EXPECT_EQ(sent[i].mcs, pdu.mcs_index);
        heard[i] = true;
        on_these_rbs.push_back(i);
      }
    }
    phy::PhyIndication indication{};
    indication.type = phy::PhyIndication::Type::Crc;
    indication.slot = slot_point(slot);
    indication.crc.handle = pdu.handle;
    indication.crc.rnti = pdu.rnti;
    indication.crc.harq_id = pdu.harq_id;
    const bool skipped = pusch_skipped && pusch_skipped(pdu, slot);
    indication.crc.pusch.state = skipped                ? phy::DetState::NotProcessed
                                 : on_these_rbs.empty() ? phy::DetState::Dtx
                                                        : phy::DetState::Present;
    bool is_right = true;
    if (!on_these_rbs.empty() && !skipped) {
      const PuschSent& first = sent[on_these_rbs[0]];
      Bytes& soft = soft_[{pdu.rnti, pdu.harq_id}];
      if (pdu.new_data) {
        soft = first.tb;
      }
      EXPECT_TRUE(pdu.tb_size_bytes != 7 || first.tb.size() == 7) << "Msg3 of another size";
      is_right = first.tb.size() == pdu.tb_size_bytes && first.tb == soft;
      if (!is_right) {
        wrong_tbs.emplace_back(first.granted_in, pdu.harq_id);
      }
    }
    indication.crc.tb_ok = (on_these_rbs.size() == 1 || (on_these_rbs.size() > 1 && capture)) &&
                           !skipped && is_right && !(pusch_fails && pusch_fails(pdu, slot));
    const int64_t tick = slot + pusch_ticks(slot);
    results_.push_back({.tick = tick, .indication = indication, .tb = {}});
    if (indication.crc.tb_ok) {
      phy::PhyIndication data{};
      data.type = phy::PhyIndication::Type::RxData;
      data.slot = indication.slot;
      data.rx_data.handle = pdu.handle;
      data.rx_data.rnti = pdu.rnti;
      data.rx_data.harq_id = pdu.harq_id;
      results_.push_back(
          {.tick = tick, .indication = data, .tb = std::move(sent[on_these_rbs[0]].tb)});
    }
  }
  for (size_t i = 0; i < sent.size(); ++i) {
    EXPECT_TRUE(heard[i]) << "nobody listens to the PUSCH of RNTI " << sent[i].rnti;
  }
}

void Cell::receive_pucch(int64_t slot, const phy::UlTtiRequest& request) {
  std::vector<AckSent> sent;
  for (const auto& ue : ues) {
    if (const auto ack = ue->ack(slot)) {
      sent.push_back(*ack);
    }
  }
  std::vector<PeriodicSent> periodic;
  for (const auto& ue : ues) {
    if (const auto uci = ue->periodic(slot)) {
      periodic.push_back(*uci);
    }
  }
  std::vector<bool> heard(sent.size());
  for (const phy::PucchPdu& pdu : request.pucch) {
    phy::PhyIndication indication{};
    indication.type = phy::PhyIndication::Type::Uci;
    indication.slot = slot_point(slot);
    phy::UciEntry& uci = indication.uci;
    uci.handle = pdu.handle;
    uci.rnti = pdu.rnti;
    uci.source = pdu.format == 0 ? phy::UciEntry::Source::PucchF0 : phy::UciEntry::Source::PucchF2;
    if (pdu.harq_bits == 0) {
      const auto from_ue = std::find_if(periodic.begin(), periodic.end(), [&](const auto& each) {
        return each.rnti == pdu.rnti && each.resource->format == pdu.format &&
               each.resource->start_rb == pdu.start_prb &&
               each.resource->start_symbol == pdu.start_symbol;
      });
      const bool is_there = from_ue != periodic.end();
      const phy::DetState state = is_there ? phy::DetState::Present : phy::DetState::Dtx;
      uci.sr.n_bits = pdu.sr_bits;
      uci.sr.detection.state = state;
      uci.csi1.bit_offset = pdu.sr_bits;
      uci.csi1.n_bits = pdu.csi1_bits;
      uci.csi1.detection.state = state;
      uci.payload[0] = is_there && from_ue->sr ? 0x80 : 0;
      results_.push_back({.tick = slot + 2, .indication = indication, .tb = {}});
      continue;
    }
    EXPECT_EQ(pdu.format, 0);
    EXPECT_EQ(pdu.start_symbol, 12);
    EXPECT_EQ(pdu.n_symbols, 2);
    EXPECT_EQ(pdu.harq_bits, 1);
    EXPECT_TRUE(pdu.freq_hopping);
    bool acknowledged = false;
    for (size_t i = 0; i < sent.size(); ++i) {
      if (sent[i].rnti == pdu.rnti && !sent[i].is_own) {
        EXPECT_EQ(sent[i].first_prb, pdu.start_prb);
        EXPECT_EQ(sent[i].second_prb, pdu.second_hop_prb);
        EXPECT_EQ(sent[i].cyclic_shift, pdu.initial_cyclic_shift);
        heard[i] = acknowledged = true;
      }
    }
    acknowledged = acknowledged && !(pucch_lost && pucch_lost(pdu, slot));
    uci.harq.n_bits = 1;
    uci.harq.detection.state = acknowledged ? phy::DetState::Present : phy::DetState::Dtx;
    uci.payload[0] = acknowledged && !(pucch_inverted && pucch_inverted(pdu, slot)) ? 0x80 : 0;
    results_.push_back({.tick = slot + 2, .indication = indication, .tb = {}});
  }
  for (size_t i = 0; i < sent.size(); ++i) {
    EXPECT_TRUE(heard[i] || sent[i].is_own)
        << "nobody listens to the PUCCH of RNTI " << sent[i].rnti;
  }
}

}  // namespace gstack::ran::test
