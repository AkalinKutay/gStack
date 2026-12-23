#include "core/security/openssl_memory.h"

#include <openssl/crypto.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

#include "common/crypto/secret.h"

namespace gstack::core::security {

namespace {

// In front of each block: a free function does not get the size.
struct alignas(std::max_align_t) Header {
  size_t size;
};

Header* header_of(void* block) { return static_cast<Header*>(block) - 1; }

void* allocate(size_t size, const char* /*file*/, int /*line*/) {
  if (size == 0 || size > std::numeric_limits<size_t>::max() - sizeof(Header)) {
    return nullptr;
  }
  void* memory = ::operator new(sizeof(Header) + size, std::nothrow);
  return memory == nullptr ? nullptr : new (memory) Header{size} + 1;
}

void release(void* block, const char* /*file*/, int /*line*/) {
  if (block != nullptr) {
    Header* const header = header_of(block);
    crypto::secure_zero(block, header->size);
    ::operator delete(header);
  }
}

// As realloc(): without memory the old block stays.
void* reallocate(void* block, size_t size, const char* file, int line) {
  void* const larger = allocate(size, file, line);
  if (block != nullptr && (larger != nullptr || size == 0)) {
    if (larger != nullptr) {
      std::memcpy(larger, block, std::min(size, header_of(block)->size));
    }
    release(block, file, line);
  }
  return larger;
}

}  // namespace

Result<void> zero_openssl_memory() {
  if (CRYPTO_set_mem_functions(allocate, reallocate, release) != 1) {
    return Error{Errc::invalid_state, "OpenSSL was used before its memory functions were set"};
  }
  return {};
}

}  // namespace gstack::core::security
