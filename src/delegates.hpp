// Host-facing interfaces (port of FomodInstaller.Interface: CoreDelegates, PluginDelegates,
// ContextDelegates, UIDelegates and the ui/* payload types) and the file system seam
// (port of Utils.IFileSystem / Utils.FileSystem).
#pragma once

#include "text.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace fomod
{
    // ---- ui payloads (FomodInstaller.Interface.ui) ------------------------------------
    struct HeaderImage
    {
        nstr path;
        bool showFade = false;
        int height = 0;
    };

    struct UiOption
    {
        int id = 0;
        bool selected = false;
        bool preset = false;
        nstr name;
        nstr description;
        nstr image;
        nstr type;
        nstr conditionMsg;
    };

    struct UiGroup
    {
        int id = 0;
        nstr name;
        nstr type;
        std::vector<UiOption> options;
    };

    struct UiStep
    {
        int id = 0;
        nstr name;
        bool visible = false;
        // GroupList
        std::optional<std::vector<UiGroup>> groups;
        nstr order;
    };

    ustr SerializeHeaderImage(const HeaderImage &image);
    ustr SerializeInstallerSteps(const std::vector<UiStep> &steps);

    // ---- delegates ----------------------------------------------------------------------
    class PluginDelegates
    {
    public:
        virtual ~PluginDelegates() = default;
        virtual std::vector<ustr> GetAll(bool activeOnly) = 0;
        virtual bool IsActive(uview pluginName) = 0;
        virtual bool IsPresent(uview pluginName) = 0;
    };

    class ContextDelegates
    {
    public:
        virtual ~ContextDelegates() = default;
        virtual ustr GetAppVersion() = 0;
        virtual ustr GetCurrentGameVersion() = 0;
        virtual ustr GetExtenderVersion(uview extender) = 0;
    };

    using SelectFn = std::function<void(int stepId, int groupId, const std::vector<int> &optionIds)>;
    using ContinueFn = std::function<void(bool forward, int currentStepId)>;
    using CancelFn = std::function<void()>;
    // Fails the install: a selection the host passed could not be read. (The original throws
    // out of the callback, which terminates the host process.)
    using FailFn = std::function<void(const std::exception &)>;

    class UIDelegates
    {
    public:
        virtual ~UIDelegates() = default;
        virtual void StartDialog(const ustr &moduleName, const HeaderImage &image, SelectFn select, ContinueFn cont,
                                 CancelFn cancel, FailFn fail) = 0;
        virtual void EndDialog() = 0;
        virtual void UpdateState(const std::vector<UiStep> &installSteps, int currentStep) = 0;
    };

    class CoreDelegates
    {
    public:
        virtual ~CoreDelegates() = default;
        virtual PluginDelegates &plugin() = 0;
        virtual ContextDelegates &context() = 0;
        virtual UIDelegates &ui() = 0;
    };

    // ---- file system ----------------------------------------------------------------------
    class IFileSystem
    {
    public:
        virtual ~IFileSystem() = default;
        // nullopt = file not found / failure (C# null)
        virtual std::optional<std::vector<std::uint8_t>> ReadFileContent(uview filePath, int offset, int length) = 0;
    };

    class DefaultFileSystem final : public IFileSystem
    {
    public:
        std::optional<std::vector<std::uint8_t>> ReadFileContent(uview filePath, int offset, int length) override;
    };

    namespace filesystem
    {
        std::shared_ptr<IFileSystem> Instance();
        void SetInstance(std::shared_ptr<IFileSystem> fs);
        bool FileExists(uview filePath);
        std::vector<std::uint8_t> ReadAllBytes(uview filePath); // throws FileNotFoundException
    }

    // TextUtil
    ustr ByteToString(const std::vector<std::uint8_t> &data);             // StreamReader BOM detection
    ustr ByteToStringWithoutBOM(const std::vector<std::uint8_t> &data);
    ustr NormalizePath(uview path, bool dirTerminate = false, bool alternateSeparators = false, bool toLower = true);
}
