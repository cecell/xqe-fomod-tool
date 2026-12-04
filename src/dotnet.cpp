#include "dotnet.hpp"

#include <limits>

namespace fomod
{
    NetException::NetException(std::string type, ustr message)
        : m_type(std::move(type)), m_message(std::move(message))
    {
        m_what = m_type + ": " + Utf16ToUtf8(m_message);
    }

    NetException::NetException(std::string type, ustr message, const NetException &inner)
        : NetException(std::move(type), std::move(message))
    {
        m_inner = std::make_shared<const NetException>(inner);
    }

    // Exception.ToString() without the stack trace
    ustr NetException::ToNetString() const
    {
        ustr s = FromAscii(m_type) + u": " + m_message;
        if (m_inner) s += u"\n ---> " + m_inner->ToNetString() + u"\n   --- End of inner exception stack trace ---";
        return s;
    }

    void Throw(const char *type, const ustr &message)
    {
        throw NetException(type, message);
    }

    void Throw(const char *type, const ustr &message, const char *innerType, const ustr &innerMessage)
    {
        throw NetException(type, message, NetException(innerType, innerMessage));
    }

    void ThrowNullReference()
    {
        Throw("System.NullReferenceException", u"Object reference not set to an instance of an object.");
    }

    void ThrowArgumentNullSource()
    {
        Throw("System.ArgumentNullException", u"Value cannot be null. (Parameter 'source')");
    }

    ustr DescribeException(const std::exception &e)
    {
        if (const auto *ne = dynamic_cast<const NetException *>(&e))
            return ne->ToNetString();
        if (dynamic_cast<const std::bad_alloc *>(&e))
            return u"System.OutOfMemoryException: Insufficient memory to continue the execution of the program.";
        return u"System.Exception: " + Utf8ToUtf16(e.what());
    }

    namespace path
    {
        namespace
        {
#ifdef _WIN32
            bool IsValidDriveChar(char16_t c)
            {
                return (c >= u'A' && c <= u'Z') || (c >= u'a' && c <= u'z');
            }
#endif

            std::size_t GetRootLength(uview p)
            {
#ifdef _WIN32
                // Simplified PathInternal.Windows.GetRootLength: drive roots, rooted paths
                // and UNC / device prefixes.
                const std::size_t n = p.size();
                if (n >= 2 && IsDirectorySeparator(p[0]) && IsDirectorySeparator(p[1]))
                {
                    std::size_t i = 2;
                    // Device paths (\\?\ and \\.\) keep their own prefix.
                    if (n >= 4 && (p[2] == u'?' || p[2] == u'.') && IsDirectorySeparator(p[3]))
                        return 4;
                    // UNC: \\server\share
                    int parts = 0;
                    while (i < n && parts < 2)
                    {
                        if (IsDirectorySeparator(p[i]))
                            ++parts;
                        if (parts < 2) ++i;
                    }
                    return i;
                }
                if (n >= 1 && IsDirectorySeparator(p[0]))
                    return 1;
                if (n >= 2 && p[1] == u':' && IsValidDriveChar(p[0]))
                    return (n >= 3 && IsDirectorySeparator(p[2])) ? 3 : 2;
                return 0;
#else
                return (!p.empty() && p[0] == u'/') ? 1 : 0;
#endif
            }

            bool IsEffectivelyEmpty(uview p)
            {
#ifdef _WIN32
                for (char16_t c : p)
                    if (c != u' ') return false;
                return true;
#else
                return p.empty();
#endif
            }

