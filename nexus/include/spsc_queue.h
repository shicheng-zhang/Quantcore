#pragma once
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>

namespace nexus {

// Cache line size on modern x86_64 (prevents false sharing between cores)
constexpr size_t CACHE_LINE_SIZE = 64;

template <typename T, size_t Capacity>
class SPSCQueue {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of 2");

public:
    // Buffer is heap-allocated so a large Capacity does not become a huge
    // static object.
    SPSCQueue() : head_(0), tail_(0), buffer_(std::make_unique<T[]>(Capacity)) {}

    // Producer side is serialized with a mutex; consumer side is lock-free.
    // (This is not a lock-free multi-producer queue.)
    bool push(const T& item) {
        std::lock_guard<std::mutex> lock(push_mutex_);
        const size_t current_tail = tail_.load(std::memory_order_relaxed);
        const size_t next_tail = (current_tail + 1) & (Capacity - 1);
        if (next_tail == head_.load(std::memory_order_acquire)) return false; // Full
        buffer_[current_tail] = item;
        tail_.store(next_tail, std::memory_order_release);
        return true;
    }

    // Single consumer: lock-free
    bool pop(T& item) {
        const size_t current_head = head_.load(std::memory_order_relaxed);
        if (current_head == tail_.load(std::memory_order_acquire)) return false; // Empty
        item = buffer_[current_head];
        head_.store((current_head + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

private:
    std::mutex push_mutex_;
    // Pad atomics to ensure they sit on different cache lines
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> head_;
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> tail_;
    std::unique_ptr<T[]> buffer_;
};

} // namespace nexus
