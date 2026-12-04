// Port of XmlScriptExecutor (UI flow, presets, option selection) and XmlScriptInstaller
// (turning the selection into instructions).
#include "mod.hpp"
#include "xmlscript.hpp"

#include <charconv>
#include <cmath>
#include <mutex>
#include <set>
#include <unordered_set>

namespace fomod
{
    // ======================================================================================
    // Presets: ScriptedModInstall's JsonUtils.ParseJsonArray + XmlScriptExecutor.convertPreset
    // ======================================================================================
    namespace
    {
        const char16_t *kDictionaryTypeName = u"System.Collections.Generic.Dictionary`2[System.String,System.Object]";
        const char16_t *kListTypeName = u"System.Collections.Generic.List`1[System.Object]";

        // JsonUtils.ReadObject: case-insensitive keys, last duplicate (in document order) wins.
        const ordered_json *GetValueOrDefault(const ordered_json &obj, const char16_t *key)
        {
            const ordered_json *found = nullptr;
            for (auto it = obj.begin(); it != obj.end(); ++it)
                if (EqualsIgnoreCase(Utf8ToUtf16(it.key()), key)) found = &it.value();
            return found;
        }

        bool IsInt64(const ordered_json &v)
        {
            if (v.is_number_integer()) return v.is_number_unsigned() ? v.get<std::uint64_t>() <= static_cast<std::uint64_t>(INT64_MAX) : true;
            return false;
        }

        // JsonUtils.ConvertValue for numbers: long when it fits, else double, else null.
        // Returns false for "null".
        bool NumberAsDouble(const ordered_json &v, double &out)
        {
            out = v.get<double>();
            return std::isfinite(out);
        }

        ustr FormatDouble(double d)
        {
            // double.ToString() (shortest round-trippable, "G" layout).
            if (d == 0) return std::signbit(d) ? u"-0" : u"0";
            char buf[64];
            auto r = std::to_chars(buf, buf + sizeof buf, d, std::chars_format::scientific);
            std::string sci(buf, r.ptr);
            // sci = [-]d[.ddd]e[+-]XX
            bool negative = sci[0] == '-';
            if (negative) sci.erase(0, 1);
            const auto epos = sci.find('e');
            std::string mantissa = sci.substr(0, epos);
            const int exponent = std::stoi(sci.substr(epos + 1));
            std::string digits;
            for (char c : mantissa)
                if (c != '.') digits += c;
            std::string out;
            // double.ToString(): scientific when the decimal point would be more than 17 digits
            // right or more than 4 zeros left of the first digit (measured against .NET).
            if (exponent >= 17 || exponent < -4)
            {
                out = digits.substr(0, 1);
                if (digits.size() > 1) out += "." + digits.substr(1);
                char e[16];
                std::snprintf(e, sizeof e, "E%c%02d", exponent < 0 ? '-' : '+', std::abs(exponent));
                out += e;
            }
            else if (exponent >= 0)
            {
                if (static_cast<int>(digits.size()) <= exponent + 1)
                    out = digits + std::string(static_cast<std::size_t>(exponent + 1) - digits.size(), '0');
                else
                    out = digits.substr(0, static_cast<std::size_t>(exponent + 1)) + "." + digits.substr(static_cast<std::size_t>(exponent + 1));
            }
            else
                out = "0." + std::string(static_cast<std::size_t>(-exponent - 1), '0') + digits;
            return FromAscii((negative ? "-" : "") + out);
        }

        // Convert.ToString(object)
        ustr ConvertToString(const ordered_json *v)
        {
            if (!v || v->is_null()) return ustr();
            if (v->is_string()) return JsonString(*v);
            if (v->is_boolean()) return v->get<bool>() ? u"True" : u"False";
            if (v->is_number())
            {
                if (IsInt64(*v)) return ToString(v->get<long long>());
                double d;
                if (!NumberAsDouble(*v, d)) return ustr();
                return FormatDouble(d);
            }
            if (v->is_object()) return kDictionaryTypeName;
            return kListTypeName;
        }

        int ToInt32Checked(long long v)
        {
            if (v < INT32_MIN || v > INT32_MAX)
                Throw("System.OverflowException", u"Value was either too large or too small for an Int32.");
            return static_cast<int>(v);
        }