            ustr NormalizeDirectorySeparators(const ustr &p)
            {
                if (p.empty()) return p;
#ifdef _WIN32
                bool normalized = true;
                for (std::size_t i = 0; i < p.size(); ++i)
                {
                    const char16_t c = p[i];
                    if (IsDirectorySeparator(c) &&
                        (c != DirectorySeparatorChar || (i > 0 && i + 1 < p.size() && IsDirectorySeparator(p[i + 1]))))
                    {
                        normalized = false;
                        break;
                    }
                }
                if (normalized) return p;
                ustr out;
                std::size_t start = 0;
                if (IsDirectorySeparator(p[0]))
                {
                    start = 1;
                    out.push_back(DirectorySeparatorChar);
                }
                for (std::size_t i = start; i < p.size(); ++i)
                {
                    char16_t c = p[i];
                    if (IsDirectorySeparator(c))
                    {
                        if (i + 1 < p.size() && IsDirectorySeparator(p[i + 1])) continue;
                        c = DirectorySeparatorChar;
                    }
                    out.push_back(c);
                }
                return out;
#else
                bool normalized = true;
                for (std::size_t i = 0; i + 1 < p.size(); ++i)
                    if (IsDirectorySeparator(p[i]) && IsDirectorySeparator(p[i + 1]))
                    {
                        normalized = false;
                        break;
                    }
                if (normalized) return p;
                ustr out;
                for (std::size_t i = 0; i < p.size(); ++i)
                {
                    if (IsDirectorySeparator(p[i]) && i + 1 < p.size() && IsDirectorySeparator(p[i + 1])) continue;
                    out.push_back(p[i]);
                }
                return out;
#endif
            }
        }

        bool IsDirectorySeparator(char16_t c)
        {
#ifdef _WIN32
            return c == u'\\' || c == u'/';
#else
            return c == u'/';
#endif
        }

        bool IsPathRooted(uview p)
        {
#ifdef _WIN32
            return (!p.empty() && IsDirectorySeparator(p[0])) || (p.size() >= 2 && IsValidDriveChar(p[0]) && p[1] == u':');
#else
            return !p.empty() && p[0] == u'/';
#endif
        }

        ustr Combine(uview a, uview b)
        {
            if (b.empty()) return ustr(a);
            if (a.empty()) return ustr(b);
            if (IsPathRooted(b)) return ustr(b);
            const bool hasSeparator = IsDirectorySeparator(a.back()) || IsDirectorySeparator(b.front());
            ustr out(a);
            if (!hasSeparator) out.push_back(DirectorySeparatorChar);
            out.append(b);
            return out;
        }

        ustr GetFileName(uview p)
        {
            const std::size_t root = GetRootLength(p);
            std::ptrdiff_t i = static_cast<std::ptrdiff_t>(p.size()) - 1;
            for (; i >= 0; --i)
                if (IsDirectorySeparator(p[static_cast<std::size_t>(i)]))
                    break;
            const std::size_t from = (i < static_cast<std::ptrdiff_t>(root)) ? root : static_cast<std::size_t>(i + 1);
            return ustr(p.substr(std::min(from, p.size())));
        }

        nstr GetFileName(const nstr &p)
        {
            if (!p) return std::nullopt;
            return GetFileName(uview(*p));
        }

        nstr GetDirectoryName(const nstr &pp)
        {
            if (!pp || IsEffectivelyEmpty(*pp)) return std::nullopt;
            const uview p = *pp;
            const std::size_t rootLength = GetRootLength(p);
            std::size_t end = p.size();
            if (end <= rootLength) return std::nullopt;
            while (end > rootLength && !IsDirectorySeparator(p[--end]))
            {
            }
            while (end > rootLength && IsDirectorySeparator(p[end - 1]))
                --end;
            return NormalizeDirectorySeparators(ustr(p.substr(0, end)));
        }

        ustr GetExtension(uview p)
        {
            const std::size_t n = p.size();
            for (std::size_t k = n; k-- > 0;)
            {
                const char16_t c = p[k];
                if (c == u'.')
                    return k != n - 1 ? ustr(p.substr(k)) : ustr();
                if (IsDirectorySeparator(c)) break;
            }
            return ustr();
        }

        ustr GetFileNameWithoutExtension(uview p)
        {
            ustr name = GetFileName(p);
            const auto dot = name.rfind(u'.');
            return dot == ustr::npos ? name : name.substr(0, dot);
        }
    }

