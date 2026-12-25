// The life of the UL HARQ records, docs/phy.md 6.1, and the four steps of a Stop, 6.4: an L2 that
// does everything the tables know in random order, while the LDPC decoder keeps its jobs for a
// random time. A model of the tables, written from the document, says what has to come of it. It
// also counts which of their cells the test has seen.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <optional>
#include <ostream>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/metrics/metrics.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/processor_ul/uplink_rig.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::kCell;
using test::SlotSignal;
using test::UplinkRig;
using Control = L1Control::Type;

ConfigRequest cell_of_test() {
  ConfigRequest cell = backend::make_cell({.n_rb = 51, .offset_to_carrier = 5});
  cell.max_ue = 4;
  return cell;
}

// What comes out of ind_ul, without the measured values.
struct Outcome {
  enum class Type : uint8_t { Uci, Crc, Data, Error } type;
  uint32_t handle;
  DetState state = DetState::NotProcessed;  // Crc
  bool tb_ok = false, deadline_hit = false;
  ErrorCode code = ErrorCode::Ok;  // Error
  friend bool operator==(const Outcome&, const Outcome&) = default;
};
std::ostream& operator<<(std::ostream& out, const Outcome& o) {
  constexpr std::array<const char*, 4> kNames = {"Uci", "Crc", "Data", "Error"};
  return out << kNames.at(static_cast<size_t>(o.type)) << '(' << o.handle << ", state "
             << static_cast<int>(o.state) << ", ok " << o.tb_ok << ", late " << o.deadline_hit
             << ", code " << static_cast<int>(o.code) << ')';
}

// What the UE sends.
enum class Signal : uint8_t { Nothing, Dmrs, Data };

// The processes of the test. Each has resource blocks of its own and always the same TB, coded so
// low that every redundancy version alone is enough.
constexpr size_t kProcesses = 8;
struct Process {
  uint16_t rnti;
  uint8_t harq_id;
};
constexpr Process process(size_t p) {
  return {static_cast<uint16_t>(0x4601 + p / 2), static_cast<uint8_t>(3 + p % 2)};
}

PuschPdu pdu_of(size_t p) {
  PuschPdu pdu = test::make_pdu({.start_vrb = static_cast<uint16_t>(6 * p),
                                 .n_rb = 6,
                                 .qam_order = 2,
                                 .code_rate_x10240 = 1'200,
                                 .uci = {static_cast<uint16_t>(p % 3), 0, 0, 9, 6, 6, 3}});
  pdu.rnti = process(p).rnti;
  pdu.harq_id = process(p).harq_id;
  return pdu;
}

class Waveforms {
 public:
  explicit Waveforms(const ConfigRequest& cell) : signal_(cell) {
    std::mt19937_64 random(7);
    for (size_t p = 0; p < kProcesses; ++p) {
      tbs_.push_back(test::random_tb(random, pdu_of(p)));
    }
  }
  const std::vector<uint8_t>& tb(size_t p) const { return tbs_.at(p); }

  const std::vector<cf32>& get(size_t p, uint8_t rv, uint8_t slot, bool with_data) {
    std::vector<cf32>& samples = samples_[{p, rv, slot, with_data}];
    if (samples.empty()) {
      PuschPdu pdu = pdu_of(p);
      pdu.rv = rv;
      std::mt19937_64 random(p);
      test::SentPusch sent =
          test::transmit(kCell, slot, pdu, tbs_[p], test::random_uci(random, pdu.uci));
      if (!with_data) {
        for (const test::SentElement& element : sent.elements) {
          sent.grid.symbol(0, element.l)[element.k] = {};
        }
      }
      samples = signal_.modulate(slot, sent.grid);
    }
    return samples;
  }

 private:
  SlotSignal signal_;
  std::vector<std::vector<uint8_t>> tbs_;
  std::map<std::tuple<size_t, uint8_t, uint8_t, bool>, std::vector<cf32>> samples_;
};

// --- The tables ----------------------------------------------------------------------------------