        // Convert.ToInt32(object)
        int ConvertToInt32(const ordered_json *v)
        {
            if (!v || v->is_null()) return 0;
            if (v->is_boolean()) return v->get<bool>() ? 1 : 0;
            if (v->is_string()) return ParseInt32(JsonString(*v));
            if (v->is_number())
            {
                if (IsInt64(*v)) return ToInt32Checked(v->get<long long>());
                double d;
                if (!NumberAsDouble(*v, d)) return 0;
                if (!(d >= -2147483648.5 && d < 2147483647.5))
                    Throw("System.OverflowException", u"Value was either too large or too small for an Int32.");
                return static_cast<int>(std::nearbyint(d)); // banker's rounding (default FE_TONEAREST)
            }
            Throw("System.InvalidCastException", u"Unable to cast object of type '" +
                                                    ustr(v->is_object() ? kDictionaryTypeName : kListTypeName) +
                                                    u"' to type 'System.IConvertible'.");
        }

        // (value as IEnumerable<object>)?.OfType<Dictionary<string, object>>() ?? []
        std::vector<const ordered_json *> DictionaryItems(const ordered_json *v)
        {
            std::vector<const ordered_json *> out;
            if (!v || !v->is_array()) return out;
            for (const auto &item : *v)
                if (item.is_object()) out.push_back(&item);
            return out;
        }
    }

    OptionsPreset ConvertPreset(const ordered_json &root)
    {
        if (!root.is_array())
            Throw("System.ArgumentException", u"JSON root must be an array.");
        OptionsPreset preset;
        for (const auto &step : root)
        {
            if (!step.is_object())
                Throw("System.ArgumentException", u"Each array element must be an object.");
            OptionsPresetStep s;
            s.name = ConvertToString(GetValueOrDefault(step, u"name"));
            for (const ordered_json *group : DictionaryItems(GetValueOrDefault(step, u"groups")))
            {
                OptionsPresetGroup g;
                g.name = ConvertToString(GetValueOrDefault(*group, u"name"));
                for (const ordered_json *choice : DictionaryItems(GetValueOrDefault(*group, u"choices")))
                {
                    OptionsPresetChoice c;
                    c.name = ConvertToString(GetValueOrDefault(*choice, u"name"));
                    c.idx = ConvertToInt32(GetValueOrDefault(*choice, u"idx"));
                    g.choices.push_back(std::move(c));
                }
                s.groups.push_back(std::move(g));
            }
            preset.steps.push_back(std::move(s));
        }
        return preset;
    }

    // ======================================================================================
    // XmlScriptInstaller
    // ======================================================================================
    namespace
    {
        ustr NormalizeSeparators(uview p)
        {
            return Replace(Replace(p, u'\\', path::DirectorySeparatorChar), u'/', path::DirectorySeparatorChar);
        }

        int AddWrapping(int a, int b)
        {
            return static_cast<int>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
        }

        // One term of the lazily evaluated FilesToInstall.Union(...) chain.
        struct FileSource
        {
            Option *option = nullptr;
            bool filtered = false; // installAnyway: file.AlwaysInstall || (InstallIfUsable && usable)
        };

        class XmlScriptInstaller
        {
        public:
            explicit XmlScriptInstaller(const Mod &mod) : m_mod(mod) {}

            std::vector<Instruction> Install(XmlScript &script, ConditionStateManager &state, CoreDelegates &delegates,
                                             const std::vector<FileSource> &filesToInstall)
            {
                try
                {
                    InstallFiles(script, state, delegates, filesToInstall);
                }
                catch (const NetException &e)
                {
                    m_instructions.push_back(Instruction::InstallError(u"fatal", e.Message()));
                }
                catch (const std::exception &e)
                {
                    m_instructions.push_back(Instruction::InstallError(u"fatal", Utf8ToUtf16(e.what())));
                }
                return std::move(m_instructions);
            }

        private:
            const Mod &m_mod;
            std::vector<Instruction> m_instructions;

            const ustr &Prefix() const
            {
                if (!m_mod.Prefix()) Throw("System.ArgumentNullException", u"Value cannot be null. (Parameter 'path1')");
                return *m_mod.Prefix();
            }

