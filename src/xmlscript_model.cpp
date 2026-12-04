#include "netsort.hpp"
#include "xmlscript.hpp"

namespace fomod
{
    int netsort::StringCompare(SortOrder order, const nstr &x, const nstr &y)
    {
        const auto doCompare = [](const nstr &a, const nstr &b) -> int {
            if (IsNullOrEmpty(a))
                return IsNullOrEmpty(b) ? 0 : -1;
            if (!b) return 1; // String.CompareTo(null)
            return CompareOrdinal(*a, *b);
        };
        switch (order)
        {
        case SortOrder::Ascending: return doCompare(x, y);
        case SortOrder::Descending: return doCompare(y, x);
        default: return 0;
        }
    }

    const char16_t *ToString(OptionType v)
    {
        switch (v)
        {
        case OptionType::Required: return u"Required";
        case OptionType::Optional: return u"Optional";
        case OptionType::Recommended: return u"Recommended";
        case OptionType::NotUsable: return u"NotUsable";
        case OptionType::CouldBeUsable: return u"CouldBeUsable";
        }
        return u"";
    }

    const char16_t *ToString(OptionGroupType v)
    {
        switch (v)
        {
        case OptionGroupType::SelectAtLeastOne: return u"SelectAtLeastOne";
        case OptionGroupType::SelectAtMostOne: return u"SelectAtMostOne";
        case OptionGroupType::SelectExactlyOne: return u"SelectExactlyOne";
        case OptionGroupType::SelectAll: return u"SelectAll";
        case OptionGroupType::SelectAny: return u"SelectAny";
        }
        return u"";
    }

    const char16_t *ToString(SortOrder v)
    {
        switch (v)
        {
        case SortOrder::Ascending: return u"Ascending";
        case SortOrder::Descending: return u"Descending";
        case SortOrder::Explicit: return u"Explicit";
        }
        return u"";
    }

    const char16_t *ToString(PluginState v)
    {
        switch (v)
        {
        case PluginState::Missing: return u"Missing";
        case PluginState::Inactive: return u"Inactive";
        case PluginState::Active: return u"Active";
        }
        return u"";
    }

    // ---- ConditionStateManager ---------------------------------------------------------
    std::optional<ustr> ConditionStateManager::GetFlag(const ustr &name) const
    {
        const auto it = m_flags.find(name);
        if (it == m_flags.end()) return std::nullopt;
        return it->second.value;
    }

    void ConditionStateManager::SetFlagValue(const ustr &name, const ustr &value, const Option *owner)
    {
        auto &flag = m_flags[name];
        flag.value = value;
        flag.owner = owner;
    }

    void ConditionStateManager::RemoveFlags(const Option *owner)
    {
        for (auto it = m_flags.begin(); it != m_flags.end();)
        {
            if (it->second.owner == owner)
                it = m_flags.erase(it);
            else
                ++it;
        }
    }

    // ---- conditions ----------------------------------------------------------------------
    bool CompositeCondition::GetIsFulfilled(ConditionStateManager &state, CoreDelegates &delegates)
    {
        bool all = m_operator == ConditionOperator::And;
        for (auto &c : m_conditions)
        {
            const bool fulfilled = c->GetIsFulfilled(state, delegates);
            if (m_operator == ConditionOperator::And)
                all = all && fulfilled;
            else
                all = all || fulfilled;
        }
        return all;
    }