enum class Event : uint8_t {
  NewData,         // PUSCH detected, new_data = true
  Retransmission,  // PUSCH detected, new_data = false
  DtxOfNewData,
  DtxOfRetransmission,
  NoBlockForNewData,  // the PUSCH was detected, and tb_ul is empty
  NoBlockForRetransmission,
  Release,
  UnreceivedNewData,  // late request, lost samples, wrong format
  UnreceivedRetransmission,
  OtherTb,  // a retransmission of another size
  Stop,
};
constexpr size_t kEvents = 11;
enum class Column : uint8_t { NoRecord, Idle, Decoding };

class Model {
 public:
  explicit Model(size_t n_blocks) : n_blocks_(n_blocks) {}

  struct Pdu {
    PuschPdu pdu;
    size_t p;
    Signal signal;
    bool is_other_tb = false;
  };

  // --- What happens, in the order in which l1-ul meets it. expected() grows.

  void release(const HarqRelease& release) {
    for (size_t p = 0; p < kProcesses; ++p) {
      if (process(p).rnti == release.rnti && (release.harq_mask >> process(p).harq_id & 1) != 0) {
        see(Event::Release, p);
        drop(p);
      }
    }
  }

  void close(const std::vector<Pdu>& pdus) {
    for (const Pdu& x : pdus) {
      see(x.pdu.new_data ? Event::UnreceivedNewData : Event::UnreceivedRetransmission, x.p);
      close(x);
    }
  }

  // accepts: whether the iteration plan takes the TBs; n_refused: so many jobs the decoder refuses.
  void receive(const std::vector<Pdu>& pdus, int64_t due, bool accepts, size_t n_refused) {
    std::vector<Pdu> found;
    std::set<size_t> named;
    for (const Pdu& x : pdus) {
      if (!named.insert(x.p).second) {  // only the first PUSCH that names a process gets it
        ++n_repeated_;
        expect_error(x, ErrorCode::InvalidPdu);
        expect_not_processed(x);
        continue;
      }
      if (is_refused(x)) {
        see(x.is_other_tb != records_[x.p].is_other_tb ? Event::OtherTb : Event::Retransmission,
            x.p);
        expect_error(x, ErrorCode::InvalidPdu);
        close(x);
        continue;
      }
      if (x.pdu.uci.harq_bits != 0) {
        expected_.push_back({.type = Outcome::Type::Uci, .handle = x.pdu.handle});
      }
      if (x.signal == Signal::Nothing) {
        see(x.pdu.new_data ? Event::DtxOfNewData : Event::DtxOfRetransmission, x.p);
        if (x.pdu.new_data) {
          drop(x.p);
        }
        expect_crc(x.pdu.handle, DetState::Dtx);
      } else {
        found.push_back(x);
      }
    }
    for (const Pdu& x : found) {
      Record& record = records_[x.p];
      // What the table says about the record before its block is known.
      const Column column = record.state;
      if (x.pdu.new_data) {
        drop(x.p);
      }
      if (record.state == Column::NoRecord) {
        record = {.state = Column::Idle, .is_other_tb = x.is_other_tb};
      }
      const bool has_block = record.has_block || n_used_ < n_blocks_;
      see(x.pdu.new_data ? (has_block ? Event::NewData : Event::NoBlockForNewData)
                         : (has_block ? Event::Retransmission : Event::NoBlockForRetransmission),
          column);
      record.has_data = record.has_data || x.signal == Signal::Data;
      record.n_noise += x.signal == Signal::Data ? 0 : 1;
      record.history += (x.signal == Signal::Data ? " data " : " noise ") +
                        std::to_string(x.pdu.handle) + " rv " + std::to_string(x.pdu.rv) +
                        (x.is_other_tb ? " other" : "");
      if (!has_block) {
        expect_error(x, ErrorCode::PoolExhausted);
        expect_crc(x.pdu.handle, DetState::Present);
        continue;
      }
      n_used_ += record.has_block ? 0 : 1;
      record.has_block = true;
      const bool is_submitted = accepts && jobs_.size() + done_.size() < kMaxLdpcJobs;
      if (!is_submitted || n_refused != 0) {
        n_refused -= is_submitted ? 1 : 0;
        expect_crc(x.pdu.handle, DetState::Present, false, true);
        continue;
      }
      record.state = Column::Decoding;
      jobs_.push_back({.p = x.p, .handle = x.pdu.handle, .due = due, .is_detached = false});
    }
  }

