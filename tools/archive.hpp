// Reads a mod archive (anything libarchive reads: zip, 7z, rar, tar...) or an unpacked
// folder into memory, naming entries the way the C# tests do (ArchiveExtensions
// .GetNormalizedName): directories get a trailing separator and every separator becomes
// the platform's Path.DirectorySeparatorChar.
#pragma once

#include "text.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace fomod::tools
{
    struct ArchiveEntry
    {
        ustr name;
        bool isDirectory = false;
        std::vector<std::uint8_t> data;
        std::uint64_t size = 0; // the file's size, also when its contents weren't read
    };

    class ModArchive
    {
    public:
        // Throws std::runtime_error when the file cannot be read. With `wanted`, only the files
        // it accepts (by normalized name) have their contents read; the others are listed empty.
        static ModArchive Open(const std::filesystem::path &path, const std::function<bool(uview name)> &wanted = {});

        // Adds a file, or replaces the contents of the file with this (normalized) name, compared
        // ignoring case. For folders only: the entries are kept sorted the way Open sorts them.
        void Put(const ustr &normalizedName, std::vector<std::uint8_t> data);

        const std::vector<ArchiveEntry> &Entries() const { return m_entries; }
        std::vector<ustr> FileList() const;
        const ArchiveEntry *Find(uview normalizedName) const;

    private:
        std::vector<ArchiveEntry> m_entries;
    };

    // Hashes the contents of the files `wanted` accepts (by normalized name), without keeping them
    // in memory. Throws like ModArchive::Open.
    std::map<ustr, std::string> HashFiles(const std::filesystem::path &path, const std::function<bool(uview name)> &wanted);

    std::filesystem::path ToPath(uview p);
    ustr FromPath(const std::filesystem::path &p);
    std::optional<std::vector<std::uint8_t>> ReadFile(const std::filesystem::path &p);
}
