/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <vector>

#include <boost/icl/interval_set.hpp>
#include <mcl/stdint.hpp>
#include <tsl/robin_map.h>
#include <tsl/robin_set.h>

#include "dynarmic/ir/location_descriptor.h"

namespace Dynarmic::Backend {

/// Which blocks come from which guest code, in lists by page.
template<typename ProgramCounterType>
class BlockRangeInformation {
public:
    void AddRange(boost::icl::discrete_interval<ProgramCounterType> range, IR::LocationDescriptor location);
    void ClearCache();
    bool Intersects(const boost::icl::discrete_interval<ProgramCounterType>& range) const;
    tsl::robin_set<IR::LocationDescriptor> InvalidateRanges(const boost::icl::interval_set<ProgramCounterType>& ranges);

private:
    struct Entry {
        u64 location;
        s32 first, last;  // from the start of the page
    };
    static constexpr u64 page_bits = 12;
    tsl::robin_map<u64, std::vector<Entry>> pages;

    template<typename Function>
    static void ForEachPage(const tsl::robin_map<u64, std::vector<Entry>>& pages, u64 first, u64 last, Function function);
    static bool Overlaps(const Entry& entry, u64 page, u64 first, u64 last);
};

}  // namespace Dynarmic::Backend