  // The decoder has finished a job; was_tried: its code block has started. l1-ul reports first what
  // is due first, else in this order.
  void finish(size_t job, bool is_right, bool was_tried) {
    Job done = jobs_.at(job);
    done.is_right = is_right;
    done.was_tried = was_tried;
    jobs_.erase(jobs_.begin() + static_cast<ptrdiff_t>(job));
    done_.push_back(done);
  }
  void collect() {
    std::ranges::stable_sort(done_, {}, &Job::due);
    for (const Job& job : done_) {
      if (job.is_detached) {
        --n_used_;
        expect_crc(job.handle, DetState::NotProcessed);
        continue;
      }
      Record& record = records_[job.p];
      // Much noise covers the data; then either result is possible.
      constexpr int kMuchNoise = 8;
      if (job.was_tried && !record.has_data && job.is_right) {
        ++n_false_alarms_;  // the CRC has 16 bits
      } else if (job.is_right || record.n_noise < kMuchNoise) {
        EXPECT_EQ(job.is_right, job.was_tried && record.has_data)
            << "soft bits of PDU " << job.handle << ", transmissions:" << record.history;
      }
      expect_crc(job.handle, DetState::Present, job.is_right, !job.was_tried);
      if (job.is_right) {
        expected_.push_back({.type = Outcome::Type::Data, .handle = job.handle});
        record = {};  // the block goes to L2
      } else {
        record.state = Column::Idle;
      }
    }
    done_.clear();
  }

  void stop() {
    collect();
    for (size_t p = 0; p < kProcesses; ++p) {
      see(Event::Stop, p);
      drop(p);
    }
  }

  void take_back_block() { --n_used_; }  // from L2

  // --- What the test compares

  std::vector<Outcome> take_expected() { return std::exchange(expected_, {}); }
  size_t used_blocks() const { return n_used_; }
  size_t n_jobs() const { return jobs_.size(); }
  bool is_detached(size_t job) const { return jobs_.at(job).is_detached; }
  size_t n_false_alarms() const { return n_false_alarms_; }
  size_t n_repeated() const { return n_repeated_; }

  using Coverage = std::array<std::array<size_t, 3>, kEvents>;
  const Coverage& coverage() const { return coverage_; }

 private:
  struct Record {
    Column state = Column::NoRecord;
    bool has_data = false;  // in the soft buffer, not only noise
    int n_noise = 0;        // transmissions without data
    std::string history{};
    bool has_block = false;
    bool is_other_tb = false;
  };
  struct Job {
    size_t p;
    uint32_t handle;
    int64_t due;
    bool is_detached;
    bool is_right = false, was_tried = false;
  };

  void see(Event event, Column column) {
    ++coverage_.at(static_cast<size_t>(event)).at(static_cast<size_t>(column));
  }
  void see(Event event, size_t p) { see(event, records_[p].state); }

