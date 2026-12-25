#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/signal.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {

// A cell of l1/downlink.vec: its configuration, what it sends without a message, and the messages
// and signals of the slots in the file.
class DownlinkCell {
 public:
  explicit DownlinkCell(std::string name);

  const ConfigRequest& config() const noexcept { return config_; }
  uint32_t other_mib() const {
    return static_cast<uint32_t>(file_[name_ + "/cell"]["other_mib"].integer());
  }

  // The SSB and the periodic CSI-RS of a slot. The file has the SSBs of a few frames.
  Grid state(int64_t slot) const;
  // All signals of slot N of the file, the state included.
  Grid grid(uint32_t slot_in_frame) const;
  // Adds the PDUs and TBs of slot N of the file to the message for a slot with this number.
  void fill(Bench& bench, int64_t slot) const;

 private:
  const vectors::Case* find(const std::string& name) const;

  std::string name_;
  vectors::VectorFile file_;
  ConfigRequest config_;
};

// Compares what L1 has sent in a slot with the reference: sample by sample, and what a receiver
// would see in every resource element.
void expect_sent(const Bench& bench, int64_t slot, const Grid& expected);

// Sets a rectangle of the grid to 0: what is not sent any more.
void clear(Grid& grid, size_t first_symbol, size_t end_symbol, size_t first_rb, size_t end_rb);

}  // namespace gstack::phy::backend
