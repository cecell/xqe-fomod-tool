#include "mod.hpp"

#include "delegates.hpp"
#include "dotnet.hpp"
#include "regex.hpp"
#include "xmlscript.hpp"

namespace fomod
{
    ustr FindPathPrefix(const std::vector<ustr> &fileList, const std::vector<ustr> &expressions)
    {
        const NetRegex skipExpression(u"^__MACOSX", true);
        const NetRegex matchExpression(Join(expressions, u"|"), true);
        for (const ustr &filePath : fileList)
        {
            if (skipExpression.IsMatch(filePath)) continue;
            const auto groups = matchExpression.Match(Replace(filePath, u'\\', u'/'));
            if (!groups.empty())
                return filePath.substr(0, groups[0].index);
        }
        return ustr();
    }

    Mod::Mod(std::vector<ustr> modFiles, std::vector<ustr> stopPatterns, nstr installScriptPath, ustr tempPath,
             bool scriptTypeIsXml)
        : m_modFiles(std::move(modFiles)), m_stopPatterns(std::move(stopPatterns)),
          m_installScriptPath(std::move(installScriptPath)), m_tempPath(std::move(tempPath)),
          m_scriptTypeIsXml(scriptTypeIsXml)
    {
        // GetScreenshotPath's NormalizePathList dereferences every name
        for (const ustr &f : m_modFiles)
            if (IsNullItem(f)) ThrowNullReference();
        GetScreenshotPath();
    }

    void Mod::Initialize(bool validate)
    {
        GetScreenshotPath();
        GetScriptFile(validate);
    }

    void Mod::GetScreenshotPath()
    {
        for (const ustr &file : m_modFiles)
        {
            const ustr normalized = NormalizePath(file, false, true);
            if (ContainsIgnoreCase(normalized, u"fomod/screenshot"))
            {
                m_screenshotPath = normalized;
                break;
            }
        }
    }

    void Mod::GetScriptFile(bool validate)
    {
        if (IsNullOrEmpty(m_installScriptPath)) return;
        const auto data = filesystem::ReadAllBytes(path::Combine(m_tempPath, *m_installScriptPath));
        if (!m_scriptTypeIsXml) ThrowNullReference(); // InstallScriptType.LoadScript on null
        m_script = std::shared_ptr<XmlScript>(xmlscript::LoadScript(ByteToString(data), validate));
        const std::ptrdiff_t offset = IndexOfIgnoreCase(*m_installScriptPath, path::Combine(u"fomod", u"ModuleConfig.xml"));
        if (offset == -1)
            m_prefix = FindPathPrefix(m_modFiles, m_stopPatterns);
        else
            m_prefix = m_installScriptPath->substr(0, static_cast<std::size_t>(offset));
    }

    std::vector<ustr> Mod::GetFileList(const ustr &targetDirectory, bool isRecursive, bool dropPrefix) const
    {
        std::vector<ustr> requested;
        if (targetDirectory.empty())
        {
            const ustr fomodRoot = ustr(u"fomod") + path::DirectorySeparatorChar;
            for (const ustr &f : m_modFiles)
                if (!StartsWithIgnoreCase(f, fomodRoot)) requested.push_back(f);
        }
        else
            requested = GetFiles(targetDirectory, isRecursive);

        if (dropPrefix)
        {
            if (!m_prefix) ThrowNullReference();
            ustr prefix = *m_prefix;
            if (!prefix.empty() && prefix.back() != path::DirectorySeparatorChar)
                prefix.push_back(path::DirectorySeparatorChar);
            for (ustr &f : requested)
                if (StartsWithIgnoreCase(f, prefix)) f = f.substr(prefix.size());
        }
        return requested;
    }

    std::vector<ustr> Mod::GetFiles(const ustr &targetDirectory, bool isRecursive) const
    {
        std::vector<ustr> directoryFiles;
        std::vector<ustr> directories;
        const ustr pathPrefix = NormalizePath(targetDirectory, true);
        const ustr sep(1, path::DirectorySeparatorChar);
        for (const ustr &file : m_modFiles)
        {
            const bool isDir = EndsWith(file, sep);
            const ustr fileNorm = NormalizePath(file, true);
            if ((!isDir || fileNorm != pathPrefix) && StartsWith(fileNorm, pathPrefix))
            {
                if (!isRecursive)
                {
                    if (pathPrefix.size() > file.size())
                        Throw("System.ArgumentOutOfRangeException",
                              u"Index was out of range. Must be non-negative and less than or equal to the size of the collection. (Parameter 'startIndex')");
                    const std::ptrdiff_t stop = IndexOf(file, path::DirectorySeparatorChar, pathPrefix.size());
                    if (stop > 0) continue;
                }
                if (isDir || EndsWith(file, path::AltDirectorySeparatorChar))
                    directories.push_back(file);
                else
                    directoryFiles.push_back(file);
            }
        }
        for (const ustr &directory : directories)
        {
            bool covered = false;
            for (const ustr &x : directoryFiles)
                if (IndexOfIgnoreCase(x, directory) >= 0)
                {
                    covered = true;
                    break;
                }
            if (!covered) directoryFiles.push_back(directory);
        }
        return directoryFiles;
    }
}