  bool is_refused(const Pdu& x) const {
    const Record& record = records_[x.p];
    return !x.pdu.new_data &&
           (record.state == Column::Decoding ||
            (record.state == Column::Idle && x.is_other_tb != record.is_other_tb));
  }
  // The process goes on without its record.
  void drop(size_t p) {
    Record& record = records_[p];
    if (record.state == Column::Decoding) {
      // Also a job that has ended is cancelled as long as l1-ul has not looked at it.
      for (std::vector<Job>* const list : {&jobs_, &done_}) {
        for (Job& job : *list) {
          job.is_detached = job.is_detached || job.p == p;
        }
      }
    } else if (record.has_block) {
      --n_used_;
    }
    record = {};
  }
  void close(const Pdu& x) {
    if (x.pdu.new_data) {
      drop(x.p);
    }
    expect_not_processed(x);
  }
  void expect_not_processed(const Pdu& x) {
    if (x.pdu.uci.harq_bits != 0) {
      expected_.push_back({.type = Outcome::Type::Uci, .handle = x.pdu.handle});
    }
    expect_crc(x.pdu.handle, DetState::NotProcessed);
  }
  void expect_error(const Pdu& x, ErrorCode code) {
    expected_.push_back({.type = Outcome::Type::Error, .handle = x.pdu.handle, .code = code});
  }
  void expect_crc(uint32_t handle, DetState state, bool tb_ok = false, bool deadline_hit = false) {
    expected_.push_back({.type = Outcome::Type::Crc,
                         .handle = handle,
                         .state = state,
                         .tb_ok = tb_ok,
                         .deadline_hit = deadline_hit});
  }

  const size_t n_blocks_;
  std::array<Record, kProcesses> records_;
  std::vector<Job> jobs_, done_;
  size_t n_used_ = 0;  // blocks of tb_ul
  std::vector<Outcome> expected_;
  size_t n_false_alarms_ = 0, n_repeated_ = 0;
  Coverage coverage_{};
};

// --- L2, the UEs and the decoder -----------------------------------------------------------------

class Player {
 public:
  Player(Waveforms& waveforms, uint32_t seed, uint32_t n_blocks)
      : waveforms_(waveforms),
        rig_(cell_of_test(), {.tb_ul_blocks = n_blocks}),
        signal_(rig_.cell()),
        model_(n_blocks),
        random_(seed) {
    rig_.set_time(20, 0);
    rig_.start();
  }

  const Model& model() const { return model_; }
  double false_alarm_rate() const {
    return static_cast<double>(n_noise_) / static_cast<double>(n_silent_);
  }
  uint32_t pick(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(random_); }

  // How often the decoder ends a job, 1 in n chances.
  void set_pace(uint32_t n) { pace_ = n; }

  // The two UL slots of a period.
  void run_period() {
    period_ += 10;
    if (pick(8) == 0) {
      rig_.decoder().set_fits([](auto&&...) { return false; });
      accepts_ = false;
    }
    struct Slot {
      int64_t number;
      UlTtiRequest request;
      std::vector<Model::Pdu> pdus;
      enum class Fate : uint8_t { Received, Lost, Late, Malformed } fate;
    };
    std::array<Slot, 2> slots{};
    for (size_t i = 0; i < 2; ++i) {
      Slot& slot = slots[i];
      slot.number = period_ + 8 + static_cast<int64_t>(i);
      slot.request = make_request(slot.number, slot.pdus);
      const uint32_t fate = pick(16);
      slot.fate = fate == 0   ? Slot::Fate::Lost
                  : fate == 1 ? Slot::Fate::Late
                  : fate == 2 ? Slot::Fate::Malformed
                              : Slot::Fate::Received;
      if (slot.fate == Slot::Fate::Malformed) {
        slot.request.pusch_due = slot_point(slot.number + 1);
      }
    }
    rig_.set_time(period_ + 6, 0);
    for (Slot& slot : slots) {
      if (slot.fate != Slot::Fate::Late) {
        rig_.write(slot.request);
      }
    }
    // Without a PUSCH the due tick has no meaning.
    const auto is_received = [](const Slot& slot) {
      return slot.fate == Slot::Fate::Received ||
             (slot.fate == Slot::Fate::Malformed && slot.request.pusch.empty());
    };
    const auto close = [this](const Slot& slot) {
      for (const HarqRelease& release : slot.request.harq_release) {
        model_.release(release);
      }
      model_.close(slot.pdus);
    };
    bool is_second_closed = false;
    for (Slot& slot : slots) {
      rig_.set_time(slot.number + 1, 0);
      rig_.put_samples(slot.number, air(slot.number, slot.pdus));
      rig_.tell_slot(slot.number, slot.fate == Slot::Fate::Lost ? 700 : 0);
      finish_jobs();  // before l1-ul looks at the slot
      const size_t n_refused = pick(12) == 0 ? 1 : 0;
      rig_.decoder().refuse(n_refused);
      observe();
      rig_.decoder().refuse(0);
      if (is_received(slot)) {
        for (const HarqRelease& release : slot.request.harq_release) {
          model_.release(release);
        }
        find_false_alarms(slot.pdus);
        model_.receive(slot.pdus, slot.number + 5, accepts_, n_refused);
      } else if (slot.fate == Slot::Fate::Lost ||
                 (slot.fate == Slot::Fate::Malformed && !is_second_closed)) {
        close(slot);
      }
      // The request of the second slot is looked for when the first one is complete, unless that
      // had none itself.
      if (&slot == &slots[0] && (is_received(slot) || slot.fate == Slot::Fate::Lost) &&
          slots[1].fate == Slot::Fate::Malformed && !is_received(slots[1])) {
        model_.collect();
        close(slots[1]);
        is_second_closed = true;
      }
      compare();
    }
    for (Slot& slot : slots) {
      if (slot.fate == Slot::Fate::Late) {
        rig_.write(slot.request);
        close(slot);
        check();
      }
    }
    for (int i = 0; i < 4; ++i) {
      finish_jobs();
      check();
    }
    drop_data(4);
    rig_.decoder().set_fits({});
    accepts_ = true;
  }