            void InstallFiles(XmlScript &script, ConditionStateManager &state, CoreDelegates &delegates,
                              const std::vector<FileSource> &filesToInstall)
            {
                const int priorityOffset = 1000000000;
                for (const auto &file : script.requiredInstallFiles)
                    InstallFile(*file, -priorityOffset);

                std::unordered_set<const InstallableFile *> seen;
                for (const auto &src : filesToInstall)
                {
                    for (const auto &file : src.option->Files())
                    {
                        if (src.filtered)
                        {
                            const bool include = file->alwaysInstall ||
                                                 (file->installIfUsable && src.option->GetOptionType(state, delegates) != OptionType::NotUsable);
                            if (!include) continue;
                        }
                        if (!seen.insert(file.get()).second) continue;
                        InstallFile(*file, 0);
                    }
                }

                for (auto &set : script.conditionallyInstalledFileSets)
                {
                    if (!set.condition) ThrowNullReference();
                    if (set.condition->GetIsFulfilled(state, delegates))
                        for (const auto &file : set.files) InstallFile(*file, priorityOffset);
                }
                m_instructions.push_back(Instruction::EnableAllPlugins());
            }

            void InstallFile(const InstallableFile &file, int priorityOffset)
            {
                if (file.isFolder)
                {
                    InstallFolderFromMod(file);
                    return;
                }
                const ustr source = NormalizeSeparators(path::Combine(Prefix(), file.source));
                const std::size_t count = m_mod.GetFileList(source, true, false).size();
                if (count == 1)
                {
                    const ustr dest = NormalizeSeparators(file.destination);
                    InstallFileFromMod(source, dest, AddWrapping(file.priority, priorityOffset));
                }
                else
                {
                    m_instructions.push_back(Instruction::InstallError(
                        u"warning", count == 0 ? u"Source doesn't match any files: \"" + source + u"\""
                                               : u"Source matches a directory, was supposed to be a file: \"" + source + u"\""));
                }
            }

            void InstallFolderFromMod(const InstallableFile &file)
            {
                const ustr combined = path::Combine(Prefix(), file.source);
                const std::vector<ustr> modFiles = m_mod.GetFileList(combined, true, false);
                const ustr sep(1, path::DirectorySeparatorChar);
                ustr from = NormalizeSeparators(combined);
                if (!EndsWith(from, sep)) from += sep;
                ustr to = NormalizeSeparators(file.destination);
                if (!to.empty() && !EndsWith(to, sep)) to += sep;
                for (const ustr &modFile : modFiles)
                {
                    const std::ptrdiff_t length = static_cast<std::ptrdiff_t>(modFile.size()) - static_cast<std::ptrdiff_t>(from.size());
                    if (length <= 0)
                        Throw("System.Exception", u"Failed to install \"" + from + u"\" as folder");
                    ustr newName = modFile.substr(from.size(), static_cast<std::size_t>(length));
                    if (!to.empty()) newName = path::Combine(to, newName);
                    InstallFileFromMod(modFile, newName, file.priority);
                }
            }

            void InstallFileFromMod(const ustr &fromPath, ustr toPath, int priority)
            {
                if (EndsWith(toPath, path::AltDirectorySeparatorChar) || EndsWith(toPath, path::DirectorySeparatorChar))
                {
                    m_instructions.push_back(Instruction::CreateMKDir(toPath));
                    return;
                }
                if (toPath.empty()) toPath = path::GetFileName(uview(fromPath));
                std::ptrdiff_t idx = -1;
                for (std::size_t i = 0; i < m_instructions.size(); ++i)
                {
                    const auto &ins = m_instructions[i];
                    if (ins.type == ustr(u"copy") && ins.destination == toPath)
                    {
                        idx = static_cast<std::ptrdiff_t>(i);
                        break;
                    }
                }
                if (idx == -1)
                    m_instructions.push_back(Instruction::CreateCopy(fromPath, toPath, priority));
                else if (ShouldUpdate(m_instructions[static_cast<std::size_t>(idx)], fromPath, priority))
                    m_instructions[static_cast<std::size_t>(idx)] = Instruction::CreateCopy(fromPath, toPath, priority);
            }

            static bool ShouldUpdate(const Instruction &old, const ustr &fromPath, int priority)
            {
                if (priority != old.priority) return priority > old.priority;
                if (!old.source) return true; // String.CompareTo(null) == 1
                return CompareOrdinal(fromPath, *old.source) > 0;
            }
        };
    }

