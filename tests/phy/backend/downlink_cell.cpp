#include "tests/phy/backend/downlink_cell.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::backend {

using vectors::Case;

DownlinkCell::DownlinkCell(std::string name)
    : name_(std::move(name)),
      file_(vectors::VectorFile::open("l1/downlink.vec")),
      config_(cell_of(file_[name_ + "/cell"])) {}

const Case* DownlinkCell::find(const std::string& name) const {
  const auto cases = file_.cases();
  const auto found =
      std::find_if(cases.begin(), cases.end(), [&](const Case& c) { return c.name() == name; });
  return found == cases.end() ? nullptr : &*found;
}

Grid DownlinkCell::state(int64_t slot) const {
  Grid result(config_.carrier_n_rb);
  const SlotPoint point = slot_point(slot);
  const auto add = [&](const Case& c) {
    result.add(c["grid"], static_cast<size_t>(c["first_symbol"].integer()));
  };
  if (point.sfn % 2 != 0) {  // everything has a period of 20 ms
    return result;
  }
  if (point.slot == 0) {
    add(file_[name_ + "/ssb_sfn" + std::to_string(point.sfn)]);
  }
  const std::string prefix = name_ + "/periodic/slot" + std::to_string(point.slot) + "_";
  for (const Case& c : file_.cases()) {
    if (c.name().substr(0, prefix.size()) == prefix) {
      add(c);
    }
  }
  return result;
}

Grid DownlinkCell::grid(uint32_t slot_in_frame) const {
  Grid result(config_.carrier_n_rb);
  result.add(file_[name_ + "/slot" + std::to_string(slot_in_frame) + "/grid"]["grid"], 0);
  return result;
}

void DownlinkCell::fill(Bench& bench, int64_t slot) const {
  const std::string prefix = name_ + "/slot" + std::to_string(slot % kSlotsPerFrame) + "/";
  DlSlotRequest& message = bench.dl(slot);
  if (const Case* const c = find(prefix + "grid"); c == nullptr) {
    throw std::invalid_argument("the file has no such slot");
  }
  for (size_t i = 0; const Case* const c = find(prefix + "pdcch" + std::to_string(i)); ++i) {
    message.dl_tti.pdcch.push_back(pdcch_of(*c));
  }
  for (size_t i = 0; const Case* const c = find(prefix + "ul" + std::to_string(i)); ++i) {
    message.ul_dci.pdcch.push_back(pdcch_of(*c));
  }
  for (uint16_t i = 0; const Case* const c = find(prefix + "pdsch" + std::to_string(i)); ++i) {
    message.dl_tti.pdsch.push_back(pdsch_of(*c, i));
    bench.add_tb(slot, i, (*c)["tb"].packed_bits());
  }
}

void clear(Grid& grid, size_t first_symbol, size_t end_symbol, size_t first_rb, size_t end_rb) {
  for (size_t l = first_symbol; l < end_symbol; ++l) {
    for (size_t k = 12 * first_rb; k < 12 * end_rb; ++k) {
      grid.at(l, k) = 0;
    }
  }
}

void expect_sent(const Bench& bench, int64_t slot, const Grid& expected) {
  SCOPED_TRACE(testing::Message() << "slot " << slot << ", SFN " << slot_point(slot).sfn << '.'
                                  << int{slot_point(slot).slot});
  const auto found = bench.sent().find(slot);
  if (found == bench.sent().end()) {
    ADD_FAILURE() << "the slot has not been sent";
    return;
  }
  const SentSlot& sent = found->second;
  const Carrier& carrier = bench.carrier();
  // Unit power in every subcarrier gives dl_rms_dbfs (docs/phy.md 2.5).
  const double amplitude = kFullScale *
                           amplitude_of_db(static_cast<double>(bench.cell().dl_rms_dbfs)) /
                           std::sqrt(static_cast<double>(expected.width()));
  const uint32_t slot_in_frame = slot_point(slot).slot;
  const std::vector<cf64> ideal = modulate(carrier, slot_in_frame, expected);
  double largest = 0;
  double sum = 0;
  for (size_t i = 0; i < ideal.size(); ++i) {
    const auto error = [&](double value, int16_t sample) {
      return std::abs(std::clamp(amplitude * value, -32'768.0, 32'767.0) - sample);
    };
    const double re = error(ideal[i].real(), sent.samples[i].i);
    const double im = error(ideal[i].imag(), sent.samples[i].q);
    largest = std::max({largest, re, im});
    sum += re * re + im * im;
  }
  // Rounding alone gives 0.5 and 0.29. As much again may come from single precision, but only in
  // single samples: orin-nx.md 7.3 lets a back end differ by one step from another.
  EXPECT_LE(largest, 1.0) << "steps of cs16";
  EXPECT_LE(std::sqrt(sum / static_cast<double>(2 * ideal.size())), 0.35)
      << "steps of cs16, r.m.s.";

  // The decisions of a receiver: closer to the point that was sent than a tenth of the way to the
  // next one of 256QAM, 3 dB below the usual power.
  const Grid received = demodulate(carrier, slot_in_frame, sent.samples);
  const double limit = 0.1 * decision_distance(8) * amplitude_of_db(-3);
  size_t wrong = 0;
  for (size_t l = 0; l < kSymbols; ++l) {
    for (size_t k = 0; k < expected.width(); ++k) {
      wrong += std::abs(received.at(l, k) / amplitude - expected.at(l, k)) > limit ? 1U : 0U;
    }
    if (!expected.is_silent(l)) {
      EXPECT_NE(sent.symbols >> l & 1, 0) << "symbol " << l << " is missing in tx_active_mask";
    }
  }
  EXPECT_EQ(wrong, 0U) << "resource elements with another value";
}

}  // namespace gstack::phy::backend
