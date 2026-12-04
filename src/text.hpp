// String helpers that reproduce the .NET semantics the C# implementation relies on.
//
// Strings are kept as UTF-16 (std::u16string) internally, exactly like .NET, so that
// indices, lengths, ordinal ordering and per-code-unit case mapping match the original
// byte for byte. Conversion to/from UTF-8 happens only at the libxml2 boundary.
//
// The reference build of ModInstaller.Native runs with InvariantGlobalization=true, so
// every "culture-sensitive" string operation in the C# code (CompareTo, StartsWith(string),
// InvariantCultureIgnoreCase, ToLower()) is ordinal there. These helpers implement that.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fomod
{
    using ustr = std::u16string;
    using uview = std::u16string_view;
    // A .NET string reference that may be null.
    using nstr = std::optional<ustr>;

    // --- encoding ----------------------------------------------------------------------
    ustr Utf8ToUtf16(std::string_view utf8);            // invalid sequences -> U+FFFD
    std::string Utf16ToUtf8(uview utf16);               // lone surrogates -> U+FFFD
    ustr FromAscii(std::string_view ascii);             // for literals built at runtime
    ustr ToU(const char *ascii);                        // shorthand

    // --- case mapping (char.ToUpperInvariant / ToLowerInvariant, invariant mode) -------
    char16_t ToUpperInvariant(char16_t c);
    char16_t ToLowerInvariant(char16_t c);
    char16_t OrdinalFold(char16_t c);                   // OrdinalIgnoreCase folding
    ustr ToLowerInvariant(uview s);

    // --- comparisons -----------------------------------------------------------------
    int CompareOrdinal(uview a, uview b);               // <0, 0, >0 by UTF-16 code unit
    bool EqualsIgnoreCase(uview a, uview b);            // OrdinalIgnoreCase
    int CompareOrdinalIgnoreCase(uview a, uview b);     // String.Compare(.., OrdinalIgnoreCase)
    bool StartsWith(uview s, uview prefix);             // ordinal
    bool StartsWithIgnoreCase(uview s, uview prefix);
    bool EndsWith(uview s, uview suffix);
    bool EndsWith(uview s, char16_t c);
    std::ptrdiff_t IndexOf(uview s, uview needle, std::size_t start = 0);
    std::ptrdiff_t IndexOfIgnoreCase(uview s, uview needle);
    std::ptrdiff_t IndexOf(uview s, char16_t c, std::size_t start = 0);
    bool Contains(uview s, uview needle);
    bool ContainsIgnoreCase(uview s, uview needle);

    // --- manipulation ----------------------------------------------------------------
    ustr Replace(uview s, char16_t from, char16_t to);
    ustr Replace(uview s, uview from, uview to);        // String.Replace(string,string)
    bool IsWhiteSpace(char16_t c);                      // char.IsWhiteSpace
    ustr Trim(uview s);                                 // String.Trim()
    ustr Trim(uview s, char16_t c);                     // String.Trim(char)
    ustr Join(const std::vector<ustr> &parts, uview sep);
    ustr ToString(long long value);
    ustr ToString(int value);

    inline bool IsNullOrEmpty(const nstr &s) { return !s || s->empty(); }
}