    // ======================================================================================
    // XmlScriptExecutor
    // ======================================================================================
    namespace
    {
        class Executor : public std::enable_shared_from_this<Executor>
        {
        public:
            Executor(std::shared_ptr<Mod> mod, std::shared_ptr<XmlScript> script, std::shared_ptr<CoreDelegates> delegates,
                     std::optional<OptionsPreset> preset, bool preselect, CompletionFn onComplete)
                : m_mod(std::move(mod)), m_script(std::move(script)), m_delegates(std::move(delegates)),
                  m_preset(std::move(preset)), m_preselect(preselect), m_onComplete(std::move(onComplete))
            {
            }

            void Run();

        private:
            // The original takes no lock. This one keeps the executor's state consistent, and is
            // released while the host's dialog callbacks run (CallHost): a host may wait inside
            // UpdateState for another thread that selects or continues.
            std::mutex m_mutex;
            std::unique_lock<std::mutex> *m_lock = nullptr; // the holder's lock, while held

            template <typename F>
            void CallHost(F &&call)
            {
                std::unique_lock<std::mutex> *mine = m_lock;
                mine->unlock();
                struct Relock
                {
                    Executor *self;
                    std::unique_lock<std::mutex> *lock;
                    ~Relock()
                    {
                        lock->lock();
                        self->m_lock = lock;
                    }
                } relock{this, mine};
                call();
            }

            std::shared_ptr<Mod> m_mod;
            std::shared_ptr<XmlScript> m_script;
            std::shared_ptr<CoreDelegates> m_delegates;
            std::optional<OptionsPreset> m_preset;
            bool m_preselect;
            CompletionFn m_onComplete;
            bool m_completed = false;

            ConditionStateManager m_state;
            std::set<const Option *> m_selected;
            int m_stepIdx = -1;

            std::vector<std::unique_ptr<InstallStep>> &Steps() { return m_script->installSteps; }
            CoreDelegates &D() { return *m_delegates; }

            void Complete(ExecutionResult result)
            {
                if (m_completed) return; // the original would throw from TaskCompletionSource here
                m_completed = true;
                auto fn = std::move(m_onComplete);
                fn(std::move(result));
            }

            void Fail(const std::exception &e)
            {
                ExecutionResult r;
                r.kind = ExecutionResult::Kind::Error;
                r.error = DescribeException(e);
                Complete(std::move(r));
            }

            OptionType Resolve(Option &o) { return o.GetOptionType(m_state, D()); }

            bool IsVisible(InstallStep &step)
            {
                return step.VisibilityCondition() == nullptr || step.VisibilityCondition()->GetIsFulfilled(m_state, D());
            }

            void EnableOption(Option &option)
            {
                m_selected.insert(&option);
                for (const auto &flag : option.Flags())
                    m_state.SetFlagValue(flag.name, flag.conditionalValue, &option);
            }

            void DisableOption(Option &option)
            {
                m_selected.erase(&option);
                m_state.RemoveFlags(&option);
            }

            void FixSteps()
            {
                for (auto &step : Steps())
                    for (auto &group : step->OptionGroups())
                    {
                        int required = 0;
                        for (auto &o : group->Options())
                            if (Resolve(*o) == OptionType::Required) ++required;
                        if (required > 1 && group->Type() == OptionGroupType::SelectAtMostOne)
                            group->SetType(OptionGroupType::SelectAny);
                        else if (required > 1 && group->Type() == OptionGroupType::SelectExactlyOne)
                            group->SetType(OptionGroupType::SelectAtLeastOne);
                    }
            }

            void FixSelected(InstallStep &step)
            {
                for (auto &group : step.OptionGroups())
                    for (auto &o : group->Options())
                    {
                        const OptionType type = Resolve(*o);
                        if (type == OptionType::Required)
                            EnableOption(*o);
                        else if (type == OptionType::NotUsable)
                            DisableOption(*o);
                    }
            }