  // docs/phy.md 6.4: the answer comes when the last job has ended, and then nothing is held.
  void stop() {
    finish_jobs();
    if (pick(2) == 0) {
      check();  // else the completions wait in the executor when the Stop comes
    }
    rig_.control(Control::Stop);
    model_.stop();
    check();
    while (model_.n_jobs() != 0) {
      EXPECT_TRUE(rig_.take_answers().empty()) << "with " << model_.n_jobs() << " jobs";
      EXPECT_TRUE(model_.is_detached(0));
      finish_one();
      check();
    }
    EXPECT_EQ(rig_.take_answers(), std::vector<Control>{Control::Stop});
    drop_data(1);
    EXPECT_EQ(rig_.used_blocks(), 0U);
    rig_.start();
  }

 private:
  UlTtiRequest make_request(int64_t slot, std::vector<Model::Pdu>& pdus) {
    UlTtiRequest request = UplinkRig::request(slot);
    if (pick(3) == 0) {
      request.harq_release.push_back(
          {.rnti = process(pick(kProcesses)).rnti,
           .harq_mask = static_cast<uint16_t>((1 + pick(3)) << process(0).harq_id)});
    }
    std::array<size_t, kProcesses> order{};
    for (size_t p = 0; p < kProcesses; ++p) {
      order[p] = p;
    }
    std::shuffle(order.begin(), order.end(), random_);
    const size_t n = pick(kProcesses);
    for (size_t i = 0; i < n; ++i) {
      Model::Pdu x{.pdu = pdu_of(order[i]), .p = order[i], .signal = Signal::Data};
      const uint32_t signal = pick(8);
      x.signal = signal == 0 ? Signal::Nothing : signal <= 3 ? Signal::Dmrs : Signal::Data;
      add(request, pdus, x);
      if (pick(10) == 0 && pdus.size() < kMaxPusch) {  // the same process once more
        add(request, pdus, x);
      }
    }
    return request;
  }
  void add(UlTtiRequest& request, std::vector<Model::Pdu>& pdus, Model::Pdu x) {
    if (pdus.size() == kMaxPusch) {
      return;
    }
    x.pdu.handle = ++handle_;
    x.pdu.new_data = pick(2) == 0;
    x.pdu.rv = static_cast<uint8_t>(pick(4));
    if (!pdus.empty() && pdus.back().p == x.p) {  // the UE sends only once
      x.pdu.rv = pdus.back().pdu.rv;
      x.signal = pdus.back().signal;
    }
    if (!x.pdu.new_data && pick(12) == 0) {
      x.is_other_tb = true;
      x.pdu.tb_size_bytes += 8;
      // Without a record it would be a TB like any other, but not the one on the air.
      x.signal = Signal::Dmrs;
      for (Model::Pdu& other : pdus) {
        other.signal = other.p == x.p ? Signal::Dmrs : other.signal;
      }
    }
    request.pusch.push_back(x.pdu);
    pdus.push_back(x);
    by_handle_[x.pdu.handle] = x.p;
  }

