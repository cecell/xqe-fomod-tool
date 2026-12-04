// Port of FomodInstaller.Interface.Mod and ArchiveStructure.FindPathPrefix.
#pragma once

#include "text.hpp"

#include <memory>
#include <vector>

namespace fomod
{
    struct XmlScript;

    // ArchiveStructure.FindPathPrefix(IList<string>, IList<string>)
    ustr FindPathPrefix(const std::vector<ustr> &fileList, const std::vector<ustr> &expressions);

    class Mod
    {
    public:
        // scriptTypeIsXml: whether ModFormatManager found the XML script type.
        Mod(std::vector<ustr> modFiles, std::vector<ustr> stopPatterns, nstr installScriptPath, ustr tempPath,
            bool scriptTypeIsXml);

        void Initialize(bool validate);

        const ustr &ScreenshotPath() const { return m_screenshotPath; }
        const nstr &Prefix() const { return m_prefix; }
        const ustr &TempPath() const { return m_tempPath; }
        bool HasInstallScript() const { return static_cast<bool>(m_script); }
        std::shared_ptr<XmlScript> InstallScript() const { return m_script; }

        std::vector<ustr> GetFileList(const ustr &targetDirectory, bool isRecursive, bool dropPrefix) const;
        // validator: resolve references without loading the script
        void SetPrefix(ustr prefix) { m_prefix = std::move(prefix); }

    private:
        void GetScreenshotPath();
        void GetScriptFile(bool validate);
        std::vector<ustr> GetFiles(const ustr &targetDirectory, bool isRecursive) const;

        std::vector<ustr> m_modFiles;
        std::vector<ustr> m_stopPatterns;
        ustr m_screenshotPath;
        nstr m_installScriptPath;
        nstr m_prefix;
        ustr m_tempPath;
        bool m_scriptTypeIsXml;
        std::shared_ptr<XmlScript> m_script;
    };
}