            void PreselectOptions(InstallStep &step)
            {
                std::vector<const OptionsPresetStep *> stepPresets;
                if (m_preset)
                    for (const auto &ps : m_preset->steps)
                        if (step.Name() && ps.name == *step.Name()) stepPresets.push_back(&ps);

                for (auto &group : step.OptionGroups())
                {
                    std::vector<const OptionsPresetGroup *> groupPresets;
                    for (const auto *sp : stepPresets)
                        for (const auto &pg : sp->groups)
                            if (pg.name == group->Name()) groupPresets.push_back(&pg);

                    bool anySelected = false;
                    for (auto &o : group->Options())
                        if (m_selected.count(o.get()))
                        {
                            anySelected = true;
                            break;
                        }
                    if (anySelected) continue;

                    bool setFirst = group->Type() == OptionGroupType::SelectExactlyOne;
                    for (auto &option : group->Options())
                    {
                        OptionType type = Resolve(*option);
                        bool isPreset = false;
                        for (const auto *gp : groupPresets)
                            for (const auto &choice : gp->choices)
                                if (choice.name == option->Name()) isPreset = true;

                        if (isPreset && type == OptionType::NotUsable)
                        {
                            // force preset options to be selectable
                            option->SetOptionTypeResolver(std::make_unique<StaticOptionTypeResolver>(OptionType::CouldBeUsable));
                            type = OptionType::CouldBeUsable;
                        }

                        if (type == OptionType::Required || (!m_preset && type == OptionType::Recommended) ||
                            group->Type() == OptionGroupType::SelectAll || isPreset)
                        {
                            if (!m_preset && type == OptionType::Recommended &&
                                (group->Type() == OptionGroupType::SelectExactlyOne || group->Type() == OptionGroupType::SelectAtMostOne))
                            {
                                for (auto &inner : group->Options()) DisableOption(*inner);
                            }
                            setFirst = false;
                            if (!groupPresets.empty() && !isPreset)
                                DisableOption(*option);
                            else
                                EnableOption(*option);
                        }
                    }
                    if (setFirst)
                    {
                        if (group->Options().empty())
                            Throw("System.ArgumentOutOfRangeException",
                                  u"Index was out of range. Must be non-negative and less than the size of the collection. (Parameter 'index')");
                        EnableOption(*group->Options()[0]);
                    }
                }
            }

            int FindNextIdx(int current)
            {
                for (int i = current + 1; i < static_cast<int>(Steps().size()); ++i)
                    if (IsVisible(*Steps()[static_cast<std::size_t>(i)])) return i;
                return -1;
            }

            int FindPrevIdx(int current)
            {
                for (int i = current - 1; i >= 0; --i)
                    if (IsVisible(*Steps()[static_cast<std::size_t>(i)])) return i;
                return 0;
            }

            InstallStep &StepAt(int idx)
            {
                if (idx < 0 || idx >= static_cast<int>(Steps().size()))
                    Throw("System.ArgumentOutOfRangeException",
                          u"Index was out of range. Must be non-negative and less than the size of the collection. (Parameter 'index')");
                return *Steps()[static_cast<std::size_t>(idx)];
            }

            std::vector<Instruction> CollectInstructions()
            {
                std::vector<FileSource> filesToInstall;
                for (auto &step : Steps())
                    for (auto &group : step->OptionGroups())
                        for (auto &option : group->Options())
                        {
                            if (m_selected.count(option.get()))
                                filesToInstall.push_back(FileSource{option.get(), false});
                            else
                            {
                                // installAnyway.Any(): evaluated eagerly, short-circuiting
                                bool any = false;
                                for (const auto &file : option->Files())
                                    if (file->alwaysInstall || (file->installIfUsable && Resolve(*option) != OptionType::NotUsable))
                                    {
                                        any = true;
                                        break;
                                    }
                                if (any) filesToInstall.push_back(FileSource{option.get(), true});
                            }
                        }
                XmlScriptInstaller installer(*m_mod);
                return installer.Install(*m_script, m_state, D(), filesToInstall);
            }

