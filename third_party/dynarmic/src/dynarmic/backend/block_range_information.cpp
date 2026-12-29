/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/block_range_information.h"

#include <boost/icl/interval_set.hpp>
#include <mcl/stdint.hpp>
#include <tsl/robin_set.h>

namespace Dynarmic::Backend {

template<typename ProgramCounterType>
template<typename Function>
void BlockRangeInformation<ProgramCounterType>::ForEachPage(const tsl::robin_map<u64, std::vector<Entry>>& pages, u64 first, u64 last, Function function) {
    const u64 first_page = first >> page_bits, last_page = last >> page_bits;
    if (last_page - first_page >= pages.size()) {
        for (const auto& [page, entries] : pages) {
            if (page >= first_page && page <= last_page) {
                function(page, entries);
            }
        }
        return;
    }
    for (u64 page = first_page; page <= last_page; ++page) {
        if (const auto iter = pages.find(page); iter != pages.end()) {
            function(page, iter->second);
        }
    }
}

template<typename ProgramCounterType>
bool BlockRangeInformation<ProgramCounterType>::Overlaps(const Entry& entry, u64 page, u64 first, u64 last) {
    const u64 start = page << page_bits;
    return start + entry.first <= last && start + entry.last >= first;
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::AddRange(boost::icl::discrete_interval<ProgramCounterType> range, IR::LocationDescriptor location) {
    const u64 first = boost::icl::first(range), last = boost::icl::last(range);
    for (u64 page = first >> page_bits; page <= last >> page_bits; ++page) {
        const u64 start = page << page_bits;
        pages[page].push_back({location.Value(), static_cast<s32>(first - start), static_cast<s32>(last - start)});
    }
}

template<typename ProgramCounterType>
void BlockRangeInformation<ProgramCounterType>::ClearCache() {
    pages.clear();
}

template<typename ProgramCounterType>
bool BlockRangeInformation<ProgramCounterType>::Intersects(const boost::icl::discrete_interval<ProgramCounterType>& range) const {
    const u64 first = boost::icl::first(range), last = boost::icl::last(range);
    bool found = false;
    ForEachPage(pages, first, last, [&](u64 page, const std::vector<Entry>& entries) {
        for (const Entry& entry : entries) {
            found |= Overlaps(entry, page, first, last);
        }
    });
    return found;
}

template<typename ProgramCounterType>
tsl::robin_set<IR::LocationDescriptor> BlockRangeInformation<ProgramCounterType>::InvalidateRanges(const boost::icl::interval_set<ProgramCounterType>& ranges) {
    tsl::robin_set<IR::LocationDescriptor> erase_locations;
    for (const auto& range : ranges) {
        const u64 first = boost::icl::first(range), last = boost::icl::last(range);
        std::vector<u64> touched;
        ForEachPage(pages, first, last, [&](u64 page, const std::vector<Entry>&) { touched.push_back(page); });
        for (const u64 page : touched) {
            std::vector<Entry>& entries = pages[page];
            std::erase_if(entries, [&](const Entry& entry) {
                if (!Overlaps(entry, page, first, last)) {
                    return false;
                }
                erase_locations.insert(IR::LocationDescriptor{entry.location});
                return true;
            });
            if (entries.empty()) {
                pages.erase(page);
            }
        }
    }
    return erase_locations;
}

template class BlockRangeInformation<u32>;
template class BlockRangeInformation<u64>;

}  // namespace Dynarmic::Backend
