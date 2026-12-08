#pragma once

#include <algorithm>
#include <vector>

namespace tubforge
{

// Largest of the last `window` values pushed (monotonic deque in a ring buffer: amortised O(1) per value, no
// allocation after prepare).  Used for "the level is the largest |x| of the last 16 ms": steady on a held low note,
// no ripple at the note's pitch.
template <class T>
class SlidingMax
{
public:
    void prepare(int window)
    {
        win_ = std::max(1, window);
        cap_ = win_ + 1;
        val_.assign(static_cast<size_t>(cap_), T(0));
        idx_.assign(static_cast<size_t>(cap_), 0);
        reset();
    }

    void reset() noexcept { head_ = tail_ = 0; n_ = 0; }
    bool ready() const noexcept { return cap_ >= 2; }       // false before prepare

    inline T push(T x) noexcept
    {
        while (head_ != tail_)
        {
            const int last = (tail_ == 0) ? cap_ - 1 : tail_ - 1;
            if (val_[static_cast<size_t>(last)] <= x) tail_ = last; else break;
        }
        val_[static_cast<size_t>(tail_)] = x;
        idx_[static_cast<size_t>(tail_)] = n_;
        if (++tail_ >= cap_) tail_ = 0;
        if (idx_[static_cast<size_t>(head_)] <= n_ - win_ && ++head_ >= cap_) head_ = 0;
        ++n_;
        return val_[static_cast<size_t>(head_)];
    }

private:
    std::vector<T> val_;
    std::vector<long long> idx_;
    int win_ = 1, cap_ = 0, head_ = 0, tail_ = 0;
    long long n_ = 0;
};

} // namespace tubforge