            void SendState(int stepIdx)
            {
                const ustr &prefix = *m_mod->Prefix();
                std::vector<UiStep> ui;
                int idx = 0;
                for (auto &step : Steps())
                {
                    UiStep s;
                    s.id = idx++;
                    s.name = step->Name();
                    s.visible = IsVisible(*step);
                    ui.push_back(std::move(s));
                }
                for (std::size_t i = 0; i < Steps().size(); ++i)
                {
                    InstallStep &inStep = *Steps()[i];
                    // m_Preset.Value.steps.FirstOrDefault(...): a struct, so "not found" is a
                    // default step whose groups are null.
                    const OptionsPresetStep *stepPreset = nullptr;
                    if (m_preset)
                        for (const auto &ps : m_preset->steps)
                            if (inStep.Name() && ps.name == *inStep.Name())
                            {
                                stepPreset = &ps;
                                break;
                            }
                    ui[i].order = ustr(ToString(inStep.GroupSortOrder()));
                    std::vector<UiGroup> groups;
                    int gidx = 0;
                    for (auto &group : inStep.OptionGroups())
                    {
                        const OptionsPresetGroup *groupPreset = nullptr;
                        if (stepPreset)
                            for (const auto &pg : stepPreset->groups)
                                if (pg.name == group->Name())
                                {
                                    groupPreset = &pg;
                                    break;
                                }
                        UiGroup g;
                        g.id = gidx++;
                        g.name = group->Name();
                        g.type = ustr(ToString(group->Type()));
                        const bool selectAll = group->Type() == OptionGroupType::SelectAll;
                        int oidx = 0;
                        for (auto &option : group->Options())
                        {
                            const OptionType type = Resolve(*option);
                            bool choicePreset = false;
                            if (groupPreset && type != OptionType::Required && !selectAll)
                                for (const auto &c : groupPreset->choices)
                                    if (c.name == option->Name())
                                    {
                                        choicePreset = true;
                                        break;
                                    }
                            nstr conditionMsg;
                            if (type == OptionType::NotUsable) conditionMsg = option->GetConditionMessage(m_state, D());
                            UiOption o;
                            o.id = oidx++;
                            o.name = option->Name();
                            o.description = option->Description();
                            if (!IsNullOrEmpty(option->ImagePath())) o.image = path::Combine(prefix, *option->ImagePath());
                            o.selected = m_selected.count(option.get()) > 0;
                            o.preset = choicePreset;
                            o.type = ustr(ToString(type));
                            o.conditionMsg = std::move(conditionMsg);
                            g.options.push_back(std::move(o));
                        }
                        groups.push_back(std::move(g));
                    }
                    ui[i].groups = std::move(groups);
                }
                CallHost([&] { D().ui().UpdateState(ui, stepIdx); });
            }

            void ProcessStep(int stepIdx)
            {
                if (stepIdx == -1)
                {
                    CallHost([&] { D().ui().EndDialog(); });
                    ExecutionResult r;
                    r.instructions = CollectInstructions();
                    Complete(std::move(r));
                }
                else
                {
                    PreselectOptions(StepAt(stepIdx));
                    SendState(stepIdx);
                }
            }

            // ---- UI callbacks ------------------------------------------------------------------
            void OnSelect(int stepId, int groupId, const std::vector<int> &optionIds)
            {
                std::unique_lock lock(m_mutex);
                m_lock = &lock;
                try
                {
                    auto &groups = StepAt(stepId).OptionGroups();
                    if (groupId < 0 || groupId >= static_cast<int>(groups.size()))
                        Throw("System.ArgumentOutOfRangeException",
                              u"Index was out of range. Must be non-negative and less than the size of the collection. (Parameter 'index')");
                    auto &options = groups[static_cast<std::size_t>(groupId)]->Options();
                    const std::set<int> ids(optionIds.begin(), optionIds.end());
                    for (int i = 0; i < static_cast<int>(options.size()); ++i)
                    {
                        Option &o = *options[static_cast<std::size_t>(i)];
                        if (ids.count(i) || Resolve(o) == OptionType::Required)
                            EnableOption(o);
                        else
                            DisableOption(o);
                    }
                    FixSelected(StepAt(m_stepIdx));
                    SendState(m_stepIdx);
                }
                catch (const std::exception &e)
                {
                    // The original rethrows out of an [UnmanagedCallersOnly] callback, which
                    // terminates the host process. Report the failure instead.
                    Fail(e);
                }
            }

            void OnContinue(bool forward, int currentStep)
            {
                std::unique_lock lock(m_mutex);
                m_lock = &lock;
                try
                {
                    if (currentStep != -1 && m_stepIdx != currentStep) return;
                    m_stepIdx = forward ? FindNextIdx(m_stepIdx) : FindPrevIdx(m_stepIdx);
                    // After completion the original still shows the step; finishing again would
                    // throw from its TaskCompletionSource (and terminate the host).
                    if (m_completed && m_stepIdx == -1) return;
                    ProcessStep(m_stepIdx);
                }
                catch (const std::exception &e)
                {
                    Fail(e);
                }
            }

