#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>

namespace alienorum
{
    class UniverseLoadProgress
    {
        std::atomic<int> percentage{0};

    public:
        int percent() const { return percentage.load(std::memory_order_relaxed); }
        void reset() { percentage.store(0, std::memory_order_relaxed); }
        void advance(int value)
        {
            // The import has one writer. Keep the high-water mark during backup recovery.
            if (value > percent()) percentage.store(value, std::memory_order_relaxed);
        }
    };

    struct UniverseLoadRange
    {
        UniverseLoadProgress* progress = nullptr;
        int first = 0, last = 0;

        int position(std::size_t completed, std::size_t total) const
        {
            return total ? first + static_cast<int>((last - first) * std::min(completed, total) / total) : last;
        }

        void report(std::size_t completed, std::size_t total) const
        {
            if (progress) progress->advance(position(completed, total));
        }
    };
}
