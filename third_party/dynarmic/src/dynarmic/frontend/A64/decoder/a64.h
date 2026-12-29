/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <algorithm>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <mcl/bit/bit_count.hpp>
#include <mcl/stdint.hpp>

#include "dynarmic/frontend/decoder/decoder_detail.h"
#include "dynarmic/frontend/decoder/matcher.h"

namespace Dynarmic::A64 {

template<typename Visitor>
using Matcher = Decoder::Matcher<Visitor, u32>;

/// The matchers in the order of their precedence, and for each index the ones that may match.
template<typename Visitor>
struct DecodeTable {
    static constexpr size_t size = 0x1000;
    std::vector<Matcher<Visitor>> matchers;
    std::vector<u16> candidates;
    std::array<u32, size + 1> first;  // in candidates
};

namespace detail {
inline size_t ToFastLookupIndex(u32 instruction) {
    return ((instruction >> 10) & 0x00F) | ((instruction >> 18) & 0xFF0);
}
}  // namespace detail

template<typename V>
DecodeTable<V> GetDecodeTable() {
    std::vector<Matcher<V>> list = {
#define INST(fn, name, bitstring) DYNARMIC_DECODER_GET_MATCHER(Matcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)),
#include "./a64.inc"
#undef INST
    };

    std::stable_sort(list.begin(), list.end(), [](const auto& matcher1, const auto& matcher2) {
        // If a matcher has more bits in its mask it is more specific, so it should come first.
        return mcl::bit::count_ones(matcher1.GetMask()) > mcl::bit::count_ones(matcher2.GetMask());
    });

    // Exceptions to the above rule of thumb.
    const std::set<std::string> comes_first{
        "MOVI, MVNI, ORR, BIC (vector, immediate)",
        "FMOV (vector, immediate)",
        "Unallocated SIMD modified immediate",
    };

    std::stable_partition(list.begin(), list.end(), [&](const auto& matcher) {
        return comes_first.count(matcher.GetName()) > 0;
    });

    DecodeTable<V> table{std::move(list), {}, {}};
    for (size_t i = 0; i < table.size; ++i) {
        table.first[i] = static_cast<u32>(table.candidates.size());
        for (size_t at = 0; at < table.matchers.size(); ++at) {
            const auto expect = detail::ToFastLookupIndex(table.matchers[at].GetExpected());
            const auto mask = detail::ToFastLookupIndex(table.matchers[at].GetMask());
            if ((i & mask) == expect) {
                table.candidates.push_back(static_cast<u16>(at));
            }
        }
    }
    table.first[table.size] = static_cast<u32>(table.candidates.size());
    return table;
}

template<typename V>
std::optional<std::reference_wrapper<const Matcher<V>>> Decode(u32 instruction) {
    static const auto table = GetDecodeTable<V>();

    const size_t index = detail::ToFastLookupIndex(instruction);
    for (u32 at = table.first[index]; at != table.first[index + 1]; ++at) {
        const Matcher<V>& matcher = table.matchers[table.candidates[at]];
        if (matcher.Matches(instruction)) {
            return matcher;
        }
    }
    return std::nullopt;
}

}  // namespace Dynarmic::A64
