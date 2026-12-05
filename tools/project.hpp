// FOMOD project files (fomod.json): a JSON form of an XmlScript 5.0 installer and its
// info.xml, made for editing by hand or by an LLM, and the conversions between the two.
//
// Export reads a ModuleConfig.xml of any XmlScript version the way the installer reads it and
// gives the project that builds an equivalent 5.0 script. Check lists every problem in a
// project with its JSON pointer. WriteModuleConfig and WriteInfo build the XML.
//
// The format is described by HelpText() (for people and LLMs) and JsonSchema().
#pragma once

#include "text.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace fomod::project
{
    using json = nlohmann::ordered_json;

    inline constexpr int kFormat = 1;

    // In a comment at the top of every ModuleConfig.xml and info.xml that build writes. build only
    // replaces files that have it, unless told to (--force).
    inline constexpr const char *kGeneratedMarker = "Created with fomod-tool from fomod.json";

    struct Note
    {
        std::string where;   // "ModuleConfig.xml:12" (export) or a JSON pointer such as "/steps/0/name" (check)
        std::string message;
    };

    // ModuleConfig.xml and info.xml as text -> project. Notes say what was converted, dropped or
    // looks wrong. Throws (fomod::NetException, std::runtime_error) when the script can't be read.
    json Export(const ustr &moduleConfig, const std::optional<ustr> &info, std::vector<Note> &notes);

    // Every problem that stops a project from building. Empty = it builds.
    std::vector<Note> Check(const json &project);

    // The XML, UTF-8, for a project that passed Check.
    std::string WriteModuleConfig(const json &project);
    std::optional<std::string> WriteInfo(const json &project); // nullopt when there's no "info"

    // info.xml as text -> the project's "info" (null when it isn't well-formed; see notes).
    json ImportInfo(const ustr &info, std::vector<Note> &notes);

    // A starting project.
    json NewProject(const std::string &name);

    const char *HelpText();
    const char *JsonSchema();
}
