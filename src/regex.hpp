// System.Text.RegularExpressions.Regex subset on top of PCRE2 (16-bit code units, so
// match indices are UTF-16 indices exactly like .NET's Match.Index).
#pragma once

#include "text.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace fomod
{
    class NetRegex
    {
    public:
        struct Group
        {
            bool success = false;
            std::size_t index = 0;
            std::size_t length = 0;
        };

        // Throws NetException(System.Text.RegularExpressions.RegexParseException) for an
        // invalid pattern.
        NetRegex(uview pattern, bool ignoreCase, bool singleline = false);
        ~NetRegex();
        NetRegex(const NetRegex &) = delete;
        NetRegex &operator=(const NetRegex &) = delete;

        bool IsMatch(uview input) const;
        // groups[0] is the whole match; empty when there is no match.
        std::vector<Group> Match(uview input) const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
