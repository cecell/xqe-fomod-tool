// Facts from plugin headers, read by skqe (Skyrim Query Engine, https://github.com/cecell/skyrim-query-engine):
// fomod-tool never parses plugins itself. skqe is optional; without it the masters are unknown.
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace fomod::tools
{
    struct PluginFacts
    {
        std::vector<std::string> masters; // file names, in the plugin's order
        bool light = false;               // loads in the light (FE) range
    };

    class PluginReader
    {
    public:
        // `given` (a path to skqe) when it isn't empty, else skqe next to fomod-tool, else skqe on PATH.
        // Nothing when there is none; `why` then says what was looked for.
        static std::optional<PluginReader> Find(const std::string &given, std::string &why);

        // Plugins skqe can't read are left out.
        std::map<std::filesystem::path, PluginFacts> Read(const std::vector<std::filesystem::path> &plugins) const;

    private:
        std::filesystem::path m_exe;
    };
}
