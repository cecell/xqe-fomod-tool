// Port of FomodInstaller.Scripting.XmlScript: the script model, conditions, option type
// resolvers, the loader (XmlScriptType + Parser10..50) and the executor/installer.
#pragma once

#include "delegates.hpp"
#include "json.hpp"
#include "dotnet.hpp"
#include "instruction.hpp"

#include <map>
#include <memory>
#include <vector>

struct _xmlDoc; // libxml2
struct _xmlNode;

namespace fomod
{
    class Mod;
    class Option;

    enum class OptionType { Required, Optional, Recommended, NotUsable, CouldBeUsable };
    enum class OptionGroupType { SelectAtLeastOne, SelectAtMostOne, SelectExactlyOne, SelectAll, SelectAny };
    enum class SortOrder { Ascending, Descending, Explicit };
    enum class PluginState { Missing, Inactive, Active };
    enum class ConditionOperator { And = 1, Or = 2 };
    enum class TextPosition { Left, Right, RightOfImage };

    const char16_t *ToString(OptionType v);
    const char16_t *ToString(OptionGroupType v);
    const char16_t *ToString(SortOrder v);
    const char16_t *ToString(PluginState v);

    class ConditionStateManager
    {
    public:
        // FlagValues.TryGetValue
        std::optional<ustr> GetFlag(const ustr &name) const;
        void SetFlagValue(const ustr &name, const ustr &value, const Option *owner);
        void RemoveFlags(const Option *owner);

    private:
        struct FlagValue
        {
            ustr value;
            const Option *owner = nullptr;
        };
        std::map<ustr, FlagValue> m_flags;
    };

