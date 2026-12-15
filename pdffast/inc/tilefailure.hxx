/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#pragma once

#include "geometry.hxx"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>

namespace pdffast
{
// Bounded retry bookkeeping for failed tile/preview requests. Kept independent
// from the renderer so the eviction/reference-lifetime contract can be tested
// deterministically.
class TileFailureTracker
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t MaxEntries = 512;

    struct Failure
    {
        unsigned attempts = 0;
        Clock::time_point retryAfter{};
    };

    // Records one failure and returns the total attempt count for this key.
    // The current key is never evicted by its own insertion: its backoff must
    // stay effective even when it sorts first in the map.
    unsigned noteFailure(const TileKey& key, Clock::time_point now)
    {
        auto& entry = failures[key];
        ++entry.attempts;
        const unsigned attempts = entry.attempts;
        const unsigned shift = std::min(attempts - 1, 5u);
        const auto delay = std::min(std::chrono::milliseconds(16000),
                                    std::chrono::milliseconds(500) * (1u << shift));
        entry.retryAfter = now + delay;
        if (failures.size() > MaxEntries)
        {
            // Expired entries are the cheapest to discard; the current key is
            // retained even if its retry window has just been recorded.
            for (auto it = failures.begin(); it != failures.end();)
                if (it->first != key && now >= it->second.retryAfter)
                    it = failures.erase(it);
                else
                    ++it;
            // Size is over the limit, so after excluding the current key there
            // is always another entry to evict.
            for (auto it = failures.begin(); failures.size() > MaxEntries && it != failures.end();)
                if (it->first == key)
                    ++it;
                else
                    it = failures.erase(it);
        }
        return attempts;
    }

    bool blocked(const TileKey& key, Clock::time_point now) const
    {
        const auto found = failures.find(key);
        return found != failures.end() && now < found->second.retryAfter;
    }

    void noteSuccess(const TileKey& key) { failures.erase(key); }

    bool empty() const { return failures.empty(); }
    std::size_t size() const { return failures.size(); }

    std::optional<unsigned> attempts(const TileKey& key) const
    {
        const auto found = failures.find(key);
        return found == failures.end() ? std::nullopt
                                       : std::optional<unsigned>(found->second.attempts);
    }

    std::optional<Clock::time_point> retryAfter(const TileKey& key) const
    {
        const auto found = failures.find(key);
        return found == failures.end() ? std::nullopt
                                       : std::optional<Clock::time_point>(found->second.retryAfter);
    }

    std::optional<Clock::time_point> nextRetry(Clock::time_point now) const
    {
        auto next = Clock::time_point::max();
        for (const auto& entry : failures)
            if (entry.second.retryAfter > now)
                next = std::min(next, entry.second.retryAfter);
        if (next == Clock::time_point::max())
            return std::nullopt;
        return next;
    }

private:
    std::map<TileKey, Failure> failures;
};
}
