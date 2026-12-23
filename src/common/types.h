#pragma once

#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

namespace gstack {

using std::size_t;

inline constexpr size_t kCacheLine = 64;

// Programming errors (platform.md 4.8). The log layer registers the handler; without one the
// message goes to stderr. The process aborts in every case.
using FatalHandler = void (*)(const char* file, int line, const char* what) noexcept;

namespace detail {
inline std::atomic<FatalHandler> fatal_handler{nullptr};
}  // namespace detail

inline void set_fatal_handler(FatalHandler handler) noexcept {
  detail::fatal_handler.store(handler, std::memory_order_release);
}

[[noreturn]] inline void fatal(const char* file, int line, const char* what) noexcept {
  // A handler that fails itself must not be entered again.
  static thread_local bool in_handler = false;
  const FatalHandler handler = detail::fatal_handler.load(std::memory_order_acquire);
  if (handler != nullptr && !in_handler) {
    in_handler = true;
    handler(file, line, what);
  } else {
    std::fprintf(stderr, "%s:%d: fatal: %s\n", file, line, what);
  }
  std::abort();
}

#define GSTACK_ASSERT(cond) \
  ((cond) ? static_cast<void>(0) : ::gstack::fatal(__FILE__, __LINE__, #cond))

// Radio sample, in memory i, q.
struct cs16 {
  int16_t i, q;
  friend constexpr bool operator==(const cs16&, const cs16&) = default;
};

// In memory float[2]: re, im; the layout of fftwf_complex.
using cf32 = std::complex<float>;

// operator* checks for NaN and calls __mulsc3 without -ffast-math; these do not (platform.md 4).
constexpr cf32 cmul(cf32 a, cf32 b) noexcept {
  return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()};
}

// a times the conjugate of b.
constexpr cf32 cmul_conj(cf32 a, cf32 b) noexcept {
  return {a.real() * b.real() + a.imag() * b.imag(), a.imag() * b.real() - a.real() * b.imag()};
}

template <class T, size_t Align = kCacheLine>
class AlignedAllocator {
  static_assert(Align >= alignof(T) && (Align & (Align - 1)) == 0);

 public:
  using value_type = T;
  // The non-type parameter rules out the default rebind of std::allocator_traits.
  template <class U>
  struct rebind {
    using other = AlignedAllocator<U, Align>;
  };

  AlignedAllocator() noexcept = default;
  template <class U>
  AlignedAllocator(const AlignedAllocator<U, Align>&) noexcept {}

  [[nodiscard]] T* allocate(size_t n) {
    if (n > std::numeric_limits<size_t>::max() / sizeof(T)) {
      throw std::bad_array_new_length();
    }
    return static_cast<T*>(::operator new (n * sizeof(T), std::align_val_t{Align}));
  }
  // The sized form is off by default in clang 14.
  void deallocate(T* p, size_t) noexcept { ::operator delete (p, std::align_val_t{Align}); }

  friend bool operator==(const AlignedAllocator&, const AlignedAllocator&) noexcept = default;
};

template <class T>
using AlignedVector = std::vector<T, AlignedAllocator<T>>;

// Fixed-capacity vector for messages: rings copy the whole object byte by byte, so it stays
// trivially copyable and leaves unused elements uninitialized.
template <class T, size_t N>
class StaticVector {
  static_assert(std::is_trivially_copyable_v<T>);
  static_assert(N > 0 && N <= std::numeric_limits<uint32_t>::max());

 public:
  using value_type = T;

  // User-provided on purpose: "= default" would let StaticVector{} zero the storage.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init,modernize-use-equals-default)
  StaticVector() noexcept {}

  static constexpr size_t capacity() noexcept { return N; }
  size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }
  bool full() const noexcept { return size_ == N; }
  void clear() noexcept { size_ = 0; }

  [[nodiscard]] bool try_push_back(const T& value) noexcept {
    if (full()) {
      return false;
    }
    std::construct_at(data() + size_, value);
    ++size_;
    return true;
  }
  void push_back(const T& value) noexcept { GSTACK_ASSERT(try_push_back(value)); }
  void pop_back() noexcept {
    GSTACK_ASSERT(!empty());
    --size_;
  }
  void resize(size_t n) noexcept {
    GSTACK_ASSERT(n <= N);
    for (size_t i = size_; i < n; ++i) {
      std::construct_at(data() + i);
    }
    size_ = static_cast<uint32_t>(n);
  }
  // The last element moves to position i.
  void erase_unordered(size_t i) noexcept {
    GSTACK_ASSERT(i < size_);
    data()[i] = data()[size_ - 1];
    --size_;
  }

  T& operator[](size_t i) noexcept {
    GSTACK_ASSERT(i < size_);
    return data()[i];
  }
  const T& operator[](size_t i) const noexcept {
    GSTACK_ASSERT(i < size_);
    return data()[i];
  }
  T* data() noexcept { return std::launder(reinterpret_cast<T*>(storage_)); }
  const T* data() const noexcept { return std::launder(reinterpret_cast<const T*>(storage_)); }
  T* begin() noexcept { return data(); }
  T* end() noexcept { return data() + size_; }
  const T* begin() const noexcept { return data(); }
  const T* end() const noexcept { return data() + size_; }

 private:
  alignas(T) std::byte storage_[N * sizeof(T)];
  uint32_t size_ = 0;
};

}  // namespace gstack
