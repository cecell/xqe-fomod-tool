// What a FOMOD installer actually does with a mod's files, and the mistakes in it that the
// schema can't see: files it never installs, conditions that can never hold and what they
// block, files that overwrite each other by accident, options that do nothing or can never be
// chosen, files going to the wrong folder, empty files, BSAs without their plugin, and more.
//
// It works on a project (fomod.json, or one exported from a ModuleConfig.xml) and the list of
// the mod's files, so every finding names a JSON pointer into the project.
#pragma once

#include "project.hpp"
#include "validator.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fomod::analysis
{
    struct ModFile
    {
        std::string path;        // relative to the mod root (where fomod/ is), '/' separators
        std::uint64_t size = 0;
    };

    // A file the game or its tools read, by its extension.
    bool IsGameFile(const std::string &path);

    // In fomod/, but part of the installer itself (its scripts, texts and pictures) and not of the mod.
    // Some authors keep the mod's own files in there too: those are installed like any others.
    bool IsInstallerFile(const std::string &path);

    struct Finding
    {
        Severity severity = Severity::Warning;
        std::string code;        // FOMOD1xx
        std::string where;       // JSON pointer into the project ("" = the whole mod)
        std::string context;     // page "X" > group "Y" > option "Z", when there is one
        std::string message;
    };

    // Gives a hash of the contents of each of these files (paths as in ModFile). Files it can't read
    // are left out. Only asked about files that would be overwritten by another of the same size.
    using ContentHasher = std::function<std::map<std::string, std::string>(const std::vector<std::string> &paths)>;

    // The project must have passed project::Check.
    std::vector<Finding> Analyze(const project::json &project, const std::vector<ModFile> &files, const ContentHasher &hasher = {});
}
