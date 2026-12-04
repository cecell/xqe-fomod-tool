#include "installer.hpp"

#include "dotnet.hpp"
#include "mod.hpp"
#include "xmlscript.hpp"

#include <algorithm>

namespace fomod
{
    namespace
    {
        struct UnsupportedException
        {
        };

        bool ListContains(const std::vector<ustr> &list, uview value)
        {
            return std::find(list.begin(), list.end(), value) != list.end();
        }

        // ModFormatManager.GetRequirements
        std::vector<ustr> GetRequirements(const std::vector<ustr> &modFiles, bool includeAssets,
                                          const std::optional<std::vector<ustr>> &allowedTypes)
        {
            static const std::vector<ustr> requiredExtensions{u".gif", u".ico", u".jpeg", u".jpg", u".png", u".txt", u".xml", u".xsd"};
            std::vector<ustr> required;
            if (includeAssets)
                for (const ustr &p : modFiles)
                    if (ListContains(requiredExtensions, path::GetExtension(p))) required.push_back(p);

            bool found = false;
            // the registry only holds the XML script type
            if (!allowedTypes || ListContains(*allowedTypes, u"XmlScript"))
            {
                for (const ustr &scriptFile : xmlscript::FileNames())
                {
                    for (const ustr &x : modFiles)
                        if (ScriptMatch(x, scriptFile))
                        {
                            if (!x.empty())
                            {
                                found = true;
                                required.push_back(x);
                            }
                            break;
                        }
                }
            }
            if (!found) throw UnsupportedException{};
            return required;
        }

        // ModFormatManager.GetScriptType: true when the XML script type was found.
        bool GetScriptType(const std::vector<ustr> &modFiles, const ustr &extractedFilePath)
        {
            nstr omodMatch;
            for (const ustr &x : modFiles)
                if (x == u"script" || x == u"script.txt")
                {
                    omodMatch = x;
                    break;
                }
            bool found = false;
            for (const ustr &scriptFile : xmlscript::FileNames())
            {
                ustr scriptData;
                if (!IsNullOrEmpty(omodMatch))
                    scriptData = ByteToStringWithoutBOM(filesystem::ReadAllBytes(path::Combine(extractedFilePath, *omodMatch)));
                if (!IsNullOrEmpty(omodMatch) && xmlscript::ValidateScript(*xmlscript::LoadScript(scriptData, true)))
                    found = true;
                else
                    for (const ustr &x : modFiles)
                        if (ScriptMatch(x, scriptFile))
                        {
                            if (!x.empty()) found = true;
                            break;
                        }
            }
            return found;
        }

        std::vector<Instruction> BasicModInstall(const std::vector<ustr> &fileList, const std::vector<ustr> &stopPatterns)
        {
            std::vector<Instruction> out;
            const ustr prefix = FindPathPrefix(fileList, stopPatterns);
            for (const ustr &file : fileList)
            {
                if (EndsWith(file, path::DirectorySeparatorChar)) continue;
                const ustr destination = StartsWith(file, prefix) ? file.substr(prefix.size()) : file;
                out.push_back(Instruction::CreateCopy(file, destination, 0));
            }
            return out;
        }

        // ContinueWith hands the faulted task's AggregateException to the host.
        ustr DescribeAggregate(const ustr &inner)
        {
            // the inner exception's Message: after "Type: ", before its own inner exception
            ustr innerMessage = inner;
            const auto colon = inner.find(u": ");
            if (colon != ustr::npos) innerMessage = inner.substr(colon + 2);
            const auto nested = innerMessage.find(u"\n ---> ");
            if (nested != ustr::npos) innerMessage = innerMessage.substr(0, nested);
            return u"System.AggregateException: One or more errors occurred. (" + innerMessage + u")\n ---> " + inner +
                   u"\n   --- End of inner exception stack trace ---";
        }

