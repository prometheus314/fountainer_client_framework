#pragma once

#include <algorithm>
#include <chrono>

namespace fountainer::network
{

// Exponentielles Backoff: initial, 2*initial, 4*initial, ... bis max.
class ReconnectBackoff
{
public:
    ReconnectBackoff(
        std::chrono::seconds initial,
        std::chrono::seconds max)
        : initial_(initial)
        , max_(max)
        , next_(initial)
    {
    }

    std::chrono::seconds next()
    {
        const auto delay = next_;

        next_ = std::min(max_, next_ * 2);

        return delay;
    }

    void reset()
    {
        next_ = initial_;
    }

private:
    std::chrono::seconds initial_;
    std::chrono::seconds max_;
    std::chrono::seconds next_;
};

} // namespace fountainer::network