    // ---------------------------------------------------------------------------------
    namespace
    {
        bool IsNumberWhite(char16_t c)
        {
            return c == 0x20 || (c >= 0x09 && c <= 0x0D);
        }

        ustr Quoted(uview s)
        {
            return u"'" + ustr(s) + u"'";
        }

        [[noreturn]] void ThrowFormat(uview s)
        {
            Throw("System.FormatException", u"The input string " + Quoted(s) + u" was not in a correct format.");
        }

        // Parses [ws][sign]digits[ws][\0...] into a 128-bit-ish magnitude; reports overflow
        // past `limit`.
        bool ParseIntegerCore(uview s, bool &negative, unsigned long long &value, unsigned long long limit, bool &overflow)
        {
            std::size_t i = 0, n = s.size();
            while (n > 0 && s[n - 1] == u'\0') --n;
            while (i < n && IsNumberWhite(s[i])) ++i;
            while (n > i && IsNumberWhite(s[n - 1])) --n;
            negative = false;
            if (i < n && (s[i] == u'+' || s[i] == u'-'))
            {
                negative = s[i] == u'-';
                ++i;
            }
            if (i >= n) return false;
            value = 0;
            overflow = false;
            for (; i < n; ++i)
            {
                const char16_t c = s[i];
                if (c < u'0' || c > u'9') return false;
                if (!overflow)
                {
                    value = value * 10 + static_cast<unsigned>(c - u'0');
                    if (value > limit) overflow = true;
                }
            }
            return true;
        }
    }

    int ParseInt32(uview s)
    {
        bool negative = false, overflow = false;
        unsigned long long v = 0;
        if (!ParseIntegerCore(s, negative, v, 0x80000000ULL, overflow))
            ThrowFormat(s);
        if (overflow || (!negative && v > 0x7FFFFFFFULL))
            Throw("System.OverflowException", u"Value was either too large or too small for an Int32.");
        return negative ? static_cast<int>(-static_cast<long long>(v)) : static_cast<int>(v);
    }

    int ParseDecimalClampedToInt32(uview s)
    {
        // The schema restricts the attribute to xs:integer, so only the integral subset of
        // Decimal.Parse matters. Decimal holds up to 79228162514264337593543950335.
        std::size_t i = 0, n = s.size();
        while (n > 0 && s[n - 1] == u'\0') --n;
        while (i < n && IsNumberWhite(s[i])) ++i;
        while (n > i && IsNumberWhite(s[n - 1])) --n;
        bool negative = false;
        if (i < n && (s[i] == u'+' || s[i] == u'-'))
        {
            negative = s[i] == u'-';
            ++i;
        }
        // trailing sign (NumberStyles.AllowTrailingSign)
        if (i < n && (s[n - 1] == u'+' || s[n - 1] == u'-') && n - 1 > i)
        {
            negative = negative || s[n - 1] == u'-';
            --n;
        }
        if (i >= n) ThrowFormat(s);
        ustr digits;
        for (; i < n; ++i)
        {
            const char16_t c = s[i];
            if (c == u',') continue; // AllowThousands
            if (c < u'0' || c > u'9') ThrowFormat(s);
            if (digits.empty() && c == u'0') continue;
            digits.push_back(c);
        }
        static const ustr kMax = u"79228162514264337593543950335";
        if (digits.size() > kMax.size() || (digits.size() == kMax.size() && digits > kMax))
            Throw("System.OverflowException", u"Value was either too large or too small for a Decimal.");
        if (digits.size() > 10)
            return negative ? std::numeric_limits<int>::min() : std::numeric_limits<int>::max();
        long long v = 0;
        for (char16_t c : digits) v = v * 10 + (c - u'0');
        if (negative) v = -v;
        if (v > std::numeric_limits<int>::max()) return std::numeric_limits<int>::max();
        if (v < std::numeric_limits<int>::min()) return std::numeric_limits<int>::min();
        return static_cast<int>(v);
    }

