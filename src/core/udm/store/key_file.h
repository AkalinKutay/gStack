#pragma once

#include <string>

#include "core/types.h"

namespace gstack::core::store {

// The key that encrypts the key columns: a regular file of exactly 32 octets that nobody but its
// owner can use, mode 0600 or less (core-network.md 5). permission_denied: the mode is wider.
Result<Key256> read_key_file(const std::string& path);

// Makes such a file with a random key; it is on disk when this returns. invalid_state: the path
// exists. Never replaces anything: without the old key every encrypted value would be lost.
Result<void> create_key_file(const std::string& path);

}  // namespace gstack::core::store
