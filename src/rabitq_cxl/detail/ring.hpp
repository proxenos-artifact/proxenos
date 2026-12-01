#pragma once

#include <cstddef>
#include <vector>

namespace rabitq_cxl {

// The smallest power of two above window: room for window + 1 entries.
inline std::size_t ring_capacity(std::size_t window) {
    std::size_t capacity = 1;
    while (capacity <= window) {
        capacity *= 2;
    }
    return capacity;
}

// A FIFO of up to window + 1 values, reused across queries.
template <typename T>
class Ring {
   public:
    void reset(std::size_t window) {
        const std::size_t capacity = ring_capacity(window);
        if (slots_.size() < capacity) {
            slots_.resize(capacity);
        }
        mask_ = capacity - 1;
        head_ = 0;
        count_ = 0;
    }

    void push(const T& value) {
        slots_[(head_ + count_) & mask_] = value;
        ++count_;
    }

    T pop() {
        const T value = slots_[head_];
        head_ = (head_ + 1) & mask_;
        --count_;
        return value;
    }

    // The oldest value; the FIFO must not be empty.
    [[nodiscard]] const T& front() const { return slots_[head_]; }

    [[nodiscard]] std::size_t size() const { return count_; }
    [[nodiscard]] bool empty() const { return count_ == 0; }

   private:
    std::vector<T> slots_;
    std::size_t mask_ = 0;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};

}  // namespace rabitq_cxl
