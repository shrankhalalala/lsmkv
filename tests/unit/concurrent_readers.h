#ifndef LSMKV_TESTS_UNIT_CONCURRENT_READERS_H_
#define LSMKV_TESTS_UNIT_CONCURRENT_READERS_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <thread>

namespace lsmkv::test {

// Tests run the writer on the calling thread. At checkpoints every reader
// must complete a fresh observation. Between checkpoints readers race writes.
class ConcurrentReaders {
 public:
  static constexpr std::size_t kCount = 4;

  template <typename Observe>
  explicit ConcurrentReaders(Observe observe) {
    for (auto& count : observed_) {
      std::atomic_init(&count, std::size_t{0});
    }
    try {
      for (std::size_t i = 0; i < kCount; ++i) {
        readers_[i] = std::thread([this, i, observe] {
          ready_.fetch_add(1, std::memory_order_release);
          while (!start_.load(std::memory_order_acquire)) {
            std::this_thread::yield();
          }
          while (!done_.load(std::memory_order_acquire)) {
            const auto epoch = epoch_.load(std::memory_order_acquire);
            observe(i);
            observed_[i].store(epoch, std::memory_order_release);
          }
        });
      }
    } catch (...) {
      Stop();
      throw;
    }
    while (ready_.load(std::memory_order_acquire) != kCount) {
      std::this_thread::yield();
    }
    start_.store(true, std::memory_order_release);
  }

  ~ConcurrentReaders() { Stop(); }

  void Checkpoint() {
    const auto epoch = epoch_.fetch_add(1, std::memory_order_release) + 1;
    for (const auto& observed : observed_) {
      while (observed.load(std::memory_order_acquire) < epoch) {
        std::this_thread::yield();
      }
    }
  }

 private:
  void Stop() {
    done_.store(true, std::memory_order_release);
    start_.store(true, std::memory_order_release);
    for (auto& reader : readers_) {
      if (reader.joinable()) {
        reader.join();
      }
    }
  }

  std::array<std::thread, kCount> readers_;
  std::array<std::atomic<std::size_t>, kCount> observed_;
  std::atomic<std::size_t> ready_{0};
  std::atomic<std::size_t> epoch_{0};
  std::atomic<bool> start_{false};
  std::atomic<bool> done_{false};
};

}  // namespace lsmkv::test

#endif  // LSMKV_TESTS_UNIT_CONCURRENT_READERS_H_
