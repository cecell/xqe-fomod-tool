// Port of ModInstaller.Lite.Installer + ModFormatManager (the XML-only adaptor that
// ModInstaller.Native exposes).
#pragma once

#include "delegates.hpp"
#include "instruction.hpp"
#include "json.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace fomod
{
    struct SupportedResult
    {
        bool supported = false;
        std::vector<ustr> requiredFiles;
    };

    // Installer.TestSupported. Throws for the cases the original throws in.
    SupportedResult TestSupported(const std::optional<std::vector<ustr>> &modArchiveFileList,
                                  const std::optional<std::vector<ustr>> &allowedTypes);

    struct InstallOutcome
    {
        enum class Kind { Value, Canceled, Error } kind = Kind::Value;
        ustr message;                       // Value
        std::vector<Instruction> instructions;
        ustr error;                         // Error: Exception.ToString()-like text
    };

    struct InstallRequest
    {
        std::vector<ustr> modArchiveFileList;
        std::vector<ustr> stopPatterns;
        nstr pluginPath;
        ustr scriptPath;
        std::optional<ordered_json> preset; // nullopt = no preset
        bool preselect = false;
        bool validate = false;
    };

    // Installer.Install. `done` is called exactly once, possibly before this returns.
    void Install(InstallRequest request, std::shared_ptr<CoreDelegates> delegates, std::function<void(InstallOutcome)> done);

    // ModFormatManager pieces reused by the validator.
    bool ScriptMatch(const ustr &filePath, const ustr &scriptFile);
}
