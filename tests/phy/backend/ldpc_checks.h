#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

#include "common/exec/executor.h"
#include "phy/ldpc/decoder.h"

namespace gstack::phy::backend {

// A decoder with everything it needs. The thread that made it is the one that submits.
class LdpcSetup {
 public:
  virtual ~LdpcSetup() = default;
  virtual LdpcDecoder& decoder() = 0;
  virtual uint64_t now_ns() const = 0;  // on the axis of LdpcJob::deadline_ns; not 0
};

struct LdpcFactory {
  std::string name;
  // workers: threads of the decoder; 0: submit() decodes itself and time stands still. Completions
  // come from as many producers, but at least one.
  std::function<std::unique_ptr<LdpcSetup>(size_t workers)> make;
};

// One test of an LdpcDecoder (docs/phy.md 4.1, 8.2), with the macros of GoogleTest.
struct LdpcCheck {
  const char* name;
  void (*run)(const LdpcFactory&);
};
std::span<const LdpcCheck> ldpc_checks() noexcept;

}  // namespace gstack::phy::backend
