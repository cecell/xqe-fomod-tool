#include "archive.hpp"

#include "dotnet.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace fomod::tools
{
    namespace
    {
        ustr NormalizeName(ustr key, bool isDirectory)
        {
            if (isDirectory && !EndsWith(key, u'/') && !EndsWith(key, u'\\')) key += u'/';
            key = Replace(key, u'/', path::DirectorySeparatorChar);
            key = Replace(key, u'\\', path::DirectorySeparatorChar);
            return key;
        }
    }

    std::filesystem::path ToPath(uview p)
    {
#ifdef _WIN32
        return std::filesystem::path(std::wstring(p.begin(), p.end()));
#else
        return std::filesystem::path(Utf16ToUtf8(p));
#endif
    }

    ustr FromPath(const std::filesystem::path &p)
    {
#ifdef _WIN32
        const std::wstring w = p.wstring();
        return ustr(w.begin(), w.end());
#else
        return Utf8ToUtf16(p.string());
#endif
    }

    std::optional<std::vector<std::uint8_t>> ReadFile(const std::filesystem::path &p)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in) return std::nullopt;
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    ModArchive ModArchive::Open(const std::filesystem::path &path, const std::function<bool(uview name)> &wanted)
    {
        ModArchive result;
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec))
        {
            for (auto it = std::filesystem::recursive_directory_iterator(path, ec); it != std::filesystem::recursive_directory_iterator(); ++it)
            {
                const auto rel = std::filesystem::relative(it->path(), path, ec);
                ArchiveEntry entry;
                entry.isDirectory = it->is_directory();
                entry.name = NormalizeName(FromPath(rel.generic_string()), entry.isDirectory);
                if (!entry.isDirectory) entry.size = static_cast<std::uint64_t>(it->file_size(ec));
                if (!entry.isDirectory && (!wanted || wanted(entry.name)))
                {
                    auto data = ReadFile(it->path());
                    if (!data) throw std::runtime_error("cannot read " + it->path().string());
                    entry.data = std::move(*data);
                }
                result.m_entries.push_back(std::move(entry));
            }
            // directory iteration order differs between file systems; make it stable
            std::sort(result.m_entries.begin(), result.m_entries.end(),
                      [](const ArchiveEntry &a, const ArchiveEntry &b) { return CompareOrdinal(a.name, b.name) < 0; });
            return result;
        }

        archive *a = archive_read_new();
        archive_read_support_filter_all(a);
        archive_read_support_format_all(a);
#ifdef _WIN32
        int rc = archive_read_open_filename_w(a, path.wstring().c_str(), 1 << 16);
#else
        int rc = archive_read_open_filename(a, path.string().c_str(), 1 << 16);
#endif
        if (rc != ARCHIVE_OK)
        {
            const std::string err = archive_error_string(a) ? archive_error_string(a) : "unknown error";
            archive_read_free(a);
            throw std::runtime_error("cannot open archive: " + err);
        }
        archive_entry *e = nullptr;
        while ((rc = archive_read_next_header(a, &e)) == ARCHIVE_OK || rc == ARCHIVE_WARN)
        {
            ArchiveEntry entry;
            entry.isDirectory = archive_entry_filetype(e) == AE_IFDIR;
            const char *utf8 = archive_entry_pathname_utf8(e);
            ustr name;
            if (utf8)
                name = Utf8ToUtf16(utf8);
            else if (const wchar_t *w = archive_entry_pathname_w(e))
                for (const wchar_t *q = w; *q; ++q) name.push_back(static_cast<char16_t>(*q));
            else if (const char *n = archive_entry_pathname(e))
                name = Utf8ToUtf16(n);
            entry.name = NormalizeName(name, entry.isDirectory);
            if (!entry.isDirectory && archive_entry_size_is_set(e)) entry.size = static_cast<std::uint64_t>(archive_entry_size(e));
            if (!entry.isDirectory && wanted && !wanted(entry.name))
            {
                if (archive_read_data_skip(a) != ARCHIVE_OK)
                {
                    const std::string err = archive_error_string(a) ? archive_error_string(a) : "unknown error";
                    archive_read_free(a);
                    throw std::runtime_error("cannot read archive entry: " + err);
                }
            }
            else if (!entry.isDirectory)
            {
                const void *buf;
                size_t size;
                la_int64_t offset;
                int r;
                while ((r = archive_read_data_block(a, &buf, &size, &offset)) == ARCHIVE_OK)
                {
                    const auto *p = static_cast<const std::uint8_t *>(buf);
                    if (entry.data.size() < static_cast<std::size_t>(offset)) entry.data.resize(static_cast<std::size_t>(offset));
                    entry.data.insert(entry.data.end(), p, p + size);
                }
                if (r != ARCHIVE_EOF)
                {
                    const std::string err = archive_error_string(a) ? archive_error_string(a) : "unknown error";
                    archive_read_free(a);
                    throw std::runtime_error("cannot read archive entry: " + err);
                }
            }
            if (!entry.isDirectory && !entry.data.empty()) entry.size = entry.data.size();
            result.m_entries.push_back(std::move(entry));
        }
        if (rc != ARCHIVE_EOF)
        {
            const std::string err = archive_error_string(a) ? archive_error_string(a) : "unknown error";
            archive_read_free(a);
            throw std::runtime_error("cannot read archive: " + err);
        }
        archive_read_free(a);
        return result;
    }

    void ModArchive::Put(const ustr &normalizedName, std::vector<std::uint8_t> data)
    {
        for (auto &e : m_entries)
            if (!e.isDirectory && EqualsIgnoreCase(e.name, normalizedName))
            {
                e.data = std::move(data);
                e.size = e.data.size();
                return;
            }
        ArchiveEntry entry;
        entry.name = normalizedName;
        entry.data = std::move(data);
        entry.size = entry.data.size();
        m_entries.push_back(std::move(entry));
        std::sort(m_entries.begin(), m_entries.end(),
                  [](const ArchiveEntry &a, const ArchiveEntry &b) { return CompareOrdinal(a.name, b.name) < 0; });
    }

    std::vector<ustr> ModArchive::FileList() const
    {
        std::vector<ustr> out;
        out.reserve(m_entries.size());
        for (const auto &e : m_entries) out.push_back(e.name);
        return out;
    }

    const ArchiveEntry *ModArchive::Find(uview normalizedName) const
    {
        for (const auto &e : m_entries)
            if (e.name == normalizedName) return &e;
        return nullptr;
    }
}