            void OnFail(const std::exception &e)
            {
                std::unique_lock lock(m_mutex);
                m_lock = &lock;
                Fail(e);
            }

            void OnCancel()
            {
                std::unique_lock lock(m_mutex);
                m_lock = &lock;
                ExecutionResult r;
                r.kind = ExecutionResult::Kind::Canceled;
                Complete(std::move(r));
            }
        };

        void Executor::Run()
        {
            std::unique_lock lock(m_mutex);
            m_lock = &lock;
            XmlScript &script = *m_script;
            if (script.modPrerequisites && !script.modPrerequisites->GetIsFulfilled(m_state, D()))
            {
                ExecutionResult r;
                r.instructions.push_back(Instruction::InstallError(
                    u"fatal", u"Installer Prerequisits not fulfilled: " + script.modPrerequisites->GetMessage(m_state, D(), false)));
                Complete(std::move(r));
                return;
            }

            m_selected.clear();
            FixSteps();

            if (m_preset && !m_preselect)
            {
                // headless: preselect every visible step, never touch the UI
                for (auto &step : Steps())
                {
                    if (step->VisibilityCondition() && !step->VisibilityCondition()->GetIsFulfilled(m_state, D()))
                        continue;
                    PreselectOptions(*step);
                    FixSelected(*step);
                }
                ExecutionResult r;
                r.instructions = CollectInstructions();
                Complete(std::move(r));
                return;
            }

            HeaderInfo &header = script.header;
            const ustr &prefix = *m_mod->Prefix();
            if (IsNullOrEmpty(header.imagePath))
                header.imagePath = m_mod->ScreenshotPath().empty() ? nstr() : nstr(path::Combine(prefix, m_mod->ScreenshotPath()));
            if (header.height < 0 && header.ShowImage())
                header.height = 75;

            m_stepIdx = FindNextIdx(-1);

            // The callbacks keep the executor alive, like the original's GCHandle: a host may still
            // drive the dialog after the install completed (bindings.cpp releases them once the
            // install is over and the handler disposed).
            std::shared_ptr<Executor> self = shared_from_this();
            SelectFn select = [self](int stepId, int groupId, const std::vector<int> &ids) { self->OnSelect(stepId, groupId, ids); };
            ContinueFn cont = [self](bool forward, int current) { self->OnContinue(forward, current); };
            CancelFn cancel = [self]() { self->OnCancel(); };
            FailFn fail = [self](const std::exception &e) { self->OnFail(e); };

            HeaderImage image;
            image.path = IsNullOrEmpty(header.imagePath) ? nstr() : nstr(path::Combine(prefix, *header.imagePath));
            image.showFade = header.ShowFade();
            image.height = header.height;
            CallHost([&] {
                D().ui().StartDialog(header.title ? *header.title : ustr(), image, std::move(select), std::move(cont), std::move(cancel),
                                     std::move(fail));
            });
            ProcessStep(m_stepIdx);
        }
    }

    // The UI keeps the executor alive through the callbacks it holds; this registry keeps
    // it alive until it completes (or forever if the host never finishes the dialog, which
    // is what the original's leaked GCHandle does too).
    namespace
    {
        std::mutex g_liveMutex;
        std::set<std::shared_ptr<Executor>> g_live;
    }

    void ExecuteXmlScript(std::shared_ptr<Mod> mod, std::shared_ptr<XmlScript> script, std::shared_ptr<CoreDelegates> delegates,
                          std::optional<OptionsPreset> preset, bool preselect, CompletionFn onComplete)
    {
        auto holder = std::make_shared<std::shared_ptr<Executor>>();
        CompletionFn wrapped = [holder, onComplete = std::move(onComplete)](ExecutionResult r) {
            std::shared_ptr<Executor> self = *holder;
            {
                std::lock_guard lock(g_liveMutex);
                g_live.erase(self);
            }
            onComplete(std::move(r));
        };
        auto executor = std::make_shared<Executor>(std::move(mod), std::move(script), std::move(delegates), std::move(preset),
                                                   preselect, std::move(wrapped));
        *holder = executor;
        {
            std::lock_guard lock(g_liveMutex);
            g_live.insert(executor);
        }
        try
        {
            executor->Run();
        }
        catch (...)
        {
            std::lock_guard lock(g_liveMutex);
            g_live.erase(executor);
            throw;
        }
    }
}