  std::vector<cs16> air(int64_t slot, const std::vector<Model::Pdu>& pdus) {
    signal_.clear();
    std::set<size_t> sent;
    for (const Model::Pdu& x : pdus) {
      if (x.signal != Signal::Nothing && sent.insert(x.p).second) {
        signal_.add(waveforms_.get(x.p, x.pdu.rv, slot_point(slot).slot, x.signal == Signal::Data));
      }
    }
    // One transmission with data has to outweigh several that consist of DM-RS and noise. With less
    // noise its LLRs would only reach their limit.
    return signal_.receive(10, static_cast<uint64_t>(slot));
  }

  void finish_jobs() {
    for (size_t left = model_.n_jobs(); left != 0; --left) {
      if (pick(pace_) == 0) {
        finish_one();
      }
    }
  }
  void finish_one() {
    ASSERT_EQ(rig_.decoder().jobs().size(), model_.n_jobs());
    const size_t job = pick(static_cast<uint32_t>(model_.n_jobs()));
    const bool was_tried = pick(6) != 0;  // else the deadline was too close
    const bool is_right = rig_.decoder().finish(job, was_tried ? kMaxCb : 0);
    model_.finish(job, is_right, was_tried);
  }

  // Lets L1 work and compares everything that comes out. l1-ul takes a slot first and then the
  // completions; the model has done the same, slot by slot.
  void check() {
    observe();
    compare();
  }
  void observe() {
    rig_.run();
    outcomes_.clear();
    for (const PhyIndication& x : rig_.take_ul()) {
      outcomes_.push_back(outcome_of(x));
    }
    static_cast<void>(rig_.take_rx());
  }
  void compare() {
    model_.collect();
    ASSERT_EQ(outcomes_, model_.take_expected());
    ASSERT_EQ(rig_.used_blocks(), model_.used_blocks());
  }
  // L1 takes noise for a PUSCH in 1 % of all cases, docs/phy.md 3.3.
  void find_false_alarms(std::vector<Model::Pdu>& pdus) {
    for (Model::Pdu& x : pdus) {
      if (x.signal != Signal::Nothing) {
        continue;
      }
      ++n_silent_;
      const bool is_silent = std::ranges::any_of(outcomes_, [&](const Outcome& outcome) {
        return outcome.type == Outcome::Type::Crc && outcome.handle == x.pdu.handle &&
               outcome.state != DetState::Present;
      });
      if (!is_silent) {
        ++n_noise_;
        x.signal = Signal::Dmrs;
      }
    }
  }

  Outcome outcome_of(const PhyIndication& x) {
    switch (x.type) {
      case PhyIndication::Type::Uci:
        return {.type = Outcome::Type::Uci, .handle = x.uci.handle};
      case PhyIndication::Type::Crc:
        return {.type = Outcome::Type::Crc,
                .handle = x.crc.handle,
                .state = x.crc.pusch.state,
                .tb_ok = x.crc.tb_ok,
                .deadline_hit = x.crc.deadline_hit};
      case PhyIndication::Type::RxData: {
        data_.push_back(BufferPtr::adopt(x.rx_data.tb));
        const std::span<const uint8_t> bytes = data_.back().bytes();
        const std::vector<uint8_t>& sent = waveforms_.tb(by_handle_.at(x.rx_data.handle));
        n_wrong_tbs_ += std::equal(bytes.begin(), bytes.end(), sent.begin(), sent.end()) ? 0U : 1U;
        EXPECT_LE(n_wrong_tbs_, model_.n_false_alarms());
        return {.type = Outcome::Type::Data, .handle = x.rx_data.handle};
      }
      case PhyIndication::Type::Error:
        return {.type = Outcome::Type::Error, .handle = x.error.pdu, .code = x.error.code};
      default:
        ADD_FAILURE() << "not an indication of ind_ul";
        return {};
    }
  }
  // L2 gives back what it has, or each TB with a chance of 1 in n.
  void drop_data(uint32_t n) {
    for (size_t i = data_.size(); i-- > 0;) {
      if (pick(n) == 0) {
        data_.erase(data_.begin() + static_cast<ptrdiff_t>(i));
        model_.take_back_block();
      }
    }
  }

