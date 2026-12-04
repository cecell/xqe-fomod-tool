#include "delegates.hpp"

#include "dotnet.hpp"
#include "json.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>

namespace fomod
{
    ustr SerializeHeaderImage(const HeaderImage &image)
    {
        JsonWriter w;
        w.BeginObject();
        w.PropOpt("path", image.path);
        w.PropBool("showFade", image.showFade);
        w.PropInt("height", image.height);
        w.EndObject();
        return w.Str();
    }

    ustr SerializeInstallerSteps(const std::vector<UiStep> &steps)
    {
        JsonWriter w;
        w.BeginArray();
        for (const auto &step : steps)
        {
            w.BeginObject();
            w.PropInt("id", step.id);
            w.PropOpt("name", step.name);
            w.PropBool("visible", step.visible);
            w.Name("optionalFileGroups").BeginObject();
            if (step.groups)
            {
                w.Name("group").BeginArray();
                for (const auto &group : *step.groups)
                {
                    w.BeginObject();
                    w.PropInt("id", group.id);
                    w.PropOpt("name", group.name);
                    w.PropOpt("type", group.type);
                    w.Name("options").BeginArray();
                    for (const auto &option : group.options)
                    {
                        w.BeginObject();
                        w.PropInt("id", option.id);
                        w.PropBool("selected", option.selected);
                        w.PropBool("preset", option.preset);
                        w.PropOpt("name", option.name);
                        w.PropOpt("description", option.description);
                        w.PropOpt("image", option.image);
                        w.PropOpt("type", option.type);
                        w.PropOpt("conditionMsg", option.conditionMsg);
                        w.EndObject();
                    }
                    w.EndArray();
                    w.EndObject();
                }
                w.EndArray();
            }
            w.PropOpt("order", step.order);
            w.EndObject();
            w.EndObject();
        }
        w.EndArray();
        return w.Str();
    }

    // ---------------------------------------------------------------------------------
    namespace
    {
        std::filesystem::path ToFsPath(uview p)
        {
#ifdef _WIN32
            return std::filesystem::path(std::wstring(p.begin(), p.end()));
#else
            const std::string u8 = Utf16ToUtf8(p);
            return std::filesystem::path(u8);
#endif
        }

        std::mutex g_fsMutex;
        std::shared_ptr<IFileSystem> g_fs = std::make_shared<DefaultFileSystem>();
    }

    std::optional<std::vector<std::uint8_t>> DefaultFileSystem::ReadFileContent(uview filePath, int offset, int length)
    {
        std::error_code ec;
        const auto p = ToFsPath(filePath);
        if (filePath.empty() || !std::filesystem::is_regular_file(p, ec) || ec)
            return std::nullopt;
        std::ifstream in(p, std::ios::binary);
        if (!in)
            Throw("System.IO.IOException", u"The process cannot access the file '" + ustr(filePath) + u"'.");
        const auto size = static_cast<long long>(std::filesystem::file_size(p, ec));
        if (offset < 0 || offset > size)
            Throw("System.ArgumentOutOfRangeException", u"Specified argument was out of the range of valid values. (Parameter 'offset')");
        if (length < -1)
            Throw("System.ArgumentOutOfRangeException", u"Specified argument was out of the range of valid values. (Parameter 'length')");
        if (length == -1) length = static_cast<int>(size - offset);
        if (static_cast<long long>(offset) + length > size)
            Throw("System.ArgumentOutOfRangeException", u"Specified argument was out of the range of valid values. (Parameter 'length')");
        std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
        in.seekg(offset);
        in.read(reinterpret_cast<char *>(buffer.data()), length);
        buffer.resize(static_cast<std::size_t>(in.gcount()));
        return buffer;
    }

    namespace filesystem
    {
        std::shared_ptr<IFileSystem> Instance()
        {
            std::lock_guard lock(g_fsMutex);
            return g_fs;
        }

        void SetInstance(std::shared_ptr<IFileSystem> fs)
        {
            std::lock_guard lock(g_fsMutex);
            g_fs = std::move(fs);
        }

        bool FileExists(uview filePath)
        {
            return Instance()->ReadFileContent(filePath, 0, 1).has_value();
        }

        std::vector<std::uint8_t> ReadAllBytes(uview filePath)
        {
            auto data = Instance()->ReadFileContent(filePath, 0, -1);
            if (!data)
                Throw("System.IO.FileNotFoundException", u"File not found: " + ustr(filePath));
            return std::move(*data);
        }
    }