    ustr CompositeCondition::GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert)
    {
        bool all = m_operator == ConditionOperator::And;
        std::vector<ustr> lines;
        for (auto &c : m_conditions)
        {
            const bool fulfilled = c->GetIsFulfilled(state, delegates);
            if (!fulfilled)
                lines.push_back(c->GetMessage(state, delegates, invert));
            all = m_operator == ConditionOperator::And ? (all && fulfilled) : (all || fulfilled);
        }
        const ustr message = Join(lines, m_operator == ConditionOperator::Or ? u" OR\n" : u"\n");
        return (all && !invert) ? ustr(u"Passed") : message;
    }

    bool FlagCondition::GetIsFulfilled(ConditionStateManager &state, CoreDelegates &)
    {
        const auto value = state.GetFlag(m_flagName);
        if (m_value.empty())
            return !value || value->empty();
        return value && *value == m_value;
    }

    ustr FlagCondition::GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert)
    {
        if (GetIsFulfilled(state, delegates) && !invert)
            return u"Passed";
        return u"Flag '" + m_flagName + u"' is " + (invert ? u"" : u"not ") + m_value + u".";
    }

    bool PluginCondition::GetIsFulfilled(ConditionStateManager &, CoreDelegates &delegates)
    {
        switch (m_state)
        {
        case PluginState::Active: return delegates.plugin().IsActive(m_pluginPath);
        case PluginState::Inactive:
            return delegates.plugin().IsPresent(m_pluginPath) && !delegates.plugin().IsActive(m_pluginPath);
        case PluginState::Missing: return !delegates.plugin().IsPresent(m_pluginPath);
        }
        return false;
    }

    ustr PluginCondition::GetMessage(ConditionStateManager &state, CoreDelegates &delegates, bool invert)
    {
        if (GetIsFulfilled(state, delegates) && !invert)
            return u"Passed";
        return u"File '" + m_pluginPath + u"' is " + ToString(m_state);
    }

    namespace
    {
        Version TryParseVersionOrZero(const ustr &s)
        {
            Version v(0, 0, 0, 0);
            try
            {
                if (!s.empty()) v = Version::Parse(s);
            }
            catch (const NetException &)
            {
                // treat an unparsable version string as 0.0.0.0
            }
            return v;
        }
    }

    bool GameVersionCondition::GetIsFulfilled(ConditionStateManager &, CoreDelegates &delegates)
    {
        const Version game = TryParseVersionOrZero(delegates.context().GetCurrentGameVersion());
        return game >= m_min;
    }

    ustr GameVersionCondition::GetMessage(ConditionStateManager &, CoreDelegates &delegates, bool invert)
    {
        const Version game = TryParseVersionOrZero(delegates.context().GetCurrentGameVersion());
        if (game < m_min && !invert)
            return u"This mod requires v" + m_min.ToString() + u" or higher of the game. You have " + game.ToString() +
                   u". Please update your game.";
        return u"Passed";
    }

    bool ModManagerCondition::GetIsFulfilled(ConditionStateManager &, CoreDelegates &delegates)
    {
        const ustr s = delegates.context().GetAppVersion();
        const Version app = s.empty() ? Version(0, 0, 0, 0) : Version::Parse(s);
        return app >= m_min;
    }

    ustr ModManagerCondition::GetMessage(ConditionStateManager &, CoreDelegates &delegates, bool invert)
    {
        const ustr s = delegates.context().GetAppVersion();
        const Version app = s.empty() ? Version(0, 0, 0, 0) : Version::Parse(s);
        if (app < m_min && !invert)
            return u"This mod requires v" + m_min.ToString() + u" or higher.";
        return u"Passed";
    }

    bool SEVersionCondition::GetIsFulfilled(ConditionStateManager &, CoreDelegates &delegates)
    {
        const ustr s = delegates.context().GetExtenderVersion(m_extender);
        std::optional<Version> installed;
        try
        {
            if (!s.empty()) installed = Version::Parse(s);
        }
        catch (const NetException &)
        {
        }
        return installed && *installed >= m_min;
    }

    ustr SEVersionCondition::GetMessage(ConditionStateManager &, CoreDelegates &delegates, bool)
    {
        // The original parses without a guard here, so a missing extender throws.
        const Version installed = Version::Parse(delegates.context().GetExtenderVersion(m_extender));
        if (installed < m_min)
            return u"This mod requires " + m_extender + u" v" + m_min.ToString() + u" or higher. You have " +
                   installed.ToString() + u". Please update from http://" + m_extender + u".silverlock.org";
        return u"Passed";
    }

    // ---- resolvers ---------------------------------------------------------------------------
    nstr StaticOptionTypeResolver::ResolveConditionMessage(ConditionStateManager &, CoreDelegates &)
    {
        if (m_type == OptionType::NotUsable) return ustr(u"hardcoded");
        return std::nullopt;
    }

    void ConditionalOptionTypeResolver::AddPattern(OptionType type, ConditionPtr condition)
    {
        m_patterns.push_back(Pattern{type, std::move(condition)});
    }

    OptionType ConditionalOptionTypeResolver::ResolveOptionType(ConditionStateManager &state, CoreDelegates &delegates)
    {
        for (auto &p : m_patterns)
        {
            if (!p.condition) ThrowNullReference();
            if (p.condition->GetIsFulfilled(state, delegates))
                return p.type;
        }
        return m_default;
    }

    nstr ConditionalOptionTypeResolver::ResolveConditionMessage(ConditionStateManager &state, CoreDelegates &delegates)
    {
        std::vector<ustr> unmatched;
        for (auto &p : m_patterns)
        {
            if (!p.condition) ThrowNullReference();
            if (p.condition->GetIsFulfilled(state, delegates))
            {
                if (p.type == OptionType::NotUsable)
                    return p.condition->GetMessage(state, delegates, true);
                return std::nullopt;
            }
            if (p.type != OptionType::NotUsable)
                unmatched.push_back(u"Not: " + p.condition->GetMessage(state, delegates, true));
        }
        if (unmatched.empty())
            Throw("System.InvalidOperationException", u"Sequence contains no elements");
        return Join(unmatched, u"\n");
    }

    // ---- InstallableFile ---------------------------------------------------------------------
    int InstallableFile::CompareTo(const InstallableFile &other) const
    {
        int r = priority == other.priority ? 0 : (priority < other.priority ? -1 : 1);
        if (r == 0)
        {
            r = isFolder == other.isFolder ? 0 : (!isFolder ? -1 : 1);
            if (r == 0)
            {
                r = CompareOrdinalIgnoreCase(source, other.source);
                if (r == 0)
                    r = CompareOrdinalIgnoreCase(destination, other.destination);
            }
        }
        return r;
    }

    // ---- Option / OptionGroup / InstallStep ------------------------------------------------
    Option::Option(ustr name, ustr description, nstr imagePath, std::unique_ptr<IOptionTypeResolver> type)
        : m_name(std::move(name)), m_description(std::move(description)), m_imagePath(std::move(imagePath)),
          m_resolver(type ? std::move(type) : std::make_unique<StaticOptionTypeResolver>(OptionType::NotUsable))
    {
    }

    void Option::SetOptionTypeResolver(std::unique_ptr<IOptionTypeResolver> resolver)
    {
        m_resolver = resolver ? std::move(resolver) : std::make_unique<StaticOptionTypeResolver>(OptionType::NotUsable);
    }

    OptionType Option::GetOptionType(ConditionStateManager &state, CoreDelegates &delegates)
    {
        return m_resolver->ResolveOptionType(state, delegates);
    }

    nstr Option::GetConditionMessage(ConditionStateManager &state, CoreDelegates &delegates)
    {
        return m_resolver->ResolveConditionMessage(state, delegates);
    }

    void OptionGroup::AddOption(std::unique_ptr<Option> option)
    {
        if (m_order == SortOrder::Explicit)
        {
            m_options.push_back(std::move(option));
            return;
        }
        const SortOrder order = m_order;
        netsort::SortedInsert(m_options, std::move(option), [order](const std::unique_ptr<Option> &x, const std::unique_ptr<Option> &y) {
            return netsort::StringCompare(order, x->Name(), y->Name());
        });
    }

    void InstallStep::AddGroup(std::unique_ptr<OptionGroup> group)
    {
        if (m_groupOrder == SortOrder::Explicit)
        {
            m_groups.push_back(std::move(group));
            return;
        }
        const SortOrder order = m_groupOrder;
        netsort::SortedInsert(m_groups, std::move(group), [order](const std::unique_ptr<OptionGroup> &x, const std::unique_ptr<OptionGroup> &y) {
            return netsort::StringCompare(order, x->Name(), y->Name());
        });
    }
}