  Waveforms& waveforms_;
  UplinkRig rig_;
  SlotSignal signal_;
  Model model_;
  std::mt19937 random_;
  int64_t period_ = 20;
  uint32_t handle_ = 0;
  uint32_t pace_ = 3;
  bool accepts_ = true;
  std::map<uint32_t, size_t> by_handle_;
  std::vector<BufferPtr> data_;  // of L2
  size_t n_wrong_tbs_ = 0;
  std::vector<Outcome> outcomes_;
  size_t n_silent_ = 0, n_noise_ = 0;
};

// --- The tests -----------------------------------------------------------------------------------

// Four pieces, so that they can run at the same time.
class RecordTable : public testing::TestWithParam<uint32_t> {};
INSTANTIATE_TEST_SUITE_P(Seeds, RecordTable, testing::Range(1U, 5U));

TEST_P(RecordTable, HoldsForEveryOrderOfEvents) {
  const uint32_t seed = GetParam();
  Waveforms waveforms(cell_of_test());
  // Few blocks: tb_ul is empty again and again. The jobs of a slow decoder pile up.
  Player player(waveforms, seed, seed % 2 == 0 ? 6 : 24);
  for (int life = 0; life < 12; ++life) {
    player.set_pace(std::array<uint32_t, 4>{1, 3, 10, 60}.at(player.pick(4)));
    const uint32_t periods = 2 + player.pick(30);
    for (uint32_t i = 0; i < periods; ++i) {
      ASSERT_NO_FATAL_FAILURE(player.run_period());
      ASSERT_FALSE(testing::Test::HasFailure()) << "life " << life << ", period " << i;
    }
    ASSERT_NO_FATAL_FAILURE(player.stop());
  }
  EXPECT_LE(player.model().n_false_alarms(), 2U);
  EXPECT_LE(player.false_alarm_rate(), 0.05);
  EXPECT_GT(player.model().n_repeated(), 0U);

  constexpr std::array<const char*, kEvents> kNames = {"new data",
                                                       "retransmission",
                                                       "DTX of new data",
                                                       "DTX of retransmission",
                                                       "no block, new",
                                                       "no block, again",
                                                       "HarqRelease",
                                                       "not received, new",
                                                       "not received, again",
                                                       "another TB",
                                                       "Stop"};
  const Model::Coverage& coverage = player.model().coverage();
  for (size_t e = 0; e < kEvents; ++e) {
    std::printf("%-20s %6zu %6zu %6zu\n", kNames[e], coverage[e][0], coverage[e][1],
                coverage[e][2]);
    const auto event = static_cast<Event>(e);
    const bool needs_empty_pool =
        event == Event::NoBlockForNewData || event == Event::NoBlockForRetransmission;
    for (size_t column = 0; column < 3; ++column) {
      // A retransmission while the process is decoded is refused before anybody looks for it, and
      // one of another size needs a record.
      const bool is_impossible =
          ((event == Event::NoBlockForRetransmission || event == Event::DtxOfRetransmission) &&
           column == 2) ||
          (event == Event::OtherTb && column == 0);
      if (!is_impossible && !(needs_empty_pool && seed % 2 != 0)) {
        EXPECT_GT(coverage[e][column], 0U) << kNames[e] << ", column " << column;
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