    // ---------------------------------------------------------------------------------
    namespace
    {
        ustr DecodeUtf16(const std::vector<std::uint8_t> &d, std::size_t start, bool bigEndian)
        {
            ustr out;
            std::size_t i = start;
            for (; i + 1 < d.size(); i += 2)
                out.push_back(bigEndian ? static_cast<char16_t>((d[i] << 8) | d[i + 1])
                                        : static_cast<char16_t>(d[i] | (d[i + 1] << 8)));
            if (i < d.size()) out.push_back(0xFFFD);
            // replace unpaired surrogates like the .NET decoder does
            for (std::size_t k = 0; k < out.size(); ++k)
            {
                const char16_t c = out[k];
                if (c >= 0xD800 && c <= 0xDBFF)
                {
                    if (k + 1 < out.size() && out[k + 1] >= 0xDC00 && out[k + 1] <= 0xDFFF)
                        ++k;
                    else
                        out[k] = 0xFFFD;
                }
                else if (c >= 0xDC00 && c <= 0xDFFF)
                    out[k] = 0xFFFD;
            }
            return out;
        }

        ustr DecodeUtf32(const std::vector<std::uint8_t> &d, std::size_t start, bool bigEndian)
        {
            ustr out;
            std::size_t i = start;
            for (; i + 3 < d.size(); i += 4)
            {
                const char32_t cp = bigEndian ? (char32_t(d[i]) << 24) | (char32_t(d[i + 1]) << 16) | (char32_t(d[i + 2]) << 8) | d[i + 3]
                                              : (char32_t(d[i + 3]) << 24) | (char32_t(d[i + 2]) << 16) | (char32_t(d[i + 1]) << 8) | d[i];
                if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                    out.push_back(0xFFFD);
                else if (cp >= 0x10000)
                {
                    out.push_back(static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10)));
                    out.push_back(static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF)));
                }
                else
                    out.push_back(static_cast<char16_t>(cp));
            }
            if (i < d.size()) out.push_back(0xFFFD);
            return out;
        }

        std::string_view Bytes(const std::vector<std::uint8_t> &d, std::size_t start)
        {
            return std::string_view(reinterpret_cast<const char *>(d.data()) + start, d.size() - start);
        }
    }

    ustr ByteToString(const std::vector<std::uint8_t> &d)
    {
        const std::size_t n = d.size();
        if (n >= 2 && d[0] == 0xFE && d[1] == 0xFF) return DecodeUtf16(d, 2, true);
        if (n >= 2 && d[0] == 0xFF && d[1] == 0xFE)
        {
            if (n >= 4 && d[2] == 0 && d[3] == 0) return DecodeUtf32(d, 4, false);
            return DecodeUtf16(d, 2, false);
        }
        if (n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) return Utf8ToUtf16(Bytes(d, 3));
        if (n >= 4 && d[0] == 0 && d[1] == 0 && d[2] == 0xFE && d[3] == 0xFF) return DecodeUtf32(d, 4, true);
        return Utf8ToUtf16(Bytes(d, 0));
    }

    ustr ByteToStringWithoutBOM(const std::vector<std::uint8_t> &d)
    {
        const std::size_t n = d.size();
        if (n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) return Utf8ToUtf16(Bytes(d, 3));
        if (n >= 2 && d[0] == 0xFE && d[1] == 0xFF) return DecodeUtf16(d, 2, true);
        if (n >= 2 && d[0] == 0xFF && d[1] == 0xFE) return DecodeUtf16(d, 2, false);
        return Utf8ToUtf16(Bytes(d, 0));
    }

    ustr NormalizePath(uview path, bool dirTerminate, bool alternateSeparators, bool toLower)
    {
        const char16_t targetSep = alternateSeparators ? path::AltDirectorySeparatorChar : path::DirectorySeparatorChar;
        ustr temp = Replace(path, u"\\\\", u"\\");
        temp = Replace(temp, u"//", u"/");
        temp = Replace(temp, u'\\', targetSep);
        temp = Replace(temp, u'/', targetSep);
        temp = Trim(temp, targetSep);
        if (toLower) temp = ToLowerInvariant(temp);
        if (dirTerminate && !temp.empty()) temp.push_back(targetSep);
        return temp;
    }
}