    std::uint32_t ParseHexUInt32(uview s)
    {
        std::size_t i = 0, n = s.size();
        while (n > 0 && s[n - 1] == u'\0') --n;
        while (i < n && IsNumberWhite(s[i])) ++i;
        while (n > i && IsNumberWhite(s[n - 1])) --n;
        if (i >= n) ThrowFormat(s);
        unsigned long long v = 0;
        bool overflow = false;
        for (; i < n; ++i)
        {
            const char16_t c = s[i];
            int d;
            if (c >= u'0' && c <= u'9') d = c - u'0';
            else if (c >= u'a' && c <= u'f') d = c - u'a' + 10;
            else if (c >= u'A' && c <= u'F') d = c - u'A' + 10;
            else ThrowFormat(s);
            if (!overflow)
            {
                v = (v << 4) | static_cast<unsigned>(d);
                if (v > 0xFFFFFFFFULL) overflow = true;
            }
        }
        if (overflow)
            Throw("System.OverflowException", u"Value was either too large or too small for a UInt32.");
        return static_cast<std::uint32_t>(v);
    }

    bool ParseBoolean(uview s)
    {
        std::size_t b = 0, e = s.size();
        while (b < e && (IsWhiteSpace(s[b]) || s[b] == u'\0')) ++b;
        while (e > b && (IsWhiteSpace(s[e - 1]) || s[e - 1] == u'\0')) --e;
        const uview t = s.substr(b, e - b);
        if (EqualsIgnoreCase(t, u"True")) return true;
        if (EqualsIgnoreCase(t, u"False")) return false;
        Throw("System.FormatException", u"String " + Quoted(s) + u" was not recognized as a valid Boolean.");
    }

    // ---------------------------------------------------------------------------------
    Version::Version(int major, int minor, int build, int revision)
        : m_major(major), m_minor(minor), m_build(build), m_revision(revision)
    {
    }

    Version Version::Parse(const nstr &in)
    {
        if (!in)
            Throw("System.ArgumentNullException", u"Value cannot be null. (Parameter 'input')");
        const uview s = *in;
        const auto tooShortOrLong = [] {
            Throw("System.ArgumentException", u"Version string portion was too short or too long. (Parameter 'input')");
        };
        std::vector<uview> parts;
        std::size_t start = 0;
        while (true)
        {
            const auto dot = s.find(u'.', start);
            if (dot == uview::npos)
            {
                parts.push_back(s.substr(start));
                break;
            }
            parts.push_back(s.substr(start, dot - start));
            start = dot + 1;
        }
        if (parts.size() < 2 || parts.size() > 4) tooShortOrLong();
        int c[4] = {0, 0, -1, -1};
        for (std::size_t i = 0; i < parts.size(); ++i)
        {
            c[i] = ParseInt32(parts[i]);
            if (c[i] < 0)
            {
                // ArgumentOutOfRangeException.Message appends the actual value on a new line
#ifdef _WIN32
                const char16_t *newline = u"\r\n";
#else
                const char16_t *newline = u"\n";
#endif
                Throw("System.ArgumentOutOfRangeException", u"input ('" + fomod::ToString(c[i]) +
                                                                u"') must be a non-negative value. (Parameter 'input')" + newline +
                                                                u"Actual value was " + fomod::ToString(c[i]) + u".");
            }
        }
        return Version(c[0], c[1], c[2], c[3]);
    }

    ustr Version::ToString() const
    {
        ustr out = fomod::ToString(m_major) + u"." + fomod::ToString(m_minor);
        if (m_build >= 0)
        {
            out += u"." + fomod::ToString(m_build);
            if (m_revision >= 0) out += u"." + fomod::ToString(m_revision);
        }
        return out;
    }

    int Version::Compare(const Version &o) const
    {
        if (m_major != o.m_major) return m_major > o.m_major ? 1 : -1;
        if (m_minor != o.m_minor) return m_minor > o.m_minor ? 1 : -1;
        if (m_build != o.m_build) return m_build > o.m_build ? 1 : -1;
        if (m_revision != o.m_revision) return m_revision > o.m_revision ? 1 : -1;
        return 0;
    }
}