        void Finish(std::vector<Instruction> instructions, const nstr &pluginPath, const std::function<void(InstallOutcome)> &done)
        {
            if (pluginPath)
            {
                const ustr pattern = *pluginPath + path::DirectorySeparatorChar;
                for (auto &ins : instructions)
                    if (ins.type == ustr(u"copy") && ins.destination && StartsWithIgnoreCase(*ins.destination, pattern))
                        ins.destination = ins.destination->substr(pattern.size());
            }
            InstallOutcome outcome;
            outcome.kind = InstallOutcome::Kind::Value;
            outcome.message = u"Installation successful";
            outcome.instructions = std::move(instructions);
            done(std::move(outcome));
        }

        void FailWith(const std::exception &e, const std::function<void(InstallOutcome)> &done)
        {
            InstallOutcome outcome;
            outcome.kind = InstallOutcome::Kind::Error;
            outcome.error = DescribeAggregate(DescribeException(e));
            done(std::move(outcome));
        }
    }

    bool ScriptMatch(const ustr &filePath, const ustr &scriptFile)
    {
        if (IsNullItem(filePath)) ThrowNullReference(); // Path.GetFileName(null).Contains(...)
        const ustr name = path::GetFileName(uview(filePath));
        if (!ContainsIgnoreCase(name, scriptFile)) return false;
        const nstr dirName = path::GetFileName(path::GetDirectoryName(filePath));
        return dirName && ContainsIgnoreCase(*dirName, u"fomod");
    }

    SupportedResult TestSupported(const std::optional<std::vector<ustr>> &modArchiveFileList,
                                  const std::optional<std::vector<ustr>> &allowedTypes)
    {
        bool test = true;
        std::vector<ustr> requiredFiles;
        if (!modArchiveFileList || modArchiveFileList->empty())
            test = false;
        else
        {
            try
            {
                requiredFiles = GetRequirements(*modArchiveFileList, true, allowedTypes);
            }
            catch (const UnsupportedException &)
            {
                requiredFiles.clear();
                if (!allowedTypes) ThrowNullReference();
                if (!ListContains(*allowedTypes, u"Basic")) test = false;
            }
        }
        SupportedResult result;
        result.supported = test;
        if (test) result.requiredFiles = std::move(requiredFiles);
        return result;
    }

    void Install(InstallRequest request, std::shared_ptr<CoreDelegates> delegates, std::function<void(InstallOutcome)> done)
    {
        try
        {
            nstr scriptFilePath;
            try
            {
                const auto req = GetRequirements(request.modArchiveFileList, false, std::nullopt);
                if (!req.empty()) scriptFilePath = req.front();
            }
            catch (const UnsupportedException &)
            {
                // not an error: mods without an installer script use BasicModInstall
            }
            const bool isXml = GetScriptType(request.modArchiveFileList, request.scriptPath);
            auto mod = std::make_shared<Mod>(request.modArchiveFileList, request.stopPatterns, scriptFilePath,
                                             request.scriptPath, isXml);
            mod->Initialize(request.validate);

            if (!mod->HasInstallScript())
            {
                Finish(BasicModInstall(request.modArchiveFileList, request.stopPatterns), request.pluginPath, done);
                return;
            }

            std::optional<OptionsPreset> preset;
            if (request.preset) preset = ConvertPreset(*request.preset);

            const nstr pluginPath = request.pluginPath;
            ExecuteXmlScript(mod, mod->InstallScript(), std::move(delegates), std::move(preset), request.preselect,
                             [pluginPath, done](ExecutionResult r) {
                                 switch (r.kind)
                                 {
                                 case ExecutionResult::Kind::Value:
                                     Finish(std::move(r.instructions), pluginPath, done);
                                     break;
                                 case ExecutionResult::Kind::Canceled:
                                 {
                                     InstallOutcome o;
                                     o.kind = InstallOutcome::Kind::Canceled;
                                     done(std::move(o));
                                     break;
                                 }
                                 case ExecutionResult::Kind::Error:
                                 {
                                     InstallOutcome o;
                                     o.kind = InstallOutcome::Kind::Error;
                                     o.error = DescribeAggregate(r.error);
                                     done(std::move(o));
                                     break;
                                 }
                                 }
                             });
        }
        catch (const std::exception &e)
        {
            FailWith(e, done);
        }
    }
}