    class ICondition
    {
    public:
        virtual ~ICondition() = default;
        virtual bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) = 0;
        virtual ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) = 0;
    };
    using ConditionPtr = std::unique_ptr<ICondition>;

    class CompositeCondition final : public ICondition
    {
    public:
        explicit CompositeCondition(ConditionOperator op) : m_operator(op) {}
        std::vector<ConditionPtr> &Conditions() { return m_conditions; }
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        ConditionOperator m_operator;
        std::vector<ConditionPtr> m_conditions;
    };

    class FlagCondition final : public ICondition
    {
    public:
        FlagCondition(ustr flagName, ustr value) : m_flagName(std::move(flagName)), m_value(std::move(value)) {}
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        ustr m_flagName;
        ustr m_value;
    };

    class PluginCondition final : public ICondition
    {
    public:
        PluginCondition(ustr pluginPath, PluginState state) : m_pluginPath(std::move(pluginPath)), m_state(state) {}
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        ustr m_pluginPath;
        PluginState m_state;
    };

    class GameVersionCondition final : public ICondition
    {
    public:
        explicit GameVersionCondition(Version min) : m_min(min) {}
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        Version m_min;
    };

    class ModManagerCondition final : public ICondition
    {
    public:
        explicit ModManagerCondition(Version min) : m_min(min) {}
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        Version m_min;
    };

    class SEVersionCondition final : public ICondition
    {
    public:
        SEVersionCondition(Version min, ustr extender) : m_min(min), m_extender(std::move(extender)) {}
        bool GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates) override;
        ustr GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert) override;

    private:
        Version m_min;
        ustr m_extender;
    };

    class IOptionTypeResolver
    {
    public:
        virtual ~IOptionTypeResolver() = default;
        virtual OptionType ResolveOptionType(ConditionStateManager &state, CoreDelegates &delegates) = 0;
        virtual nstr ResolveConditionMessage(ConditionStateManager &state, CoreDelegates &delegates) = 0;
    };

    class StaticOptionTypeResolver final : public IOptionTypeResolver
    {
    public:
        explicit StaticOptionTypeResolver(OptionType type) : m_type(type) {}
        OptionType ResolveOptionType(ConditionStateManager &, CoreDelegates &) override { return m_type; }
        nstr ResolveConditionMessage(ConditionStateManager &, CoreDelegates &) override;

    private:
        OptionType m_type;
    };

    class ConditionalOptionTypeResolver final : public IOptionTypeResolver
    {
    public:
        explicit ConditionalOptionTypeResolver(OptionType defaultType) : m_default(defaultType) {}
        void AddPattern(OptionType type, ConditionPtr condition);
        OptionType ResolveOptionType(ConditionStateManager &state, CoreDelegates &delegates) override;
        nstr ResolveConditionMessage(ConditionStateManager &state, CoreDelegates &delegates) override;

    private:
        struct Pattern
        {
            OptionType type;
            ConditionPtr condition;
        };
        OptionType m_default;
        std::vector<Pattern> m_patterns;
    };

    struct InstallableFile
    {
        ustr source;
        ustr destination;
        bool isFolder = false;
        bool alwaysInstall = false;
        bool installIfUsable = false;
        int priority = 0;

        int CompareTo(const InstallableFile &other) const;
    };
    using InstallableFilePtr = std::shared_ptr<InstallableFile>;

    struct ConditionalFlag
    {
        ustr name;
        ustr conditionalValue;
    };

    class Option
    {
    public:
        Option(ustr name, ustr description, nstr imagePath, std::unique_ptr<IOptionTypeResolver> type);
        const ustr &Name() const { return m_name; }
        const ustr &Description() const { return m_description; }
        const nstr &ImagePath() const { return m_imagePath; }
        std::vector<InstallableFilePtr> &Files() { return m_files; }
        std::vector<ConditionalFlag> &Flags() { return m_flags; }
        void SetOptionTypeResolver(std::unique_ptr<IOptionTypeResolver> resolver);
        OptionType GetOptionType(ConditionStateManager &state, CoreDelegates &delegates);
        nstr GetConditionMessage(ConditionStateManager &state, CoreDelegates &delegates);

    private:
        ustr m_name;
        ustr m_description;
        nstr m_imagePath;
        std::unique_ptr<IOptionTypeResolver> m_resolver;
        std::vector<InstallableFilePtr> m_files;
        std::vector<ConditionalFlag> m_flags;
    };

    class OptionGroup
    {
    public:
        OptionGroup(ustr name, OptionGroupType type, SortOrder order) : m_name(std::move(name)), m_type(type), m_order(order) {}
        const ustr &Name() const { return m_name; }
        OptionGroupType Type() const { return m_type; }
        void SetType(OptionGroupType type) { m_type = type; }
        std::vector<std::unique_ptr<Option>> &Options() { return m_options; }
        void AddOption(std::unique_ptr<Option> option); // sorted insert unless Explicit

    private:
        ustr m_name;
        OptionGroupType m_type;
        SortOrder m_order;
        std::vector<std::unique_ptr<Option>> m_options;
    };

    class InstallStep
    {
    public:
        InstallStep(nstr name, ConditionPtr visibility, SortOrder groupOrder)
            : m_name(std::move(name)), m_visibility(std::move(visibility)), m_groupOrder(groupOrder) {}
        const nstr &Name() const { return m_name; }
        ICondition *VisibilityCondition() const { return m_visibility.get(); }
        SortOrder GroupSortOrder() const { return m_groupOrder; }
        std::vector<std::unique_ptr<OptionGroup>> &OptionGroups() { return m_groups; }
        void AddGroup(std::unique_ptr<OptionGroup> group); // sorted insert unless Explicit

    private:
        nstr m_name;
        ConditionPtr m_visibility;
        SortOrder m_groupOrder;
        std::vector<std::unique_ptr<OptionGroup>> m_groups;
    };

    struct HeaderInfo
    {
        nstr title;
        TextPosition position = TextPosition::Right;
        std::uint32_t colour = 0;
        nstr imagePath;
        bool showImageRaw = true;
        bool showFadeRaw = true;
        int height = 0;

        bool ShowImage() const { return !IsNullOrEmpty(imagePath) && showImageRaw; }
        bool ShowFade() const { return showImageRaw && showFadeRaw; }
    };

    struct ConditionallyInstalledFileSet
    {
        ConditionPtr condition;
        std::vector<InstallableFilePtr> files;
    };

    struct XmlScript
    {
        Version version;
        HeaderInfo header;
        ConditionPtr modPrerequisites;
        std::vector<InstallableFilePtr> requiredInstallFiles;
        std::vector<std::unique_ptr<InstallStep>> installSteps;
        SortOrder installStepSortOrder = SortOrder::Explicit;
        std::vector<ConditionallyInstalledFileSet> conditionallyInstalledFileSets;
    };

    // ---- XmlScriptType ----------------------------------------------------------------
    namespace xmlscript
    {
        // The file names scripts of this type use, in order of preference.
        const std::vector<ustr> &FileNames();
        // XmlScriptType.LoadScript
        std::unique_ptr<XmlScript> LoadScript(const ustr &scriptData, bool validate);
        // XmlScriptType.ValidateScript(LoadScript(...)) as used by ModFormatManager
        bool ValidateScript(const XmlScript &script);

        // Diagnostics for the validator / linter: every well-formedness and schema error
        // with its position, rather than the first one the installer stops at.
        struct XmlIssue
        {
            int line = 0;
            int column = 0;
            ustr message;
        };
        struct XmlCheck
        {
            bool wellFormed = false;
            bool hasDtd = false;
            bool hasSchemaLocation = false;
            std::optional<Version> version;     // from xsi:noNamespaceSchemaLocation
            bool versionSupported = false;
            std::vector<XmlIssue> parseErrors;
            std::vector<XmlIssue> schemaErrors;
        };
        XmlCheck CheckDocument(const ustr &text);

        // Parses with the loader's safety settings (nothing is loaded from outside the text),
        // entity references kept, no error output. Null when not well-formed. Free with xmlFreeDoc.
        // Each element's _private holds its line number (also past 65535).
        ::_xmlDoc *ParseForInspection(const ustr &text);

        // Parses the way LoadScript reads a script, without the schema: entities expanded, DTD
        // attribute defaults applied, xml:* attributes taken off (xml:space kept for
        // ElementValue). Throws NetException (System.Xml.XmlException) when not well-formed.
        // Free with xmlFreeDoc.
        ::_xmlDoc *ParseAsLoaded(const ustr &text);

        // XElement.Value of an element of a document from ParseAsLoaded.
        ustr ElementValue(const ::_xmlNode *el);

        // Pretty-prints the document (xmllint --format). Throws on malformed XML.
        std::string FormatDocument(const ustr &text, int indent);
    }

    // ---- presets ------------------------------------------------------------------------
    struct OptionsPresetChoice
    {
        ustr name;
        int idx = 0;
    };
    struct OptionsPresetGroup
    {
        ustr name;
        std::vector<OptionsPresetChoice> choices;
    };
    struct OptionsPresetStep
    {
        ustr name;
        std::vector<OptionsPresetGroup> groups;
    };
    struct OptionsPreset
    {
        std::vector<OptionsPresetStep> steps;
    };

    // Converts the preset JSON (an array of step objects) like ScriptedModInstall +
    // XmlScriptExecutor.convertPreset do, including their exceptions.
    OptionsPreset ConvertPreset(const ordered_json &preset);

    // ---- executor --------------------------------------------------------------------------
    // The outcome of an install, delivered exactly once.
    struct ExecutionResult
    {
        enum class Kind { Value, Canceled, Error } kind = Kind::Value;
        std::vector<Instruction> instructions;
        ustr error;
    };
    using CompletionFn = std::function<void(ExecutionResult)>;

    // Runs the script. Completion may happen synchronously (headless / no visible step) or
    // later from a UI callback. Throws for failures that happen before the dialog starts.
    void ExecuteXmlScript(std::shared_ptr<Mod> mod, std::shared_ptr<XmlScript> script,
                          std::shared_ptr<CoreDelegates> delegates, std::optional<OptionsPreset> preset,
                          bool preselect, CompletionFn onComplete);
}
