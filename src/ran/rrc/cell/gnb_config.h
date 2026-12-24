#pragma once

#include "common/config/config.h"
#include "ran/api/config.h"
#include "ran/rrc/codec/broadcast.h"

// The sections of a file in configs/gnb that configure L2 and L3 (platform.md 4.7).
namespace gstack::ran::rrc {

struct GnbConfig {
  CellConfig cell{};
  SiConfig si;
  MacConfig mac{};
  RrcConfig rrc{};
  NgapConfig ngap{};
  N3Config n3{};
};

// root: the whole file. Reads cell, mac, rrc, security, ngap and n3; the other keys are left to
// src/gnb. The values are complete only if finish() succeeds.
void bind(ConfigNode& root, GnbConfig& config);

}  // namespace gstack::ran::rrc
