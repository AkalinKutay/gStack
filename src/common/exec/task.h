#pragma once

#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <utility>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {
namespace detail {

inline constexpr size_t kTaskAlign = 16;

// What a task can hold in place: a small callable that is copied byte by byte and cannot throw.
// The size rules out the task type itself, which has its own copy constructor.
template <class F, size_t N>
concept TaskFunction =
    (sizeof(F) <= N) && (alignof(F) <= kTaskAlign) &&
    std::is_trivially_copyable_v<F>&& std::is_nothrow_invocable_r_v<void, F&, uint32_t>;

}  // namespace detail

// void(uint32_t worker), stored in place: no heap, and rings copy it like any message
// (platform.md 4.3). worker: number of the thread that runs it, or of the producer behind it.
template <size_t N>
class InplaceTask {
 public:
  InplaceTask() noexcept = default;  // empty; must not be called

  // Implicit, so that a lambda can be passed where a task is expected.
  template <detail::TaskFunction<N> F>
  InplaceTask(F f) noexcept  // NOLINT(google-explicit-constructor)
      : invoke_(&invoke<F>) {
    ::new (static_cast<void*>(storage_)) F(std::move(f));
  }

  GSTACK_RT void operator()(uint32_t worker) noexcept {
    GSTACK_ASSERT(invoke_ != nullptr && "empty task");
    invoke_(storage_, worker);
  }

  explicit operator bool() const noexcept { return invoke_ != nullptr; }

 private:
  template <class F>
  static void invoke(std::byte* storage, uint32_t worker) noexcept {
    static_cast<void>((*std::launder(reinterpret_cast<F*>(storage)))(worker));
  }

  alignas(detail::kTaskAlign) std::byte storage_[N]{};
  void (*invoke_)(std::byte*, uint32_t) noexcept = nullptr;
};

using Task = InplaceTask<48>;
static_assert(sizeof(Task) == 64 && std::is_trivially_copyable_v<Task>);

}  // namespace gstack
