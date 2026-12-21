// Small helpers on UTF-8 strings and paths, shared by the parts of fomod-tool that look at a mod's files.
#pragma once

#include "text.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace fomod::strings
{
    inline std::string Lower(const std::string &s)
    {
        return Utf16ToUtf8(ToLowerInvariant(Utf8ToUtf16(s)));
    }

    // '/' separators, no "./" or leading '/', no doubled or trailing separators.
    inline std::string Slashes(std::string s)
    {
        std::replace(s.begin(), s.end(), '\\', '/');
        std::string out;
        for (char c : s)
            if (!(c == '/' && (out.empty() || out.back() == '/'))) out += c;
        while (out.size() >= 2 && out.compare(0, 2, "./") == 0) out.erase(0, 2);
        while (!out.empty() && out.back() == '/') out.pop_back();
        return out;
    }

    inline std::string Key(const std::string &s) { return Lower(Slashes(s)); }

    inline std::string FileName(const std::string &path)
    {
        const auto p = path.find_last_of('/');
        return p == std::string::npos ? path : path.substr(p + 1);
    }

    inline std::string DirOf(const std::string &path)
    {
        const auto p = path.find_last_of('/');
        return p == std::string::npos ? std::string() : path.substr(0, p);
    }

    inline std::string Ext(const std::string &path)
    {
        const std::string name = FileName(path);
        const auto p = name.find_last_of('.');
        return p == std::string::npos ? std::string() : Lower(name.substr(p + 1));
    }

    inline bool StartsWith(const std::string &s, const std::string &prefix)
    {
        return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
    }

    inline std::string Quote(const std::string &s) { return "\"" + s + "\""; }

    inline std::string Files(std::size_t n) { return std::to_string(n) + (n == 1 ? " file" : " files"); }

    inline std::string Cap(std::string s)
    {
        if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
        return s;
    }

    inline std::string List(const std::vector<std::string> &items, std::size_t max = 6)
    {
        std::string out;
        for (std::size_t i = 0; i < items.size() && i < max; ++i) out += (i ? ", " : "") + items[i];
        if (items.size() > max) out += " and " + std::to_string(items.size() - max) + " more";
        return out;
    }
}
