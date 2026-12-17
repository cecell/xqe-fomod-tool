#include "archive.hpp"

#include "dotnet.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <fstream>
#include <memory>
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

        // FNV-1a, 64 bits. Only used to compare files that already have the same size.
        struct Hash
        {
            std::uint64_t value = 14695981039346656037ull;
            void Add(const void *data, std::size_t size)
            {
                const auto *p = static_cast<const unsigned char *>(data);
                for (std::size_t i = 0; i < size; ++i) value = (value ^ p[i]) * 1099511628211ull;
            }
        };

        ustr EntryName(archive_entry *e)
        {
            ustr name;
            if (const char *utf8 = archive_entry_pathname_utf8(e))
                name = Utf8ToUtf16(utf8);
            else if (const wchar_t *w = archive_entry_pathname_w(e))
                for (const wchar_t *q = w; *q; ++q) name.push_back(static_cast<char16_t>(*q));
            else if (const char *n = archive_entry_pathname(e))
                name = Utf8ToUtf16(n);
            return NormalizeName(name, archive_entry_filetype(e) == AE_IFDIR);
        }

        using ArchivePtr = std::unique_ptr<archive, decltype(&archive_read_free)>;

        [[noreturn]] void Fail(const char *what, archive *a)
        {
            throw std::runtime_error(std::string(what) + ": " + (archive_error_string(a) ? archive_error_string(a) : "unknown error"));
        }

        ArchivePtr OpenArchive(const std::filesystem::path &path)
        {
            ArchivePtr a(archive_read_new(), archive_read_free);
            archive_read_support_filter_all(a.get());
            archive_read_support_format_all(a.get());
#ifdef _WIN32
            const int rc = archive_read_open_filename_w(a.get(), path.wstring().c_str(), 1 << 16);
#else
            const int rc = archive_read_open_filename(a.get(), path.string().c_str(), 1 << 16);
#endif
            if (rc != ARCHIVE_OK) Fail("cannot open archive", a.get());
            return a;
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

        const ArchivePtr owner = OpenArchive(path);
        archive *a = owner.get();
        int rc = ARCHIVE_OK;
        archive_entry *e = nullptr;
        while ((rc = archive_read_next_header(a, &e)) == ARCHIVE_OK || rc == ARCHIVE_WARN)
        {
            ArchiveEntry entry;
            entry.isDirectory = archive_entry_filetype(e) == AE_IFDIR;
            entry.name = EntryName(e);
            if (!entry.isDirectory && archive_entry_size_is_set(e)) entry.size = static_cast<std::uint64_t>(archive_entry_size(e));
            if (!entry.isDirectory && wanted && !wanted(entry.name))
            {
                if (archive_read_data_skip(a) != ARCHIVE_OK) Fail("cannot read archive entry", a);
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
                if (r != ARCHIVE_EOF) Fail("cannot read archive entry", a);
            }
            if (!entry.isDirectory && !entry.data.empty()) entry.size = entry.data.size();
            result.m_entries.push_back(std::move(entry));
        }
        if (rc != ARCHIVE_EOF) Fail("cannot read archive", a);
        return result;
    }

    std::map<ustr, std::string> HashFiles(const std::filesystem::path &path, const std::function<bool(uview name)> &wanted)
    {
        std::map<ustr, std::string> out;
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec))
        {
            for (auto it = std::filesystem::recursive_directory_iterator(path, ec); it != std::filesystem::recursive_directory_iterator(); ++it)
            {
                if (it->is_directory()) continue;
                const ustr name = NormalizeName(FromPath(std::filesystem::relative(it->path(), path, ec).generic_string()), false);
                if (!wanted(name)) continue;
                std::ifstream in(it->path(), std::ios::binary);
                if (!in) continue;
                Hash hash;
                std::vector<char> buffer(1 << 16);
                while (in.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || in.gcount() > 0)
                    hash.Add(buffer.data(), static_cast<std::size_t>(in.gcount()));
                out[name] = std::to_string(hash.value);
            }
            return out;
        }
        const ArchivePtr owner = OpenArchive(path);
        archive *a = owner.get();
        archive_entry *e = nullptr;
        int rc;
        while ((rc = archive_read_next_header(a, &e)) == ARCHIVE_OK || rc == ARCHIVE_WARN)
        {
            const ustr name = EntryName(e);
            if (archive_entry_filetype(e) == AE_IFDIR || !wanted(name)) continue; // the next header skips the data
            Hash hash;
            const void *buf;
            size_t size;
            la_int64_t offset;
            int r;
            while ((r = archive_read_data_block(a, &buf, &size, &offset)) == ARCHIVE_OK) hash.Add(buf, size);
            if (r != ARCHIVE_EOF) Fail("cannot read archive entry", a);
            out[name] = std::to_string(hash.value);
        }
        if (rc != ARCHIVE_EOF) Fail("cannot read archive", a);
        return out;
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
