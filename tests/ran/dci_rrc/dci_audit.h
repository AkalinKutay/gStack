#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ran/api/config.h"
#include "ran/api/ue_config.h"
#include "ran/mac/dci/dci_sizes.h"
#include "tests/ran/dci_rrc/asn1_tree.h"

namespace gstack::ran::test {

// What the UE has of the dedicated configuration, with the names of TS 38.331
namespace audit {

struct Alloc {
  long slot_offset = 0;  // K0 | K2
  long start = 0, length = 0;
  friend bool operator==(const Alloc&, const Alloc&) = default;
};
using Allocs = std::vector<Alloc>;
struct Pdsch {
  int dmrs_type = 0;  // 0: no DMRS configuration for mapping type A
  bool vrb_interleaver = false, dynamic_bundling = false;
  std::string mcs_table;         // empty: 64QAM
  std::optional<Allocs> allocs;  // nullopt: the list of SIB1 holds
};
struct Pusch {
  int dmrs_type = 0;
  bool codebook = false, hopping = false, semi_static_beta_offsets = false;
  std::string mcs_table;
  std::optional<Allocs> allocs;
};
struct SearchSpace {
  long coreset = 0;
  bool fallback = false;     // 0_0 and 1_0
  bool ue_specific = false;  // false: common
};
struct Dedicated {
  std::optional<Pdsch> pdsch;
  std::optional<Pusch> pusch;
  std::vector<long> harq_timings;                // dl-DataToUL-ACK
  std::map<long, std::vector<long>> pucch_sets;  // PUCCH resource set: its resources
  std::string harq_codebook;                     // pdsch-HARQ-ACK-Codebook
  int csi_request_bits = 0;                      // reportTriggerSize
  std::map<long, bool> tci_present;              // CORESET: tci-PresentInDCI
  std::map<long, SearchSpace> spaces;
  std::map<long, std::vector<long>> srs_sets;  // of usage codebook: its resources
  std::map<long, std::string> srs_resources;   // nrofSRS-Ports
};

}  // namespace audit

// The DCI fields that a UE works out from the RRC messages it has received, and from nothing else,
// by TS 38.212 V17.13.0 7.3.1. If the sizes differ from dci_sizes() by one bit, the UE decodes no
// DCI; if a list behind a field differs from the one ran-slot has, it follows another DCI.
//
//   DciAudit audit(encode_mib(cell).value(), encode_sib1(cell, {}).value());
//   audit.on_setup(octets);
//   EXPECT_TRUE(audit.agrees(cell, ue));  // after every message
//
// agrees() also fails for good once a message had a parameter that 7.3.1 names and that the gNB is
// not to configure (dci_sizes.h).
class DciAudit {
 public:
  // mib: as phy::SsbPdu.mib; sib1: BCCH-DL-SCH-Message
  DciAudit(uint32_t mib, std::span<const uint8_t> sib1);

  void on_setup(std::span<const uint8_t> dl_ccch);
  // The UE releases the configuration of the cell (TS 38.331 V17.18.0 5.3.7.2).
  void on_reestablishment() { dedicated_ = {}; }
  // The UE releases the resources for SR, CSI and SRS, but not the SRS resource sets (TS 38.331
  // V17.18.0 5.3.12). No DCI depends on SR and CSI.
  void on_ul_resources_lost() { dedicated_.srs_resources.clear(); }
  void on_reconfiguration(std::span<const uint8_t> dl_dcch);

  // The configuration that ran-slot gets together with the last message
  testing::AssertionResult agrees(const CellConfig& cell, const UeL2Config& ue) const;

 private:
  using Alloc = audit::Alloc;
  using Allocs = audit::Allocs;
  using Pdsch = audit::Pdsch;
  using Pusch = audit::Pusch;
  using SearchSpace = audit::SearchSpace;
  struct Field {
    std::string name;
    int width;
  };
  struct Formats {
    std::vector<Field> dci_0_0, dci_1_0, dci_0_1, dci_1_1;  // without padding
  };

  void read_sib1(const Node& message);
  int read_bwp(const Node& bwp);
  Allocs read_allocs(const Node& list, std::string_view slot_offset, long absent);
  void read_cell_group(const Node& container);
  void read_serving_cell(const Node& cell);
  void read_pdcch(const Node& config);
  void read_search_space(const Node& space, std::map<long, SearchSpace>& spaces);
  void read_pdsch(const Node& config);
  void read_pusch(const Node& config);
  void read_pucch(const Node& config);
  void read_srs(const Node& config);
  void read_csi(const Node& config);

  // The fields of 7.3.1.1.1, 7.3.1.1.2, 7.3.1.2.1 (C-RNTI) and 7.3.1.2.2
  Formats formats() const;
  bool tci_in_dci() const;
  size_t n_srs_resources() const;
  void compare_search_spaces(std::vector<std::string>& faults) const;
  void compare_lists(const CellConfig& cell, const UeL2Config& ue,
                     std::vector<std::string>& faults) const;
  // DCIs that ran-slot packs, read with the widths of formats()
  void compare_values(const DciSizes& sizes, const Formats& formats,
                      std::vector<std::string>& faults) const;

  // The field is there and has the value.
  void expect(const Node& parent, std::string_view path, std::string_view word);
  // Every parameter of 7.3.1 that no function above has looked at
  void report_unread(const Node& node, const std::string& path);

  int coreset0_n_rb_ = 0, dl_bwp_n_rb_ = 0, ul_bwp_n_rb_ = 0;
  Allocs common_dl_allocs_, common_ul_allocs_;
  std::map<long, SearchSpace> common_spaces_;
  audit::Dedicated dedicated_;
  std::vector<std::string> problems_;
};

}  // namespace gstack::ran::test
