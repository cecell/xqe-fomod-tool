#include "text.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace fomod
{
    namespace
    {
#include "casemap_table.inc"

        struct CaseTables
        {
            std::array<char16_t, 0x10000> upper{};
            std::array<char16_t, 0x10000> lower{};
            std::array<char16_t, 0x10000> fold{};

            CaseTables()
            {
                for (std::uint32_t c = 0; c < 0x10000; ++c)
                    upper[c] = lower[c] = fold[c] = static_cast<char16_t>(c);
                for (const auto &e : kUpperMap) upper[e[0]] = static_cast<char16_t>(e[1]);
                for (const auto &e : kLowerMap) lower[e[0]] = static_cast<char16_t>(e[1]);
                for (const auto &e : kOrdinalFold) fold[e[0]] = static_cast<char16_t>(e[1]);
            }
        };

        const CaseTables &Tables()
        {
            static const CaseTables tables;
            return tables;
        }

        void AppendUtf8(std::string &out, char32_t cp)
        {
            if (cp < 0x80)
                out.push_back(static_cast<char>(cp));
            else if (cp < 0x800)
            {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else if (cp < 0x10000)
            {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else
            {
                out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }

        void AppendUtf16(ustr &out, char32_t cp)
        {
            if (cp < 0x10000)
                out.push_back(static_cast<char16_t>(cp));
            else
            {
                cp -= 0x10000;
                out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
            }
        }
    }

    ustr Utf8ToUtf16(std::string_view s)
    {
        // Decoder with U+FFFD replacement following the "maximal subpart" practice that
        // .NET's UTF8Encoding uses.
        ustr out;
        out.reserve(s.size());
        const auto *p = reinterpret_cast<const unsigned char *>(s.data());
        const std::size_t n = s.size();
        std::size_t i = 0;
        while (i < n)
        {
            const unsigned char b0 = p[i];
            if (b0 < 0x80)
            {
                out.push_back(b0);
                ++i;
                continue;
            }
            int need = 0;
            char32_t cp = 0;
            unsigned char lo = 0x80, hi = 0xBF;
            if (b0 >= 0xC2 && b0 <= 0xDF) { need = 1; cp = b0 & 0x1F; }
            else if (b0 == 0xE0) { need = 2; cp = b0 & 0x0F; lo = 0xA0; }
            else if (b0 >= 0xE1 && b0 <= 0xEC) { need = 2; cp = b0 & 0x0F; }
            else if (b0 == 0xED) { need = 2; cp = b0 & 0x0F; hi = 0x9F; }
            else if (b0 >= 0xEE && b0 <= 0xEF) { need = 2; cp = b0 & 0x0F; }
            else if (b0 == 0xF0) { need = 3; cp = b0 & 0x07; lo = 0x90; }
            else if (b0 >= 0xF1 && b0 <= 0xF3) { need = 3; cp = b0 & 0x07; }
            else if (b0 == 0xF4) { need = 3; cp = b0 & 0x07; hi = 0x8F; }
            else
            {
                out.push_back(0xFFFD);
                ++i;
                continue;
            }
            std::size_t j = i + 1;
            bool ok = true;
            for (int k = 0; k < need; ++k, ++j)
            {
                const unsigned char lo_k = (k == 0) ? lo : 0x80;
                const unsigned char hi_k = (k == 0) ? hi : 0xBF;
                if (j >= n || p[j] < lo_k || p[j] > hi_k)
                {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (p[j] & 0x3F);
            }
            if (!ok)
            {
                out.push_back(0xFFFD);
                i = j; // skip the maximal valid subpart
                continue;
            }
            AppendUtf16(out, cp);
            i = j;
        }
        return out;
    }

    std::string Utf16ToUtf8(uview s)
    {
        std::string out;
        out.reserve(s.size());
        for (std::size_t i = 0; i < s.size(); ++i)
        {
            const char16_t c = s[i];
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF)
            {
                const char32_t cp = 0x10000 + ((static_cast<char32_t>(c) - 0xD800) << 10) + (s[i + 1] - 0xDC00);
                AppendUtf8(out, cp);
                ++i;
            }
            else if (c >= 0xD800 && c <= 0xDFFF)
                AppendUtf8(out, 0xFFFD);
            else
                AppendUtf8(out, c);
        }
        return out;
    }

    ustr FromAscii(std::string_view ascii)
    {
        return ustr(ascii.begin(), ascii.end());
    }

    ustr ToU(const char *ascii)
    {
        return FromAscii(ascii);
    }

    char16_t ToUpperInvariant(char16_t c) { return Tables().upper[c]; }
    char16_t ToLowerInvariant(char16_t c) { return Tables().lower[c]; }
    char16_t OrdinalFold(char16_t c) { return Tables().fold[c]; }

    ustr ToLowerInvariant(uview s)
    {
        ustr out(s);
        const auto &t = Tables();
        for (auto &c : out) c = t.lower[c];
        return out;
    }

    int CompareOrdinal(uview a, uview b)
    {
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i)
            if (a[i] != b[i])
                return static_cast<int>(a[i]) - static_cast<int>(b[i]);
        if (a.size() == b.size()) return 0;
        return a.size() < b.size() ? -1 : 1;
    }

    bool EqualsIgnoreCase(uview a, uview b)
    {
        if (a.size() != b.size()) return false;
        const auto &t = Tables();
        for (std::size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i] && t.fold[a[i]] != t.fold[b[i]])
                return false;
        return true;
    }

    int CompareOrdinalIgnoreCase(uview a, uview b)
    {
        const auto &t = Tables();
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i)
        {
            const char16_t x = t.fold[a[i]], y = t.fold[b[i]];
            if (x != y) return static_cast<int>(x) - static_cast<int>(y);
        }
        if (a.size() == b.size()) return 0;
        return a.size() < b.size() ? -1 : 1;
    }

    bool StartsWith(uview s, uview prefix)
    {
        return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
    }

    bool StartsWithIgnoreCase(uview s, uview prefix)
    {
        return s.size() >= prefix.size() && EqualsIgnoreCase(s.substr(0, prefix.size()), prefix);
    }

    bool EndsWith(uview s, uview suffix)
    {
        return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    bool EndsWith(uview s, char16_t c)
    {
        return !s.empty() && s.back() == c;
    }

    std::ptrdiff_t IndexOf(uview s, uview needle, std::size_t start)
    {
        const auto pos = s.find(needle, start);
        return pos == uview::npos ? -1 : static_cast<std::ptrdiff_t>(pos);
    }

    std::ptrdiff_t IndexOfIgnoreCase(uview s, uview needle)
    {
        if (needle.empty()) return 0;
        if (needle.size() > s.size()) return -1;
        for (std::size_t i = 0; i + needle.size() <= s.size(); ++i)
            if (EqualsIgnoreCase(s.substr(i, needle.size()), needle))
                return static_cast<std::ptrdiff_t>(i);
        return -1;
    }

    std::ptrdiff_t IndexOf(uview s, char16_t c, std::size_t start)
    {
        const auto pos = s.find(c, start);
        return pos == uview::npos ? -1 : static_cast<std::ptrdiff_t>(pos);
    }

    bool Contains(uview s, uview needle) { return IndexOf(s, needle) >= 0; }
    bool ContainsIgnoreCase(uview s, uview needle) { return IndexOfIgnoreCase(s, needle) >= 0; }

    ustr Replace(uview s, char16_t from, char16_t to)
    {
        ustr out(s);
        std::replace(out.begin(), out.end(), from, to);
        return out;
    }

    ustr Replace(uview s, uview from, uview to)
    {
        // String.Replace(string, string): left-to-right, non-overlapping, ordinal.
        if (from.empty()) return ustr(s);
        ustr out;
        std::size_t i = 0;
        while (true)
        {
            const auto pos = s.find(from, i);
            if (pos == uview::npos)
            {
                out.append(s.substr(i));
                break;
            }
            out.append(s.substr(i, pos - i));
            out.append(to);
            i = pos + from.size();
        }
        return out;
    }

    bool IsWhiteSpace(char16_t c)
    {
        if (c == 0x20 || (c >= 0x09 && c <= 0x0D) || c == 0x85 || c == 0xA0) return true;
        if (c < 0x1680) return false;
        return c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
               c == 0x3000;
    }

    ustr Trim(uview s)
    {
        std::size_t b = 0, e = s.size();
        while (b < e && IsWhiteSpace(s[b])) ++b;
        while (e > b && IsWhiteSpace(s[e - 1])) --e;
        return ustr(s.substr(b, e - b));
    }

    ustr Trim(uview s, char16_t c)
    {
        std::size_t b = 0, e = s.size();
        while (b < e && s[b] == c) ++b;
        while (e > b && s[e - 1] == c) --e;
        return ustr(s.substr(b, e - b));
    }

    ustr Join(const std::vector<ustr> &parts, uview sep)
    {
        ustr out;
        for (std::size_t i = 0; i < parts.size(); ++i)
        {
            if (i) out.append(sep);
            out.append(parts[i]);
        }
        return out;
    }

    ustr ToString(long long value)
    {
        return FromAscii(std::to_string(value));
    }

    ustr ToString(int value)
    {
        return FromAscii(std::to_string(value));
    }
}
