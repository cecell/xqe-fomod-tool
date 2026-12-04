// .NET patterns are translated into PCRE2 patterns that only use explicit code point ranges:
// every character set (\w, \s, \d, the word characters of \b, \p{} categories and named blocks)
// and the RegexOptions.IgnoreCase equivalences come from tables generated with .NET itself
// (src/regex_tables.inc, tools/casegen), so PCRE2's own Unicode data and case folding are never
// used. The translation also rejects what .NET's parser rejects (nested quantifiers such as
// PCRE2's possessive a++, unrecognized escapes such as \_ \Q \h) and implements what PCRE2
// lacks (character class subtraction [a-z-[d]], \p{IsBasicLatin}).
#include "regex.hpp"

#include "dotnet.hpp"

#define PCRE2_CODE_UNIT_WIDTH 16
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include <pcre2.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace fomod
{
    namespace
    {
        struct RxRange
        {
            std::uint16_t lo, hi;
        };
        struct RxSet
        {
            const RxRange *ranges;
            std::size_t count;
        };
        struct RxProperty
        {
            const char *name;
            RxSet set;
        };
#include "regex_tables.inc"

        // ---- code point sets ---------------------------------------------------------------
        using Ranges = std::vector<std::pair<char32_t, char32_t>>; // inclusive, sorted, merged

        void Normalize(Ranges &r)
        {
            std::sort(r.begin(), r.end());
            Ranges out;
            for (const auto &x : r)
            {
                if (!out.empty() && x.first <= out.back().second + 1)
                    out.back().second = std::max(out.back().second, x.second);
                else
                    out.push_back(x);
            }
            r = std::move(out);
        }

        Ranges FromTable(const RxSet &set)
        {
            Ranges r;
            for (std::size_t i = 0; i < set.count; ++i) r.emplace_back(set.ranges[i].lo, set.ranges[i].hi);
            return r;
        }

        // Over all code points: a negated .NET set also matches what lies outside the BMP.
        Ranges Complement(const Ranges &r)
        {
            Ranges out;
            char32_t next = 0;
            for (const auto &x : r)
            {
                if (x.first > next) out.emplace_back(next, x.first - 1);
                next = x.second + 1;
            }
            if (next <= 0x10FFFF) out.emplace_back(next, 0x10FFFF);
            return out;
        }

        Ranges Subtract(const Ranges &a, const Ranges &b)
        {
            Ranges inverse = Complement(b), out;
            for (const auto &x : a)
                for (const auto &y : inverse)
                {
                    const char32_t lo = std::max(x.first, y.first), hi = std::min(x.second, y.second);
                    if (lo <= hi) out.emplace_back(lo, hi);
                }
            Normalize(out);
            return out;
        }

        // IgnoreCase: the .NET equivalence set of a code unit (itself when it has none)
        const std::unordered_map<char16_t, std::vector<char16_t>> &CaseSets()
        {
            static const auto sets = [] {
                std::unordered_map<char16_t, std::vector<char16_t>> m;
                for (std::size_t i = 0; i < std::size(kRxCaseSets);)
                {
                    const std::size_t n = kRxCaseSets[i++];
                    std::vector<char16_t> members(kRxCaseSets + i, kRxCaseSets + i + n);
                    for (char16_t c : members) m[c] = members;
                    i += n;
                }
                return m;
            }();
            return sets;
        }

        void AddCaseEquivalents(Ranges &r)
        {
            const auto &sets = CaseSets();
            Ranges extra;
            for (const auto &x : r)
                for (char32_t c = x.first; c <= std::min<char32_t>(x.second, 0xFFFF); ++c)
                    if (const auto it = sets.find(static_cast<char16_t>(c)); it != sets.end())
                        for (char16_t e : it->second) extra.emplace_back(e, e);
            r.insert(r.end(), extra.begin(), extra.end());
            Normalize(r);
        }

        const RxSet *FindProperty(uview name)
        {
            const std::string n = Utf16ToUtf8(name);
            const auto *end = kRxProperties + std::size(kRxProperties);
            const auto *it = std::lower_bound(kRxProperties, end, n, [](const RxProperty &p, const std::string &key) { return std::strcmp(p.name, key.c_str()) < 0; });
            return it != end && n == it->name ? &it->set : nullptr;
        }

        bool IsBoundaryWordChar(char16_t c)
        {
            const RxSet &s = kRxBoundaryWord;
            for (std::size_t i = 0; i < s.count; ++i)
                if (c >= s.ranges[i].lo && c <= s.ranges[i].hi) return true;
            return false;
        }

        void AppendCodePoint(ustr &out, char32_t c)
        {
            char buf[16];
            std::snprintf(buf, sizeof buf, "\\x{%X}", static_cast<unsigned>(c));
            out += FromAscii(buf);
        }

        // A PCRE2 class for the set (surrogate code points cannot appear in a UTF pattern).
        ustr ClassOf(Ranges r)
        {
            r = Subtract(r, Ranges{{0xD800, 0xDFFF}});
            if (r.empty()) return u"[^\\x{0}-\\x{10FFFF}]"; // matches nothing
            if (r.size() == 1 && r[0].first == r[0].second)
            {
                ustr out;
                AppendCodePoint(out, r[0].first);
                return out;
            }
            ustr out = u"[";
            for (const auto &x : r)
            {
                AppendCodePoint(out, x.first);
                if (x.second != x.first)
                {
                    out += u'-';
                    AppendCodePoint(out, x.second);
                }
            }
            return out + u"]";
        }

        bool IsHex(char16_t c) { return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F'); }
        int HexValue(char16_t c) { return c <= u'9' ? c - u'0' : (c | 0x20) - u'a' + 10; }

        // ---- the translator -------------------------------------------------------------------
        class Translator
        {
        public:
            Translator(uview pattern, bool ignoreCase) : m_p(pattern) { m_scopes.push_back(Scope{ignoreCase, false}); }

            ustr Run()
            {
                while (m_i < m_p.size()) Element();
                return m_out;
            }

        private:
            struct Scope
            {
                bool ignoreCase, extended;
            };
            enum class Last { Nothing, Atom, Quantifier, LazyQuantifier };

            // A parsed escape: a single character, a set, or PCRE2 text to copy (anchors, backreferences).
            struct Escape
            {
                enum class Kind { Char, Set, Text } kind = Kind::Char;
                char32_t ch = 0;
                Ranges set;
                ustr text;
            };

            uview m_p;
            std::size_t m_i = 0;
            ustr m_out;
            std::vector<Scope> m_scopes;
            Last m_last = Last::Nothing;

            Scope &Current() { return m_scopes.back(); }

            [[noreturn]] void Error(const ustr &message) const
            {
                Throw("System.Text.RegularExpressions.RegexParseException",
                      u"Invalid pattern '" + ustr(m_p) + u"' at offset " + ToString(static_cast<long long>(m_i)) + u". " + message);
            }

            bool More() const { return m_i < m_p.size(); }
            char16_t Peek(std::size_t ahead = 0) const { return m_i + ahead < m_p.size() ? m_p[m_i + ahead] : 0; }

            // a literal code point, joining a surrogate pair
            char32_t ReadLiteral()
            {
                char32_t c = m_p[m_i++];
                if (c >= 0xD800 && c <= 0xDBFF && More() && Peek() >= 0xDC00 && Peek() <= 0xDFFF)
                    c = 0x10000 + ((c - 0xD800) << 10) + (m_p[m_i++] - 0xDC00);
                return c;
            }

            void EmitChar(char32_t c)
            {
                Ranges r{{c, c}};
                if (Current().ignoreCase && c <= 0xFFFF) AddCaseEquivalents(r);
                m_out += ClassOf(r);
            }

            Ranges PropertySet(bool negate)
            {
                if (Peek() != u'{') Error(u"Incomplete \\p{X} character escape.");
                const std::size_t close = m_p.find(u'}', m_i);
                if (close == uview::npos) Error(u"Incomplete \\p{X} character escape.");
                const uview name = m_p.substr(m_i + 1, close - m_i - 1);
                const RxSet *set = FindProperty(name);
                if (!set) Error(u"Unknown property '" + ustr(name) + u"'.");
                m_i = close + 1;
                return Finish(FromTable(*set), negate);
            }

            // IgnoreCase closes the positive set under case equivalence (so \p{Lu} matches 'a');
            // a negation (\P, \W, \S, \D) applies afterwards (so \P{Ll} does not match 'A').
            Ranges Finish(Ranges positive, bool negate)
            {
                if (Current().ignoreCase) AddCaseEquivalents(positive);
                return negate ? Complement(positive) : positive;
            }

            Escape ReadEscape(bool inClass)
            {
                ++m_i; // the backslash
                if (!More()) Error(u"Illegal \\ at end of pattern.");
                const char16_t c = m_p[m_i++];
                Escape e;
                const auto set = [&](Ranges r) {
                    e.kind = Escape::Kind::Set;
                    e.set = std::move(r);
                    return e;
                };
                const auto named = [&](const RxSet &table, bool negate) { return set(Finish(FromTable(table), negate)); };
                const auto ch = [&](char32_t v) {
                    e.ch = v;
                    return e;
                };
                switch (c)
                {
                case u'w': return named(kRxWord, false);
                case u'W': return named(kRxWord, true);
                case u's': return named(kRxSpace, false);
                case u'S': return named(kRxSpace, true);
                case u'd': return named(kRxDigit, false);
                case u'D': return named(kRxDigit, true);
                case u'p': return set(PropertySet(false));
                case u'P': return set(PropertySet(true));
                case u'a': return ch(7);
                case u'e': return ch(27);
                case u'f': return ch(12);
                case u'n': return ch(10);
                case u'r': return ch(13);
                case u't': return ch(9);
                case u'v': return ch(11);
                case u'x':
                    if (!IsHex(Peek()) || !IsHex(Peek(1))) Error(u"Insufficient or invalid hexadecimal digits.");
                    m_i += 2;
                    return ch(static_cast<char32_t>(HexValue(m_p[m_i - 2]) * 16 + HexValue(m_p[m_i - 1])));
                case u'u':
                {
                    char32_t v = 0;
                    for (int k = 0; k < 4; ++k)
                    {
                        if (!IsHex(Peek())) Error(u"Insufficient or invalid hexadecimal digits.");
                        v = v * 16 + static_cast<char32_t>(HexValue(m_p[m_i++]));
                    }
                    return ch(v);
                }
                case u'c':
                {
                    const char16_t l = Peek();
                    if (!((l >= u'@' && l <= u'_') || (l >= u'a' && l <= u'z'))) Error(u"Unrecognized control character.");
                    ++m_i;
                    return ch(static_cast<char32_t>((l >= u'a' ? l - 32 : l) - u'@'));
                }
                case u'0':
                {
                    char32_t v = 0;
                    for (int k = 0; k < 2 && Peek() >= u'0' && Peek() <= u'7'; ++k) v = v * 8 + (m_p[m_i++] - u'0');
                    return ch(v);
                }
                default: break;
                }
                if (inClass)
                {
                    if (c == u'b') return ch(8);
                    if (IsBoundaryWordChar(c)) Error(u"Unrecognized escape sequence \\" + ustr(1, c) + u".");
                    return ch(c);
                }
                e.kind = Escape::Kind::Text;
                if (c == u'b' || c == u'B')
                {
                    // .NET's \b: between a word character (its own definition) and anything else
                    const ustr w = ClassOf(FromTable(kRxBoundaryWord));
                    e.text = c == u'b' ? u"(?:(?<=" + w + u")(?!" + w + u")|(?<!" + w + u")(?=" + w + u"))"
                                       : u"(?:(?<=" + w + u")(?=" + w + u")|(?<!" + w + u")(?!" + w + u"))";
                    return e;
                }
                if (c == u'A' || c == u'z' || c == u'Z' || c == u'G')
                {
                    e.text = ustr(u"\\") + c;
                    return e;
                }
                if (c >= u'1' && c <= u'9')
                {
                    e.text = ustr(u"\\") + c;
                    while (Peek() >= u'0' && Peek() <= u'9') e.text += m_p[m_i++];
                    return e;
                }
                if (c == u'k' && (Peek() == u'<' || Peek() == u'\''))
                {
                    const char16_t close = Peek() == u'<' ? u'>' : u'\'';
                    const std::size_t end = m_p.find(close, m_i + 1);
                    if (end == uview::npos) Error(u"Malformed \\k<...> named back reference.");
                    e.text = u"\\k<" + ustr(m_p.substr(m_i + 1, end - m_i - 1)) + u">";
                    m_i = end + 1;
                    return e;
                }
                if (IsBoundaryWordChar(c)) Error(u"Unrecognized escape sequence \\" + ustr(1, c) + u".");
                e.kind = Escape::Kind::Char;
                e.ch = c;
                return e;
            }

            // [...] -> a set, after the opening bracket
            Ranges ReadClass()
            {
                bool negate = false;
                if (Peek() == u'^')
                {
                    negate = true;
                    ++m_i;
                }
                Ranges literals, sets, subtract;
                bool first = true, hasSubtraction = false;
                while (true)
                {
                    if (!More()) Error(u"Unterminated [] set.");
                    char16_t c = Peek();
                    if (c == u']' && !first)
                    {
                        ++m_i;
                        break;
                    }
                    if (c == u'-' && Peek(1) == u'[' && !first)
                    {
                        m_i += 2;
                        subtract = ReadClass();
                        hasSubtraction = true;
                        if (Peek() != u']') Error(u"A subtraction must be the last element in a character class.");
                        ++m_i;
                        break;
                    }
                    first = false;
                    char32_t lo;
                    if (c == u'\\')
                    {
                        Escape e = ReadEscape(true);
                        if (e.kind == Escape::Kind::Set)
                        {
                            if (Peek() == u'-' && Peek(1) != u']' && Peek(1) != u'[') Error(u"Cannot include class \\w in character range.");
                            sets.insert(sets.end(), e.set.begin(), e.set.end());
                            continue;
                        }
                        lo = e.ch;
                    }
                    else
                        lo = ReadLiteral();
                    char32_t hi = lo;
                    if (Peek() == u'-' && Peek(1) != u']' && Peek(1) != u'[' && m_i + 1 < m_p.size())
                    {
                        ++m_i;
                        if (Peek() == u'\\')
                        {
                            Escape e = ReadEscape(true);
                            if (e.kind == Escape::Kind::Set) Error(u"Cannot include class in character range.");
                            hi = e.ch;
                        }
                        else
                            hi = ReadLiteral();
                        if (hi < lo) Error(u"[x-y] range in reverse order.");
                    }
                    literals.emplace_back(lo, hi);
                }
                Normalize(literals);
                if (Current().ignoreCase) AddCaseEquivalents(literals);
                Ranges all = literals;
                all.insert(all.end(), sets.begin(), sets.end());
                Normalize(all);
                if (negate) all = Complement(all);
                if (hasSubtraction) all = Subtract(all, subtract);
                return all;
            }

            void Quantifier(const ustr &text, char16_t first)
            {
                if (m_last == Last::Nothing) Error(u"Quantifier '" + ustr(1, first) + u"' following nothing.");
                if (m_last == Last::Quantifier && first == u'?' && text == u"?")
                {
                    m_out += text; // lazy
                    m_last = Last::LazyQuantifier;
                    return;
                }
                if (m_last == Last::Quantifier || m_last == Last::LazyQuantifier) Error(u"Nested quantifier '" + ustr(1, first) + u"'.");
                m_out += text;
                m_last = Last::Quantifier;
            }

            // {n}, {n,}, {n,m}: anything else is literal text in .NET
            std::size_t QuantifierBraceLength() const
            {
                std::size_t j = m_i + 1;
                const auto digits = [&] {
                    const std::size_t start = j;
                    while (j < m_p.size() && m_p[j] >= u'0' && m_p[j] <= u'9') ++j;
                    return j > start;
                };
                if (!digits()) return 0;
                if (j < m_p.size() && m_p[j] == u',')
                {
                    ++j;
                    digits();
                }
                if (j < m_p.size() && m_p[j] == u'}') return j + 1 - m_i;
                return 0;
            }

            void Group()
            {
                ++m_i; // (
                Scope scope = Current();
                if (Peek() != u'?')
                {
                    m_out += u'(';
                    m_scopes.push_back(scope);
                    m_last = Last::Nothing;
                    return;
                }
                ++m_i; // ?
                const char16_t c = Peek();
                if (c == u'#')
                {
                    const std::size_t close = m_p.find(u')', m_i);
                    if (close == uview::npos) Error(u"Unterminated (?#...) comment.");
                    m_i = close + 1;
                    return;
                }
                // options: (?imnsx-imnsx) or (?imnsx-imnsx:...)
                std::size_t j = m_i;
                bool on = true, any = false;
                Scope changed = scope;
                ustr pass;
                while (j < m_p.size() && std::u16string_view(u"imnsx-").find(m_p[j]) != std::u16string_view::npos)
                {
                    const char16_t o = m_p[j++];
                    any = true;
                    if (o == u'-')
                    {
                        on = false;
                        pass += o;
                    }
                    else if (o == u'i')
                        changed.ignoreCase = on;
                    else if (o == u'x')
                        changed.extended = on;
                    else
                        pass += o;
                }
                if (any && j < m_p.size() && (m_p[j] == u')' || m_p[j] == u':'))
                {
                    if (pass == u"-") pass.clear();
                    if (m_p[j] == u')')
                    {
                        if (!pass.empty()) m_out += u"(?" + pass + u")";
                        Current() = changed;
                        m_i = j + 1;
                        return;
                    }
                    m_out += u"(?" + pass + u":";
                    m_scopes.push_back(changed);
                    m_i = j + 1;
                    m_last = Last::Nothing;
                    return;
                }
                if (c == u'\'')
                {
                    const std::size_t close = m_p.find(u'\'', m_i + 1);
                    if (close == uview::npos) Error(u"Unrecognized grouping construct.");
                    m_out += u"(?<" + ustr(m_p.substr(m_i + 1, close - m_i - 1)) + u">";
                    m_i = close + 1;
                }
                else if (c == u'<' && Peek(1) != u'=' && Peek(1) != u'!')
                {
                    const std::size_t close = m_p.find(u'>', m_i);
                    if (close == uview::npos) Error(u"Unrecognized grouping construct.");
                    m_out += u"(?" + ustr(m_p.substr(m_i, close + 1 - m_i));
                    m_i = close + 1;
                }
                else if (c == u':' || c == u'=' || c == u'!' || c == u'>')
                {
                    m_out += ustr(u"(?") + c;
                    ++m_i;
                }
                else if (c == u'<')
                {
                    m_out += ustr(u"(?<") + Peek(1);
                    m_i += 2;
                }
                else if (c == u'(')
                {
                    m_out += u"(?";
                }
                else
                    Error(u"Unrecognized grouping construct.");
                m_scopes.push_back(scope);
                m_last = Last::Nothing;
            }

            void Element()
            {
                const char16_t c = Peek();
                if (Current().extended && (c == u' ' || c == u'\t' || c == u'\r' || c == u'\n' || c == u'\f' || c == u'\v'))
                {
                    ++m_i;
                    return;
                }
                if (Current().extended && c == u'#')
                {
                    while (More() && Peek() != u'\n') ++m_i;
                    return;
                }
                switch (c)
                {
                case u'\\':
                {
                    Escape e = ReadEscape(false);
                    if (e.kind == Escape::Kind::Char) EmitChar(e.ch);
                    else if (e.kind == Escape::Kind::Set) m_out += ClassOf(e.set);
                    else m_out += e.text;
                    m_last = Last::Atom;
                    return;
                }
                case u'[':
                    ++m_i;
                    m_out += ClassOf(ReadClass());
                    m_last = Last::Atom;
                    return;
                case u'(':
                    Group();
                    return;
                case u')':
                    if (m_scopes.size() <= 1) Error(u"Too many )'s.");
                    m_scopes.pop_back();
                    m_out += u')';
                    ++m_i;
                    m_last = Last::Atom;
                    return;
                case u'|':
                    m_out += u'|';
                    ++m_i;
                    m_last = Last::Nothing;
                    return;
                case u'*':
                case u'+':
                case u'?':
                    ++m_i;
                    Quantifier(ustr(1, c), c);
                    return;
                case u'{':
                    if (const std::size_t n = QuantifierBraceLength())
                    {
                        const ustr text(m_p.substr(m_i, n));
                        m_i += n;
                        Quantifier(text, u'{');
                        return;
                    }
                    ++m_i;
                    m_out += u"\\{";
                    m_last = Last::Atom;
                    return;
                case u'^':
                case u'$':
                case u'.':
                    m_out += c;
                    ++m_i;
                    m_last = Last::Atom;
                    return;
                default:
                    EmitChar(ReadLiteral());
                    m_last = Last::Atom;
                    return;
                }
            }
        };
    }

    struct NetRegex::Impl
    {
        pcre2_code *code = nullptr;
    };

    NetRegex::NetRegex(uview pattern, bool ignoreCase, bool singleline) : m_impl(std::make_unique<Impl>())
    {
        const ustr translated = Translator(pattern, ignoreCase).Run();
        // '.' excludes only '\n' (unless Singleline); '$' also matches before a final '\n'.
        pcre2_compile_context *context = pcre2_compile_context_create(nullptr);
        pcre2_set_newline(context, PCRE2_NEWLINE_LF);
        std::uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF;
        if (singleline) options |= PCRE2_DOTALL;
        int errorCode = 0;
        PCRE2_SIZE errorOffset = 0;
        m_impl->code = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(translated.data()), translated.size(), options, &errorCode,
                                     &errorOffset, context);
        pcre2_compile_context_free(context);
        if (!m_impl->code)
        {
            PCRE2_UCHAR buffer[256];
            pcre2_get_error_message(errorCode, buffer, 256);
            Throw("System.Text.RegularExpressions.RegexParseException",
                  u"Invalid pattern '" + ustr(pattern) + u"'. " + ustr(reinterpret_cast<const char16_t *>(buffer)));
        }
        pcre2_jit_compile(m_impl->code, PCRE2_JIT_COMPLETE); // best effort
    }

    NetRegex::~NetRegex()
    {
        if (m_impl && m_impl->code) pcre2_code_free(m_impl->code);
    }

    std::vector<NetRegex::Group> NetRegex::Match(uview input) const
    {
        std::vector<Group> groups;
        pcre2_match_data *md = pcre2_match_data_create_from_pattern(m_impl->code, nullptr);
        const int rc = pcre2_match(m_impl->code, reinterpret_cast<PCRE2_SPTR>(input.data()), input.size(), 0, 0, md, nullptr);
        if (rc > 0)
        {
            const PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
            const std::uint32_t count = pcre2_get_ovector_count(md);
            for (std::uint32_t i = 0; i < count; ++i)
            {
                Group g;
                if (static_cast<int>(i) < rc && ov[2 * i] != PCRE2_UNSET)
                {
                    g.success = true;
                    g.index = ov[2 * i];
                    g.length = ov[2 * i + 1] - ov[2 * i];
                }
                groups.push_back(g);
            }
        }
        pcre2_match_data_free(md);
        return groups;
    }

    bool NetRegex::IsMatch(uview input) const
    {
        return !Match(input).empty();
    }
}
