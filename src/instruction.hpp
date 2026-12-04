// Port of FomodInstaller.Interface.Instruction and the InstallResult / SupportedResult
// payloads, with their System.Text.Json serialisation.
#pragma once

#include "json.hpp"
#include "text.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace fomod
{
    struct Instruction
    {
        nstr type;
        nstr source;
        nstr destination;
        nstr section;
        nstr key;
        nstr value;
        std::optional<std::vector<std::uint8_t>> data;
        int priority = 0;

        static Instruction CreateCopy(const ustr &source, const ustr &destination, int priority);
        static Instruction CreateMKDir(const ustr &destination);
        static Instruction EnableAllPlugins();
        static Instruction InstallError(const ustr &severity, const ustr &message);
    };

    void WriteInstruction(JsonWriter &w, const Instruction &i);
    ustr SerializeInstallResult(const ustr &message, const std::vector<Instruction> &instructions);
    ustr SerializeSupportedResult(bool supported, const std::vector<ustr> &requiredFiles);
}
