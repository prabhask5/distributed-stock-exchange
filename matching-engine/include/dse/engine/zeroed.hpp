#pragma once

#include <sys/mman.h>

#include <cstddef>
#include <cstdlib>
#include <span>
#include <type_traits>
#include <utility>

namespace dse::engine {

/// An array of `size` elements that are all bytes of zero, straight from the
/// operating system: its address space is taken at once and a page of memory
/// only when something in that page is first written (or read). A market's
/// room for orders is sized for the most it may ever hold; what the process
/// holds follows the most it has held (§ Performance).
///
/// For element types that are plain bytes and for which zero is a value.
/// A process that cannot have the address space cannot run: it ends.
template <class T>
  requires std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>
class Zeroed {
 public:
  explicit Zeroed(std::size_t size) : size_(size) {
    if (size_ != 0) {
      void* const memory = ::mmap(nullptr, size_ * sizeof(T), PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
      if (memory ==
          MAP_FAILED) {  // NOLINT(cppcoreguidelines-pro-type-cstyle-cast,performance-no-int-to-ptr)
        std::abort();
      }
      data_ = static_cast<T*>(memory);
    }
  }
  Zeroed(const Zeroed&) = delete;
  Zeroed& operator=(const Zeroed&) = delete;
  Zeroed(Zeroed&& other) noexcept
      : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)) {}
  Zeroed& operator=(Zeroed&& other) noexcept {
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
    return *this;
  }
  ~Zeroed() {
    if (data_ != nullptr) {
      ::munmap(data_, size_ * sizeof(T));
    }
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] T& operator[](std::size_t index) noexcept { return span()[index]; }
  [[nodiscard]] const T& operator[](std::size_t index) const noexcept { return span()[index]; }

 private:
  [[nodiscard]] std::span<T> span() const noexcept { return {data_, size_}; }

  T* data_ = nullptr;
  std::size_t size_ = 0;
};

}  // namespace dse::engine
