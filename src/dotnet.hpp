// Small reimplementations of the .NET BCL behaviour the C# installer depends on:
// exceptions (type name + message), System.IO.Path, System.Version and the primitive
// Parse methods. Each follows the .NET 9 source, including the platform differences
// between Windows and Linux builds (directory separator, rooted paths).
#pragma once

#include "text.hpp"

#include <stdexcept>
#include <memory>
#include <string>

namespace fomod
{
    // An exception carrying the .NET exception type it stands for, so error strings
    // handed back over the ABI read like the original ("System.IO.FileNotFoundException: ...").
    class NetException : public std::exception
    {
    public:
        NetException(std::string type, ustr message);
        NetException(std::string type, ustr message, const NetException &inner);
        const char *what() const noexcept override { return m_what.c_str(); }
        const std::string &Type() const { return m_type; }
        const ustr &Message() const { return m_message; }
        // Equivalent of Exception.ToString() without a stack trace.
        ustr ToNetString() const;

    private:
        std::string m_type;
        ustr m_message;
        std::shared_ptr<const NetException> m_inner;
        std::string m_what;
    };

    [[noreturn]] void Throw(const char *type, const ustr &message);
    // with an InnerException
    [[noreturn]] void Throw(const char *type, const ustr &message, const char *innerType, const ustr &innerMessage);
    [[noreturn]] void ThrowNullReference();
    // Enumerable extension methods on a null list
    [[noreturn]] void ThrowArgumentNullSource();

    // Exception.ToString() for anything thrown inside the engine.
    ustr DescribeException(const std::exception &e);

    namespace path
    {
#ifdef _WIN32
        inline constexpr char16_t DirectorySeparatorChar = u'\\';
#else
        inline constexpr char16_t DirectorySeparatorChar = u'/';
#endif
        inline constexpr char16_t AltDirectorySeparatorChar = u'/';

        bool IsDirectorySeparator(char16_t c);
        bool IsPathRooted(uview p);
        ustr Combine(uview a, uview b);
        // Path.GetFileName: null in -> null out.
        nstr GetFileName(const nstr &p);
        ustr GetFileName(uview p);
        nstr GetDirectoryName(const nstr &p);
        ustr GetExtension(uview p);
        ustr GetFileNameWithoutExtension(uview p);
    }

    // System.Version
    class Version
    {
    public:
        Version() = default;
        Version(int major, int minor, int build = -1, int revision = -1);
        // new Version(string): throws ArgumentNullException / ArgumentException /
        // FormatException / ArgumentOutOfRangeException / OverflowException like .NET.
        static Version Parse(const nstr &s);
        ustr ToString() const;
        int Major() const { return m_major; }
        int Minor() const { return m_minor; }
        int Compare(const Version &other) const;
        bool operator<(const Version &o) const { return Compare(o) < 0; }
        bool operator>=(const Version &o) const { return Compare(o) >= 0; }

    private:
        int m_major = 0, m_minor = 0, m_build = -1, m_revision = -1;
    };

    // Boolean.Parse
    bool ParseBoolean(uview s);
    // Int32.Parse (NumberStyles.Integer, invariant culture)
    int ParseInt32(uview s);
    // Decimal.Parse of an integral value clamped into Int32 range (Parser10.ReadFileInfo)
    int ParseDecimalClampedToInt32(uview s);
    // UInt32.Parse(s, NumberStyles.HexNumber)
    std::uint32_t ParseHexUInt32(uview s);
}
