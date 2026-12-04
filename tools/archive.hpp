// Reads a mod archive (anything libarchive reads: zip, 7z, rar, tar...) or an unpacked
// folder into memory, naming entries the way the C# tests do (ArchiveExtensions
// .GetNormalizedName): directories get a trailing separator and every separator becomes
// the platform's Path.DirectorySeparatorChar.
#pragma once

#include "text.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace fomod::tools
{
    struct ArchiveEntry
    {
        ustr name;
        bool isDirectory = false;
        std::vector<std::uint8_t> data;
    };

    class ModArchive
    {
    public:
        // Throws std::runtime_error when the file cannot be read.
        static ModArchive Open(const std::filesystem::path &path);

        const std::vector<ArchiveEntry> &Entries() const { return m_entries; }
        std::vector<ustr> FileList() const;
        const ArchiveEntry *Find(uview normalizedName) const;

    private:
        std::vector<ArchiveEntry> m_entries;
    };

    std::filesystem::path ToPath(uview p);
    ustr FromPath(const std::filesystem::path &p);
    std::optional<std::vector<std::uint8_t>> ReadFile(const std::filesystem::path &p);
}
