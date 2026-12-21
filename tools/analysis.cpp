#include "analysis.hpp"

#include "strings.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace fomod::analysis
{
    namespace
    {
        using json = project::json;
        using namespace strings;

        const std::set<std::string> kPluginExts{"esp", "esm", "esl"};
        const std::set<std::string> kArchiveExts{"bsa", "ba2"};
        // files the game or its extenders use; anything else (readmes, screenshots) is documentation
        const std::set<std::string> kGameExts{"esp", "esm", "esl", "bsa", "ba2", "dds", "nif", "kf", "hkx", "tri", "pex", "psc",
                                              "fuz", "wav", "xwm", "lip", "dll", "swf", "seq", "ini", "json", "toml", "strings",
                                              "dlstrings", "ilstrings", "bgsm", "bgem", "egm", "btr", "bto", "lod", "txt_dll"};
        const std::set<std::string> kImageExts{"png", "jpg", "jpeg", "gif", "bmp"};

        // ---- the installer's view: units and what they write -----------------------------------
        struct Mapping
        {
            std::string source;      // mod file, as listed
            std::string dest;        // where it goes in Data, '/' separators, as written
            std::string destKey;     // lower case
            long long priority = 0;  // as the installer compares it
            std::string item;        // JSON pointer of the file/folder item
        };

        struct Unit
        {
            enum class Kind { Required, Option, Conditional } kind = Kind::Option;
            std::string where;       // JSON pointer
            std::string label;       // human context
            int step = -1, group = -1, option = -1;
            std::string groupType;
            std::vector<Mapping> maps;
            std::vector<const json *> facts; // conditions that hold whenever this unit installs
            int pos = 0;                     // display position of the page they are tested on
        };

        class Analyzer
        {
        public:
            Analyzer(const json &p, const std::vector<ModFile> &files, const ContentHasher &hasher) : m_p(p), m_files(files), m_hasher(hasher)
            {
                for (std::size_t i = 0; i < files.size(); ++i) m_byKey[Key(files[i].path)] = i;
            }

            std::vector<Finding> Run()
            {
                CollectFlags();
                BuildUnits();
                CheckConditions();
                CheckFlagOrder();
                CheckOptions();
                CheckGroups();
                CheckConflicts();
                CheckPaths();
                CheckBsas();
                CheckOrphans();
                CheckImages();
                CheckInfo();
                CheckSortOrder();
                return std::move(m_out);
            }

        private:
            const json &m_p;
            const std::vector<ModFile> &m_files;
            const ContentHasher &m_hasher;
            std::map<std::string, std::size_t> m_byKey; // file key -> index
            std::vector<Unit> m_units;
            std::vector<Finding> m_out;
            // flag name -> value -> display positions of the steps whose options set it
            std::map<std::string, std::map<std::string, std::vector<int>>> m_flagSets;
            std::vector<int> m_stepPos; // step index -> display position

            void Add(Severity s, const char *code, const std::string &where, const std::string &context, std::string message)
            {
                m_out.push_back(Finding{s, code, where, context, std::move(message)});
            }

            static std::string P(const std::string &base, const char *key) { return base + "/" + key; }
            static std::string P(const std::string &base, std::size_t i) { return base + "/" + std::to_string(i); }

            const json &Steps() const
            {
                static const json empty = json::array();
                return m_p.contains("steps") ? m_p["steps"] : empty;
            }

            std::string StepLabel(std::size_t s) const { return "page " + Quote(Steps()[s]["name"].get<std::string>()); }
            std::string GroupLabel(std::size_t s, std::size_t g) const
            {
                return StepLabel(s) + " > group " + Quote(Steps()[s]["groups"][g]["name"].get<std::string>());
            }
            std::string OptionLabel(std::size_t s, std::size_t g, std::size_t o) const
            {
                return GroupLabel(s, g) + " > option " + Quote(Steps()[s]["groups"][g]["options"][o]["name"].get<std::string>());
            }

            static std::string OrderOf(const json &j, const char *key) { return j.contains(key) ? j[key].get<std::string>() : "Explicit"; }

            // The order things are shown in: the listed order, or sorted by name.
            static std::vector<std::size_t> DisplayOrder(const json &items, const std::string &order)
            {
                std::vector<std::size_t> idx(items.size());
                for (std::size_t i = 0; i < idx.size(); ++i) idx[i] = i;
                if (order == "Explicit") return idx;
                std::stable_sort(idx.begin(), idx.end(), [&](std::size_t a, std::size_t b) {
                    const int c = CompareOrdinalIgnoreCase(Utf8ToUtf16(items[a]["name"].get<std::string>()),
                                                           Utf8ToUtf16(items[b]["name"].get<std::string>()));
                    return order == "Ascending" ? c < 0 : c > 0;
                });
                return idx;
            }

            void CollectFlags()
            {
                const json &steps = Steps();
                const auto order = DisplayOrder(steps, OrderOf(m_p, "stepOrder"));
                m_stepPos.assign(steps.size(), 0);
                for (std::size_t pos = 0; pos < order.size(); ++pos) m_stepPos[order[pos]] = static_cast<int>(pos);
                for (std::size_t s = 0; s < steps.size(); ++s)
                    for (const json &g : steps[s]["groups"])
                        for (const json &o : g["options"])
                            if (o.contains("flags"))
                                for (const json &f : o["flags"])
                                    m_flagSets[f["name"].get<std::string>()][f["value"].get<std::string>()].push_back(m_stepPos[s]);
            }

            // A destination without "." parts: "." and "./meshes" are Data itself and its meshes.
            static std::string UnderData(const std::string &dest)
            {
                std::string out, part;
                for (char c : Slashes(dest) + "/")
                {
                    if (c != '/')
                    {
                        part += c;
                        continue;
                    }
                    if (part != "." && !part.empty()) out += (out.empty() ? "" : "/") + part;
                    part.clear();
                }
                return out;
            }

            // ---- units -----------------------------------------------------------------------------
            void Resolve(const json &item, const std::string &where, long long offset, std::vector<Mapping> &out)
            {
                const bool folder = item.contains("folder");
                const std::string source = Slashes(item[folder ? "folder" : "file"].get<std::string>());
                const bool hasDest = item.contains("destination");
                const std::string rawDest = hasDest ? item["destination"].get<std::string>() : source;
                const long long priority = item.contains("priority") ? item["priority"].get<long long>() : 0;
                if (!folder)
                {
                    const auto it = m_byKey.find(Lower(source));
                    if (it == m_byKey.end()) return; // reported by FOMOD020
                    if (!rawDest.empty() && (rawDest.back() == '/' || rawDest.back() == '\\'))
                    {
                        Add(Severity::Warning, "FOMOD129", where, "",
                            "The file " + Quote(source) + " has destination " + Quote(rawDest) +
                                ", which ends in a slash: the installer only creates that folder and doesn't install the file. Write the "
                                "file name too (" + Quote(Slashes(rawDest) + "/" + FileName(source)) + ").");
                        return;
                    }
                    const std::string dest = rawDest.empty() ? FileName(source) : UnderData(rawDest);
                    out.push_back(Mapping{m_files[it->second].path, dest, Lower(dest), priority + offset, where});
                    return;
                }
                if (source.empty())
                    Add(Severity::Warning, "FOMOD130", where, "",
                        "It installs the whole mod folder (an empty \"folder\"). With fomod/ at the top of the archive the installer then leaves the first letter out of every path. Name each folder instead.");
                const std::string base = UnderData(rawDest);
                const std::string prefix = Lower(source).empty() ? std::string() : Lower(source) + "/";
                for (auto it = m_byKey.lower_bound(prefix); it != m_byKey.end() && StartsWith(it->first, prefix); ++it)
                {
                    const std::string &path = m_files[it->second].path;
                    const std::string rel = Slashes(path).substr(prefix.size());
                    const std::string dest = base.empty() ? rel : base + "/" + rel;
                    out.push_back(Mapping{path, dest, Lower(dest), priority, where}); // folders get no offset
                }
            }

            void BuildUnits()
            {
                const long long kOffset = 1000000000;
                if (m_p.contains("requiredFiles"))
                {
                    Unit u;
                    u.kind = Unit::Kind::Required;
                    u.where = "/requiredFiles";
                    u.label = "required files";
                    for (std::size_t i = 0; i < m_p["requiredFiles"].size(); ++i)
                        Resolve(m_p["requiredFiles"][i], P(u.where, i), -kOffset, u.maps);
                    m_units.push_back(std::move(u));
                }
                const json &steps = Steps();
                for (std::size_t s = 0; s < steps.size(); ++s)
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                    {
                        const json &group = steps[s]["groups"][g];
                        for (std::size_t o = 0; o < group["options"].size(); ++o)
                        {
                            const json &option = group["options"][o];
                            Unit u;
                            u.where = "/steps/" + std::to_string(s) + "/groups/" + std::to_string(g) + "/options/" + std::to_string(o);
                            u.label = OptionLabel(s, g, o);
                            u.step = static_cast<int>(s);
                            u.group = static_cast<int>(g);
                            u.option = static_cast<int>(o);
                            u.groupType = group["type"].get<std::string>();
                            u.pos = m_stepPos[s];
                            if (steps[s].contains("visible")) Leaves(steps[s]["visible"], u.facts);
                            if (option.contains("files"))
                                for (std::size_t i = 0; i < option["files"].size(); ++i)
                                    Resolve(option["files"][i], P(P(u.where, "files"), i), 0, u.maps);
                            m_units.push_back(std::move(u));
                        }
                    }
                if (m_p.contains("conditionalFiles"))
                    for (std::size_t c = 0; c < m_p["conditionalFiles"].size(); ++c)
                    {
                        Unit u;
                        u.kind = Unit::Kind::Conditional;
                        u.where = "/conditionalFiles/" + std::to_string(c);
                        u.label = "conditional files #" + std::to_string(c + 1);
                        u.pos = static_cast<int>(steps.size()); // tested after the last page
                        Leaves(m_p["conditionalFiles"][c]["when"], u.facts);
                        for (std::size_t i = 0; i < m_p["conditionalFiles"][c]["files"].size(); ++i)
                            Resolve(m_p["conditionalFiles"][c]["files"][i], P(P(u.where, "files"), i), kOffset, u.maps);
                        m_units.push_back(std::move(u));
                    }
            }

            // ---- conditions ------------------------------------------------------------------------
            static void Leaves(const json &c, std::vector<const json *> &out)
            {
                if (c.contains("all"))
                    for (const json &x : c["all"]) Leaves(x, out);
                else if (c.contains("any") && c["any"].size() == 1)
                    Leaves(c["any"][0], out);
                else
                    out.push_back(&c);
            }

            // Why the condition can never hold, or nothing when it can.
            std::optional<std::string> Never(const json &c) const
            {
                if (c.contains("flag"))
                {
                    const std::string name = c["flag"].get<std::string>(), value = c["value"].get<std::string>();
                    if (value.empty()) return std::nullopt;
                    const auto it = m_flagSets.find(name);
                    if (it == m_flagSets.end()) return "no option ever sets flag " + Quote(name);
                    if (it->second.count(value)) return std::nullopt;
                    std::vector<std::string> values;
                    for (const auto &[v, _] : it->second) values.push_back(Quote(v));
                    for (const auto &[v, _] : it->second)
                        if (Lower(v) == Lower(value))
                            return "flag " + Quote(name) + " is set to " + Quote(v) + ", never to " + Quote(value) +
                                   " (values are compared exactly, case included)";
                    return "flag " + Quote(name) + " is only ever set to " + List(values);
                }
                if (c.contains("any"))
                {
                    if (c["any"].empty()) return std::string("an empty \"any\" never holds");
                    std::vector<std::string> reasons;
                    for (const json &x : c["any"])
                    {
                        const auto r = Never(x);
                        if (!r) return std::nullopt;
                        reasons.push_back(*r);
                    }
                    return "none of its alternatives can hold (" + List(reasons, 3) + ")";
                }
                if (c.contains("all"))
                {
                    std::vector<const json *> leaves;
                    Leaves(c, leaves);
                    std::map<std::string, std::pair<std::string, std::string>> plugins, flags; // key -> (name, state/value)
                    for (const json *l : leaves)
                    {
                        if (l->contains("plugin"))
                        {
                            const std::string name = (*l)["plugin"].get<std::string>(), state = (*l)["state"].get<std::string>();
                            auto [it, fresh] = plugins.emplace(Lower(name), std::make_pair(name, state));
                            if (!fresh && it->second.second != state)
                                return "it needs " + Quote(name) + " to be both " + it->second.second + " and " + state;
                        }
                        else if (l->contains("flag"))
                        {
                            const std::string name = (*l)["flag"].get<std::string>(), value = (*l)["value"].get<std::string>();
                            auto [it, fresh] = flags.emplace(name, std::make_pair(name, value));
                            if (!fresh && it->second.second != value)
                                return "it needs flag " + Quote(name) + " to be both " +
                                       (it->second.second.empty() ? std::string("unset") : Quote(it->second.second)) + " and " +
                                       (value.empty() ? std::string("unset") : Quote(value));
                        }
                    }
                    for (const json *l : leaves)
                        if (auto r = Never(*l)) return r;
                    return std::nullopt;
                }
                return std::nullopt; // plugin and version conditions depend on the user's setup
            }

            // A condition that only looks at the user's setup (plugins, versions), never at choices.
            static bool DetectionOnly(const json &c)
            {
                if (c.contains("flag")) return false;
                if (c.contains("all") || c.contains("any"))
                {
                    const json &items = c[c.contains("all") ? "all" : "any"];
                    if (items.empty()) return false;
                    for (const json &x : items)
                        if (!DetectionOnly(x)) return false;
                }
                return true;
            }

            static void FlagsIn(const json &c, std::vector<std::pair<std::string, std::string>> &out)
            {
                if (c.contains("flag")) out.emplace_back(c["flag"].get<std::string>(), c["value"].get<std::string>());
                for (const char *k : {"all", "any"})
                    if (c.contains(k))
                        for (const json &x : c[k]) FlagsIn(x, out);
            }

            std::vector<std::string> OptionNames(std::size_t s) const
            {
                std::vector<std::string> names;
                for (const json &g : Steps()[s]["groups"])
                    for (const json &o : g["options"]) names.push_back(Quote(o["name"].get<std::string>()));
                return names;
            }

            void CheckConditions()
            {
                if (m_p["module"].contains("dependencies"))
                    if (auto r = Never(m_p["module"]["dependencies"]))
                        Add(Severity::Error, "FOMOD102", "/module/dependencies", "the mod's requirements",
                            "The mod can never be installed: its requirements can never hold (" + *r + ").");
                const json &steps = Steps();
                for (std::size_t s = 0; s < steps.size(); ++s)
                {
                    const std::string at = "/steps/" + std::to_string(s);
                    if (steps[s].contains("visible"))
                    {
                        if (auto r = Never(steps[s]["visible"]))
                            Add(Severity::Warning, "FOMOD102", at + "/visible", StepLabel(s),
                                "The page is never shown: its \"visible\" condition can never hold (" + *r + "). So these options never install: " +
                                    List(OptionNames(s)) + ".");
                        else if (DetectionOnly(steps[s]["visible"]))
                            Add(Severity::Warning, "FOMOD121", at + "/visible", StepLabel(s),
                                "The page is hidden unless plugins or versions are detected. Detection fails when a plugin is "
                                "installed but disabled, or the manager can't read the game version, and then the user can't "
                                "choose these options at all. Show the page and pre-select with \"Recommended\" patterns instead.");
                    }
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                        for (std::size_t o = 0; o < steps[s]["groups"][g]["options"].size(); ++o)
                        {
                            const json &type = steps[s]["groups"][g]["options"][o].contains("type") ? steps[s]["groups"][g]["options"][o]["type"]
                                                                                                     : json("Optional");
                            if (!type.is_object()) continue;
                            const std::string oat = at + "/groups/" + std::to_string(g) + "/options/" + std::to_string(o) + "/type";
                            std::vector<std::string> seen;
                            for (std::size_t i = 0; i < type["patterns"].size(); ++i)
                            {
                                const json &pat = type["patterns"][i];
                                const std::string pat_at = oat + "/patterns/" + std::to_string(i);
                                if (auto r = Never(pat["when"]))
                                    Add(Severity::Warning, "FOMOD102", pat_at + "/when", OptionLabel(s, g, o),
                                        "This type rule can never hold (" + *r + "), so it never makes the option " +
                                            pat["type"].get<std::string>() + ".");
                                const std::string text = pat["when"].dump();
                                if (std::find(seen.begin(), seen.end(), text) != seen.end())
                                    Add(Severity::Warning, "FOMOD119", pat_at, OptionLabel(s, g, o),
                                        "This type rule has the same condition as an earlier one, which always matches first, so it never applies.");
                                seen.push_back(text);
                                // a rule that gives the default still matters when it keeps a later one from applying
                                bool shields = false;
                                for (std::size_t j = i + 1; j < type["patterns"].size(); ++j)
                                    shields = shields || type["patterns"][j]["type"] != pat["type"];
                                if (pat["type"] == type["default"] && !shields)
                                    Add(Severity::Info, "FOMOD119", pat_at, OptionLabel(s, g, o),
                                        "This type rule gives the same type as the default (" + pat["type"].get<std::string>() + "), so it changes nothing.");
                            }
                        }
                }
                if (m_p.contains("conditionalFiles"))
                    for (std::size_t c = 0; c < m_p["conditionalFiles"].size(); ++c)
                        if (auto r = Never(m_p["conditionalFiles"][c]["when"]))
                        {
                            std::vector<std::string> dests;
                            for (const Unit &u : m_units)
                                if (u.where == "/conditionalFiles/" + std::to_string(c))
                                    for (const Mapping &m : u.maps) dests.push_back(m.dest);
                            Add(Severity::Warning, "FOMOD102", "/conditionalFiles/" + std::to_string(c) + "/when",
                                "conditional files #" + std::to_string(c + 1),
                                "These files never install: their condition can never hold (" + *r + ")" + (dests.empty() ? std::string(".") : ": " + List(dests, 4) + "."));
                        }
                // plugin names no plugin can have
                std::function<void(const json &, const std::string &, const std::string &)> names = [&](const json &c, const std::string &at,
                                                                                                      const std::string &ctx) {
                    if (c.contains("plugin"))
                        if (auto r = BadPluginName(c["plugin"].get<std::string>()))
                            Add(Severity::Warning, "FOMOD128", at, ctx,
                                "Tests plugin " + Quote(c["plugin"].get<std::string>()) + ", which " + *r + ": it is never detected.");
                    for (const char *k : {"all", "any"})
                        if (c.contains(k))
                            for (std::size_t i = 0; i < c[k].size(); ++i) names(c[k][i], at + "/" + k + "/" + std::to_string(i), ctx);
                };
                ForEachCondition(names);
                // conditions on plugins this mod installs itself
                std::map<std::string, std::string> ownPlugins;
                for (const Unit &u : m_units)
                    for (const Mapping &m : u.maps)
                        if (kPluginExts.count(Ext(m.dest)) && DirOf(m.destKey).empty()) ownPlugins[m.destKey] = FileName(m.dest);
                std::function<void(const json &, const std::string &, const std::string &)> own = [&](const json &c, const std::string &at,
                                                                                                    const std::string &ctx) {
                    if (c.contains("plugin") && ownPlugins.count(Lower(c["plugin"].get<std::string>())))
                        Add(Severity::Warning, "FOMOD120", at, ctx,
                            "Tests " + Quote(c["plugin"].get<std::string>()) +
                                ", which this mod installs itself: during a first install it isn't there yet, so the test fails.");
                    for (const char *k : {"all", "any"})
                        if (c.contains(k))
                            for (std::size_t i = 0; i < c[k].size(); ++i) own(c[k][i], at + "/" + k + "/" + std::to_string(i), ctx);
                };
                ForEachCondition(own, false);
            }

            using ConditionVisitor = std::function<void(const json &condition, const std::string &where, const std::string &context)>;

            // Every condition in the project: the mod's requirements, pages, type rules and (with
            // `installs`) conditional files.
            void ForEachCondition(const ConditionVisitor &visit, bool installs = true) const
            {
                const json &steps = Steps();
                if (m_p["module"].contains("dependencies")) visit(m_p["module"]["dependencies"], "/module/dependencies", "the mod's requirements");
                for (std::size_t s = 0; s < steps.size(); ++s)
                {
                    if (steps[s].contains("visible")) visit(steps[s]["visible"], "/steps/" + std::to_string(s) + "/visible", StepLabel(s));
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                        for (std::size_t o = 0; o < steps[s]["groups"][g]["options"].size(); ++o)
                        {
                            const json &opt = steps[s]["groups"][g]["options"][o];
                            if (opt.contains("type") && opt["type"].is_object())
                                for (std::size_t i = 0; i < opt["type"]["patterns"].size(); ++i)
                                    visit(opt["type"]["patterns"][i]["when"],
                                          "/steps/" + std::to_string(s) + "/groups/" + std::to_string(g) + "/options/" + std::to_string(o) +
                                              "/type/patterns/" + std::to_string(i) + "/when",
                                          OptionLabel(s, g, o));
                        }
                }
                if (installs && m_p.contains("conditionalFiles"))
                    for (std::size_t c = 0; c < m_p["conditionalFiles"].size(); ++c)
                        visit(m_p["conditionalFiles"][c]["when"], "/conditionalFiles/" + std::to_string(c) + "/when",
                              "conditional files #" + std::to_string(c + 1));
            }

            // Why no plugin can have this name, or nothing when one can. Names with another
            // extension (a .dll or .bsa) are left alone: some mod managers look for any file.
            static std::optional<std::string> BadPluginName(const std::string &name)
            {
                const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
                if (name.empty() || space(name.front()) || space(name.back())) return "starts or ends with a space";
                const std::string ext = Ext(Slashes(name));
                if (kPluginExts.count(ext))
                {
                    const std::string stem = name.substr(0, name.size() - 4);
                    if (kPluginExts.count(Ext(Slashes(stem)))) return "has its extension twice";
                    return std::nullopt;
                }
                if (ext.size() >= 2 && ext.size() <= 4 && kGameExts.count(ext)) return std::nullopt;
                return "has no .esp, .esm or .esl extension";
            }

            // A page or a rule that tests a flag only later pages set.
            void CheckFlagOrder()
            {
                const json &steps = Steps();
                const auto lateOnly = [&](const std::string &name, const std::string &value, int pos, bool samePageCounts) {
                    const auto it = m_flagSets.find(name);
                    if (it == m_flagSets.end() || value.empty()) return false;
                    const auto v = it->second.find(value);
                    if (v == it->second.end()) return false;
                    for (int setter : v->second)
                        if (setter < pos || (samePageCounts && setter == pos)) return false;
                    return true;
                };
                for (std::size_t s = 0; s < steps.size(); ++s)
                {
                    const int pos = m_stepPos[s];
                    if (steps[s].contains("visible"))
                    {
                        std::vector<std::pair<std::string, std::string>> flags;
                        FlagsIn(steps[s]["visible"], flags);
                        for (const auto &[name, value] : flags)
                            if (lateOnly(name, value, pos, false))
                                Add(Severity::Warning, "FOMOD104", "/steps/" + std::to_string(s) + "/visible", StepLabel(s),
                                    "Its \"visible\" condition tests flag " + Quote(name) + " = " + Quote(value) +
                                        ", which only this page or later pages set: when this page is reached the flag can't have that value yet.");
                    }
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                        for (std::size_t o = 0; o < steps[s]["groups"][g]["options"].size(); ++o)
                        {
                            const json &opt = steps[s]["groups"][g]["options"][o];
                            if (!opt.contains("type") || !opt["type"].is_object()) continue;
                            for (std::size_t i = 0; i < opt["type"]["patterns"].size(); ++i)
                            {
                                std::vector<std::pair<std::string, std::string>> flags;
                                FlagsIn(opt["type"]["patterns"][i]["when"], flags);
                                for (const auto &[name, value] : flags)
                                    if (lateOnly(name, value, pos, true))
                                        Add(Severity::Warning, "FOMOD104",
                                            "/steps/" + std::to_string(s) + "/groups/" + std::to_string(g) + "/options/" + std::to_string(o) +
                                                "/type/patterns/" + std::to_string(i) + "/when",
                                            OptionLabel(s, g, o),
                                            "A type rule tests flag " + Quote(name) + " = " + Quote(value) +
                                                ", which only later pages set: when this option is shown the flag can't have that value yet.");
                            }
                        }
                }
            }

            // ---- options and groups ------------------------------------------------------------------
            static bool LooksLikeNone(const std::string &name)
            {
                const std::string n = Lower(name);
                if (std::none_of(n.begin(), n.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80; }))
                    return true; // "-------": a separator
                for (const char *w : {"none", "no ", "nothing", "skip", "vanilla", "default", "disable", "don't", "do not", "without", "i don't", "i do not", "neither"})
                    if (StartsWith(n, w) || n == std::string(w)) return true;
                return false;
            }

            // Does exactly one option of the group do nothing, next to others that do something?
            static bool OnlyNoChange(const json &group, const std::set<std::string> &testedFlags)
            {
                std::size_t idle = 0;
                for (const json &o : group["options"])
                {
                    bool acts = o.contains("files") && !o["files"].empty();
                    if (o.contains("flags"))
                        for (const json &f : o["flags"]) acts = acts || testedFlags.count(f["name"].get<std::string>());
                    idle += !acts;
                }
                return idle == 1 && group["options"].size() > 1;
            }

            // A notice or a changelog: nothing in the group installs or sets anything, and there is
            // something to read. (An option without files or text is more likely unfinished.)
            static bool OnlyInforms(const json &group)
            {
                for (const json &o : group["options"])
                {
                    if ((o.contains("files") && !o["files"].empty()) || (o.contains("flags") && !o["flags"].empty())) return false;
                    const bool text = o.contains("description") && o["description"].get<std::string>().find_first_not_of(" \t\r\n") != std::string::npos;
                    if (!text && !o.contains("image")) return false;
                }
                return true;
            }

            bool NeverChosen(const json &type) const
            {
                if (type.is_string()) return type == "NotUsable";
                if (type["default"] != "NotUsable") return false;
                for (const json &pat : type["patterns"])
                    if (pat["type"] != "NotUsable" && !Never(pat["when"])) return false;
                return true;
            }

            void CheckOptions()
            {
                std::set<std::string> testedFlags;
                std::function<void(const json &)> collect = [&](const json &c) {
                    if (c.contains("flag")) testedFlags.insert(c["flag"].get<std::string>());
                    for (const char *k : {"all", "any"})
                        if (c.contains(k))
                            for (const json &x : c[k]) collect(x);
                };
                if (m_p["module"].contains("dependencies")) collect(m_p["module"]["dependencies"]);
                for (const json &s : Steps())
                {
                    if (s.contains("visible")) collect(s["visible"]);
                    for (const json &g : s["groups"])
                        for (const json &o : g["options"])
                            if (o.contains("type") && o["type"].is_object())
                                for (const json &pat : o["type"]["patterns"]) collect(pat["when"]);
                }
                if (m_p.contains("conditionalFiles"))
                    for (const json &c : m_p["conditionalFiles"]) collect(c["when"]);

                for (const Unit &u : m_units)
                {
                    if (u.kind != Unit::Kind::Option) continue;
                    const json &o = Steps()[u.step]["groups"][u.group]["options"][u.option];
                    const json type = o.contains("type") ? o["type"] : json("Optional");
                    const bool hasFiles = o.contains("files") && !o["files"].empty();
                    bool usefulFlag = false, anyFlag = false;
                    if (o.contains("flags"))
                        for (const json &f : o["flags"])
                        {
                            anyFlag = true;
                            usefulFlag = usefulFlag || testedFlags.count(f["name"].get<std::string>());
                        }
                    if (!hasFiles && !usefulFlag)
                    {
                        const bool radio = u.groupType == "SelectExactlyOne" || u.groupType == "SelectAtMostOne";
                        const std::string why = anyFlag ? "It installs no files and its flags are never tested" : "It installs no files and sets no flags";
                        if (LooksLikeNone(o["name"].get<std::string>()))
                            Add(Severity::Info, "FOMOD106", u.where, u.label, why + "; fine if it's the \"none of these\" choice.");
                        else if (radio && OnlyNoChange(Steps()[u.step]["groups"][u.group], testedFlags))
                            Add(Severity::Info, "FOMOD106", u.where, u.label, why + "; fine if it's the choice that leaves things as they are.");
                        else if (!anyFlag && OnlyInforms(Steps()[u.step]["groups"][u.group]))
                            Add(Severity::Info, "FOMOD106", u.where, u.label, why + "; fine if the group is only there to be read.");
                        else
                            Add(Severity::Warning, "FOMOD106", u.where, u.label, why + ", so choosing it does nothing.");
                    }
                    else if (hasFiles && u.maps.empty())
                        Add(Severity::Warning, "FOMOD106", u.where, u.label,
                            "It installs nothing: see the findings on its files (FOMOD020-FOMOD022, FOMOD129).");
                    bool blockedWhenDetected = false;
                    if (type.is_object())
                        for (const json &pat : type["patterns"])
                            blockedWhenDetected = blockedWhenDetected || (pat["type"] == "NotUsable" && DetectionOnly(pat["when"]));
                    if (NeverChosen(type))
                        Add(!hasFiles && !anyFlag && OnlyInforms(Steps()[u.step]["groups"][u.group]) ? Severity::Info : Severity::Warning, "FOMOD107", u.where, u.label, "It is always NotUsable, so it can never be chosen and never installs.");
                    else if (blockedWhenDetected && type["default"] != "NotUsable")
                        Add(Severity::Warning, "FOMOD121", P(u.where, "type"), u.label,
                            "A type rule makes it NotUsable when plugins or versions are detected. If detection is wrong (a disabled "
                            "plugin, a misread game version) the user can't choose it. Use \"Optional\" in that rule: the option is "
                            "then only deselected, and the user can still choose it.");
                    else if (type.is_object() && type["default"] == "NotUsable")
                    {
                        bool detection = !type["patterns"].empty();
                        for (const json &pat : type["patterns"]) detection = detection && DetectionOnly(pat["when"]);
                        if (detection)
                            Add(Severity::Warning, "FOMOD121", P(u.where, "type"), u.label,
                                "It is blocked (NotUsable) unless plugins or versions are detected. Detection fails when a plugin "
                                "is installed but disabled, or the manager can't read the game version, and then the user can't "
                                "choose it. Use \"default\": \"Optional\" with a \"Recommended\" pattern: it's pre-selected when "
                                "detected and still choosable when not.");
                    }
                }
            }

            void CheckGroups()
            {
                const json &steps = Steps();
                for (std::size_t s = 0; s < steps.size(); ++s)
                {
                    bool choice = false;
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                    {
                        const json &group = steps[s]["groups"][g];
                        const std::string type = group["type"].get<std::string>();
                        const std::string at = "/steps/" + std::to_string(s) + "/groups/" + std::to_string(g);
                        int recommended = 0, blockable = 0;
                        bool allRequired = true;
                        for (const json &o : group["options"])
                        {
                            const json t = o.contains("type") ? o["type"] : json("Optional");
                            if (t == "Recommended") ++recommended;
                            if (t != "Required") allRequired = false;
                            if (t == "NotUsable" || (t.is_object() && t["default"] == "NotUsable")) ++blockable;
                        }
                        if (type != "SelectAll" && !allRequired) choice = true;
                        if ((type == "SelectExactlyOne" || type == "SelectAtMostOne") && recommended > 1)
                            Add(Severity::Warning, "FOMOD117", at, GroupLabel(s, g),
                                std::to_string(recommended) + " options are Recommended, but only one can be chosen in a " + type +
                                    " group: the installer pre-selects the first.");
                        if ((type == "SelectExactlyOne" || type == "SelectAtLeastOne") && blockable == static_cast<int>(group["options"].size()))
                            Add(Severity::Warning, "FOMOD117", at, GroupLabel(s, g),
                                "Every option can be NotUsable, but a " + type +
                                    " group needs one chosen: when nothing is detected the user can't continue.");
                        if (type == "SelectExactlyOne" && group["options"].size() == 1)
                            Add(Severity::Info, "FOMOD118", at, GroupLabel(s, g), "A SelectExactlyOne group with a single option offers no choice.");
                    }
                    if (!choice)
                        Add(Severity::Info, "FOMOD118", "/steps/" + std::to_string(s), StepLabel(s),
                            "The page offers no choice (every option is fixed); its files could go in \"requiredFiles\" instead.");
                }
            }

            // ---- files written twice --------------------------------------------------------------------
            // Can a flag have value `a` when the page at `posA` is shown and value `b` when the one at
            // `posB` is (the last position is the end of the installer)?
            bool FlagCanChange(const std::string &name, const std::string &a, int posA, const std::string &b, int posB) const
            {
                const int first = std::min(posA, posB), last = std::max(posA, posB);
                const std::string &later = posA <= posB ? b : a;
                const auto it = m_flagSets.find(name);
                if (it == m_flagSets.end()) return false;
                const auto v = it->second.find(later);
                if (v == it->second.end()) return false;
                for (int setter : v->second)
                    if (setter >= first && setter < last) return true;
                return false;
            }

            // Can both units install in one run of the installer?
            bool Together(const Unit &a, const Unit &b) const
            {
                if (&a == &b) return true;
                if (a.kind == Unit::Kind::Option && b.kind == Unit::Kind::Option && a.step == b.step && a.group == b.group &&
                    (a.groupType == "SelectExactlyOne" || a.groupType == "SelectAtMostOne"))
                    return false;
                for (const json *x : a.facts)
                    for (const json *y : b.facts)
                    {
                        if (x->contains("plugin") && y->contains("plugin") && (*x)["state"] != (*y)["state"] &&
                            Lower((*x)["plugin"].get<std::string>()) == Lower((*y)["plugin"].get<std::string>()))
                            return false;
                        if (x->contains("flag") && y->contains("flag") && (*x)["flag"] == (*y)["flag"] && (*x)["value"] != (*y)["value"] &&
                            !FlagCanChange((*x)["flag"].get<std::string>(), (*x)["value"].get<std::string>(), a.pos,
                                           (*y)["value"].get<std::string>(), b.pos))
                            return false;
                    }
                return true;
            }

            std::string Both(const std::vector<std::size_t> &units) const
            {
                if (units.size() == 1) return Cap(m_units[units[0]].label) + " installs";
                if (units.size() == 2) return Cap(m_units[units[0]].label) + " and " + m_units[units[1]].label + " both install";
                std::vector<std::string> labels;
                for (std::size_t u : units) labels.push_back(m_units[u].label);
                return Cap(List(labels, 4)) + " can install";
            }

            void CheckConflicts()
            {
                struct Writer
                {
                    std::size_t unit, map;
                };
                std::map<std::string, std::vector<Writer>> byDest;
                for (std::size_t u = 0; u < m_units.size(); ++u)
                    for (std::size_t m = 0; m < m_units[u].maps.size(); ++m) byDest[m_units[u].maps[m].destKey].push_back({u, m});
                const auto mapOf = [&](const Writer &w) -> const Mapping & { return m_units[w.unit].maps[w.map]; };
                const auto sizeOf = [&](const Mapping &m) { return m_files[m_byKey.at(Key(m.source))].size; };

                struct Clash
                {
                    Writer a, b;
                };
                std::map<std::string, std::vector<Clash>> clashes; // destKey -> writers that can meet there
                std::set<std::string> compare;                     // different files of one size: the same contents?
                for (const auto &[dest, writers] : byDest)
                    for (std::size_t i = 0; i < writers.size(); ++i)
                        for (std::size_t j = i + 1; j < writers.size(); ++j)
                        {
                            if (!Together(m_units[writers[i].unit], m_units[writers[j].unit])) continue;
                            const Mapping &a = mapOf(writers[i]), &b = mapOf(writers[j]);
                            const bool same = Key(a.source) == Key(b.source);
                            if (!same && a.priority != b.priority) continue;
                            if (!same && sizeOf(a) == sizeOf(b)) compare.insert({a.source, b.source});
                            clashes[dest].push_back({writers[i], writers[j]});
                        }
                std::map<std::string, std::string> hashes;
                if (m_hasher && !compare.empty()) hashes = m_hasher(std::vector<std::string>(compare.begin(), compare.end()));
                const auto identical = [&](const Mapping &a, const Mapping &b) {
                    if (Key(a.source) == Key(b.source)) return true;
                    if (sizeOf(a) != sizeOf(b)) return false;
                    const auto x = hashes.find(a.source), y = hashes.find(b.source);
                    return x != hashes.end() && y != hashes.end() && x->second == y->second;
                };

                // one finding per set of units that meet, however many files and pairs it has
                std::map<std::vector<std::size_t>, std::vector<std::string>> overwrites, duplicates;
                for (const auto &[dest, list] : clashes)
                {
                    std::set<std::size_t> differ, agree;
                    for (const Clash &c : list)
                    {
                        auto &set = identical(mapOf(c.a), mapOf(c.b)) ? agree : differ;
                        set.insert({c.a.unit, c.b.unit});
                    }
                    const std::string shown = mapOf(list.front().a).dest;
                    if (!differ.empty()) overwrites[{differ.begin(), differ.end()}].push_back(shown);
                    if (!agree.empty()) duplicates[{agree.begin(), agree.end()}].push_back(shown);
                }
                for (const auto &[units, dests] : overwrites)
                    Add(Severity::Warning, "FOMOD105", m_units[units.back()].where, "",
                        Both(units) + " " + std::to_string(dests.size()) + " file(s) to the same place with the same priority (" + List(dests, 3) +
                            "): which one ends up installed depends only on how their source paths sort. If one is meant to "
                            "replace the other, give it a higher \"priority\"; if they're alternatives, put them in one "
                            "SelectExactlyOne group.");
                for (const auto &[units, dests] : duplicates)
                    Add(Severity::Info, "FOMOD124", m_units[units.back()].where, "",
                        Both(units) + " the same " + std::to_string(dests.size()) + " file(s) to the same place (" + List(dests, 3) + ").");
            }

            // ---- where files go --------------------------------------------------------------------------
            // The folder a file of this type belongs in, or "" when it's in the right place.
            static std::string RightFolder(const std::string &destKey)
            {
                const std::string ext = Ext(destKey), dir = DirOf(destKey);
                const auto under = [&](std::initializer_list<const char *> roots) {
                    for (const char *r : roots)
                        if (StartsWith(destKey, std::string(r) + "/")) return true;
                    return false;
                };
                if (kPluginExts.count(ext) || kArchiveExts.count(ext))
                    return dir.empty() ? "" : "the Data folder itself (plugins and archives load only from there)";
                // what other tools keep in their own folders is theirs (BodySlide's shape data is .nif files)
                static const std::set<std::string> kToolFolders{"calientetools", "tools", "skse", "f4se", "nvse", "nemesis_engine", "pandora_engine", "dyndolod",
                                                                "netscriptframework", "mcm", "docs", "effigy", "prismaui", "lightplacer", "pbrnifpatcher"};
                if (ext != "dll" && kToolFolders.count(destKey.substr(0, destKey.find('/')))) return "";
                if (ext == "dds") return under({"textures", "interface"}) ? "" : "textures/";
                if (ext == "nif" || ext == "kf" || ext == "hkx" || ext == "tri") return under({"meshes"}) ? "" : "meshes/";
                if (ext == "fuz" || ext == "lip") return under({"sound"}) ? "" : "sound/voice/<plugin>/<voice type>/";
                if (ext == "wav" || ext == "xwm") return under({"sound", "music"}) ? "" : "sound/ (or music/)";
                if (ext == "pex") return under({"scripts"}) ? "" : "scripts/";
                if (ext == "psc") return under({"source/scripts", "scripts/source"}) ? "" : "source/scripts/";
                if (ext == "dll") return under({"skse/plugins", "f4se/plugins", "nvse/plugins", "fose/plugins", "obse/plugins"}) ? "" : "SKSE/Plugins/";
                if (ext == "swf") return under({"interface"}) ? "" : "interface/";
                if (ext == "seq") return under({"seq"}) ? "" : "seq/";
                if (ext == "strings" || ext == "dlstrings" || ext == "ilstrings") return under({"strings"}) ? "" : "strings/";
                return "";
            }

            void CheckPaths()
            {
                static const std::set<std::string> kReserved{"con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7",
                                                             "com8", "com9", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
                std::map<std::string, std::vector<std::string>> wrong; // unit where -> messages
                std::set<std::string> reportedItems;
                // lower dir -> spelling -> (count, first unit)
                std::map<std::string, std::map<std::string, std::pair<int, const Unit *>>> spellings;
                for (const Unit &u : m_units)
                {
                    std::map<std::string, std::vector<std::string>> misplaced; // right folder -> files
                    std::vector<std::string> empty, dataPrefix, legacy;
                    std::string misplacedWhere;
                    for (const Mapping &m : u.maps)
                    {
                        // characters and names Windows can't store
                        if (!reportedItems.count(m.item))
                        {
                            std::string problem;
                            std::string seg;
                            const std::string d = m.dest + "/";
                            for (char c : d)
                            {
                                if (c != '/')
                                {
                                    seg += c;
                                    if (std::string("<>:\"|?*").find(c) != std::string::npos || static_cast<unsigned char>(c) < 0x20)
                                        problem = "has a character Windows doesn't allow in file names (" + std::string(1, c) + ")";
                                    continue;
                                }
                                if (!seg.empty() && (seg.back() == ' ' || seg.back() == '.') && seg != "." && seg != "..")
                                    problem = "has a name ending in a space or a dot (" + Quote(seg) + "), which Windows drops";
                                const std::string base = Lower(seg.substr(0, seg.find('.')));
                                if (kReserved.count(base)) problem = "uses " + Quote(seg) + ", a name Windows reserves";
                                seg.clear();
                            }
                            if (!problem.empty())
                            {
                                reportedItems.insert(m.item);
                                Add(Severity::Error, "FOMOD110", m.item, u.label, "It installs to " + Quote(m.dest) + ", which " + problem + ".");
                            }
                            else if (m.dest.size() > 200)
                            {
                                reportedItems.insert(m.item);
                                Add(Severity::Warning, "FOMOD111", m.item, u.label,
                                    "It installs to a path of " + std::to_string(m.dest.size()) + " characters (" + Quote(m.dest.substr(0, 60) + "...") +
                                        "): with the game's own folder in front it can pass Windows' 260-character limit.");
                            }
                        }
                        if (StartsWith(m.destKey, "data/"))
                            dataPrefix.push_back(m.dest);
                        else if (const std::string right = RightFolder(m.destKey); !right.empty())
                        {
                            misplaced[right].push_back(m.dest);
                            if (misplacedWhere.empty()) misplacedWhere = m.item;
                        }
                        else if (Ext(m.destKey) == "psc" && StartsWith(m.destKey, "scripts/source/"))
                            legacy.push_back(m.dest);
                        if (StartsWith(m.destKey, "sound/voice/") && !Junk(m.destKey))
                        {
                            const std::string rest = m.destKey.substr(12);
                            const std::string pluginDir = rest.substr(0, rest.find('/'));
                            if (!kPluginExts.count(Ext(pluginDir)) || rest.find('/') == std::string::npos)
                            {
                                misplaced["sound/voice/<plugin file name>/<voice type>/"].push_back(m.dest);
                                if (misplacedWhere.empty()) misplacedWhere = m.item;
                            }
                        }
                        const auto it = m_byKey.find(Lower(Slashes(m.source)));
                        if (it != m_byKey.end() && m_files[it->second].size == 0) empty.push_back(m.source);
                        // folder spellings
                        std::string dir = DirOf(m.dest);
                        while (!dir.empty())
                        {
                            auto &s = spellings[Lower(dir)][dir];
                            if (!s.second) s.second = &u;
                            ++s.first;
                            dir = DirOf(dir);
                        }
                    }
                    if (!dataPrefix.empty())
                        Add(Severity::Warning, "FOMOD113", u.where, u.label,
                            "It installs into a \"Data\" folder inside Data (" + List(dataPrefix, 3) +
                                "): destinations are already relative to Data, so leave \"Data/\" out.");
                    if (!misplaced.empty())
                    {
                        std::string text;
                        for (const auto &[right, files] : misplaced)
                            text += (text.empty() ? "" : "; ") + List(files, 3) + " (" + Files(files.size()) + ") belong in " + right;
                        Add(Severity::Warning, "FOMOD112", misplacedWhere, u.label,
                            "It installs files where the game won't look for them: " + text +
                                ". Check the item's \"destination\": a folder's contents go into its destination.");
                    }
                    if (!legacy.empty())
                        Add(Severity::Info, "FOMOD112", u.where, u.label,
                            "It installs script sources to scripts/source/, the Oldrim place; Skyrim SE uses source/scripts/ (" + List(legacy, 3) + ").");
                    if (!empty.empty())
                        Add(Severity::Warning, "FOMOD114", u.where, u.label, "It installs empty files (0 bytes): " + List(empty, 5) + ".");
                }
                for (const auto &[key, set] : spellings)
                {
                    if (set.size() < 2) continue;
                    // report the shortest differing folder only
                    const std::string parent = DirOf(key);
                    if (!parent.empty() && spellings[parent].size() > 1) continue;
                    std::vector<std::string> v;
                    const Unit *rarest = nullptr;
                    int fewest = 0;
                    for (const auto &[spelling, use] : set)
                    {
                        v.push_back(Quote(spelling) + " (" + use.second->label + ")");
                        if (!rarest || use.first < fewest) rarest = use.second, fewest = use.first;
                    }
                    Add(Severity::Warning, "FOMOD116", rarest->where, "",
                        "The same folder is written with different capitals: " + List(v) +
                            ". Windows treats them as one, but on Linux and Steam Deck they become separate folders.");
                }
            }

            // ---- BSAs and their plugins ------------------------------------------------------------------
            // Is this option's group one where the user must choose, and every choice is one of `units`?
            bool EveryChoiceInstalls(const std::vector<std::size_t> &units, std::size_t option) const
            {
                const Unit &o = m_units[option];
                if (o.kind != Unit::Kind::Option || (o.groupType != "SelectExactlyOne" && o.groupType != "SelectAtLeastOne") || !o.facts.empty()) return false;
                std::set<int> choices;
                for (std::size_t u : units)
                    if (m_units[u].kind == Unit::Kind::Option && m_units[u].step == o.step && m_units[u].group == o.group) choices.insert(m_units[u].option);
                return choices.size() == Steps()[o.step]["groups"][o.group]["options"].size();
            }

            void CheckBsas()
            {
                std::map<std::string, std::vector<std::size_t>> plugins; // base name -> units installing it
                for (std::size_t u = 0; u < m_units.size(); ++u)
                    for (const Mapping &m : m_units[u].maps)
                        if (kPluginExts.count(Ext(m.destKey)) && DirOf(m.destKey).empty())
                        {
                            const std::string name = FileName(m.destKey);
                            plugins[name.substr(0, name.size() - 4)].push_back(u); // lower case
                        }
                for (std::size_t u = 0; u < m_units.size(); ++u)
                    for (const Mapping &m : m_units[u].maps)
                    {
                        const std::string ext = Ext(m.destKey);
                        if (!kArchiveExts.count(ext) || !DirOf(m.destKey).empty()) continue;
                        std::string base = FileName(m.dest);
                        base = base.substr(0, base.size() - 4);
                        std::vector<std::string> owners{base};
                        const auto dash = base.rfind(" - ");
                        if (dash != std::string::npos) owners.push_back(base.substr(0, dash));
                        bool installed = false, together = false;
                        for (const auto &owner : owners)
                        {
                            const auto it = plugins.find(Lower(owner));
                            if (it == plugins.end()) continue;
                            installed = true;
                            for (std::size_t pu : it->second)
                                together = together || pu == u || m_units[pu].kind == Unit::Kind::Required || EveryChoiceInstalls(it->second, pu);
                        }
                        const std::string expected = owners.back() + ".esp/.esm/.esl";
                        if (!installed)
                            Add(Severity::Warning, "FOMOD115", m.item, m_units[u].label,
                                "It installs " + Quote(FileName(m.dest)) + ", but no plugin named " + Quote(expected) +
                                    ": the game loads an archive only with a plugin of the same name (\"" + owners.back() +
                                    " - Textures\" counts too).");
                        else if (!together)
                            Add(Severity::Warning, "FOMOD115", m.item, m_units[u].label,
                                "It installs " + Quote(FileName(m.dest)) + ", but its plugin " + Quote(expected) +
                                    " is installed by a different option: make sure they're always installed together.");
                    }
            }

            // ---- files nothing installs ------------------------------------------------------------------
            std::set<std::string> ReferencedImages() const
            {
                std::set<std::string> out;
                if (m_p["module"].contains("image") && m_p["module"]["image"].contains("path"))
                    out.insert(Key(m_p["module"]["image"]["path"].get<std::string>()));
                for (const json &s : Steps())
                    for (const json &g : s["groups"])
                        for (const json &o : g["options"])
                            if (o.contains("image")) out.insert(Key(o["image"].get<std::string>()));
                return out;
            }

            static bool Junk(const std::string &key)
            {
                const std::string name = FileName(key);
                if (name == "meta.ini") return true; // Mod Organizer's notes about a mod
                if (name == "thumbs.db" || name == "desktop.ini" || name == ".ds_store" || StartsWith(name, "._")) return true;
                for (const char *e : {"bak", "tmp", "orig", "old"})
                    if (Ext(key) == e) return true;
                for (const char *d : {".git/", ".svn/", "__macosx/"})
                    if (StartsWith(key, d) || key.find(std::string("/") + d) != std::string::npos) return true;
                return false;
            }

            void CheckOrphans()
            {
                std::set<std::string> used = ReferencedImages();
                for (const Unit &u : m_units)
                    for (const Mapping &m : u.maps) used.insert(Key(m.source));
                std::vector<std::string> orphans;
                std::vector<std::string> junkInstalled, junkPacked;
                std::vector<std::string> beside; // unused texts and pictures in fomod/: normal, unless game files are with them
                for (const ModFile &f : m_files)
                {
                    const std::string key = Key(f.path);
                    if (Junk(key)) (used.count(key) ? junkInstalled : junkPacked).push_back(f.path);
                    if (used.count(key) || Junk(key)) continue;
                    (IsInstallerFile(key) ? beside : orphans).push_back(Slashes(f.path));
                }
                if (!junkInstalled.empty())
                    Add(Severity::Warning, "FOMOD122", "", "", "The mod installs system or backup files: " + List(junkInstalled, 5) + ".");
                if (!junkPacked.empty())
                    Add(Severity::Info, "FOMOD122", "", "", "The mod holds system or backup files (not installed): " + List(junkPacked, 5) + ".");
                if (orphans.empty()) return;
                // folders whose files are all unused are reported as one entry
                std::map<std::string, std::pair<int, int>> dirs; // dir -> (files, orphans)
                for (const ModFile &f : m_files)
                {
                    std::string d = DirOf(Slashes(f.path));
                    while (!d.empty())
                    {
                        ++dirs[Lower(d)].first;
                        d = DirOf(d);
                    }
                }
                for (const auto *list : {&orphans, &beside})
                    for (const std::string &o : *list)
                    {
                        std::string d = DirOf(o);
                        while (!d.empty())
                        {
                            ++dirs[Lower(d)].second;
                            d = DirOf(d);
                        }
                    }
                // one entry per unused file, or per highest folder whose files are all unused
                std::map<std::string, std::pair<std::string, bool>> entries; // key -> (shown as, holds game files)
                for (const std::string &o : orphans)
                {
                    std::string top, d = DirOf(o);
                    while (!d.empty())
                    {
                        const auto &c = dirs[Lower(d)];
                        if (c.first == c.second && Lower(d) != "fomod") top = d; // fomod/ itself can't be deleted
                        d = DirOf(d);
                    }
                    auto &e = entries[Lower(top.empty() ? o : top)];
                    e.first = top.empty() ? o : top + "/ (" + Files(dirs[Lower(top)].first) + ")";
                    e.second = e.second || IsGameFile(o);
                }
                std::vector<std::string> game, docs;
                for (const auto &[key, e] : entries) (e.second ? game : docs).push_back(e.first);
                if (!game.empty())
                    Add(Severity::Warning, "FOMOD101", "", "",
                        "No option or rule installs these game files: " + List(game, 8) + ". Add them to an option, or delete them from the mod.");
                if (!docs.empty())
                    Add(Severity::Info, "FOMOD101", "", "", "Not installed (fine for readmes and screenshots): " + List(docs, 8) + ".");
            }

            void CheckImages()
            {
                std::vector<std::pair<std::string, std::string>> images; // where, path
                if (m_p["module"].contains("image") && m_p["module"]["image"].contains("path"))
                    images.emplace_back("/module/image/path", m_p["module"]["image"]["path"].get<std::string>());
                const json &steps = Steps();
                for (std::size_t s = 0; s < steps.size(); ++s)
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                        for (std::size_t o = 0; o < steps[s]["groups"][g]["options"].size(); ++o)
                            if (steps[s]["groups"][g]["options"][o].contains("image"))
                                images.emplace_back("/steps/" + std::to_string(s) + "/groups/" + std::to_string(g) + "/options/" +
                                                        std::to_string(o) + "/image",
                                                    steps[s]["groups"][g]["options"][o]["image"].get<std::string>());
                for (const auto &[where, path] : images)
                {
                    if (path.empty()) continue;
                    if (!kImageExts.count(Ext(path)))
                        Add(Severity::Warning, "FOMOD123", where, "",
                            Quote(path) + " isn't a PNG, JPEG, GIF or BMP image, which is all mod managers reliably show.");
                    const auto it = m_byKey.find(Key(path));
                    if (it != m_byKey.end() && m_files[it->second].size > 5u * 1024 * 1024)
                        Add(Severity::Info, "FOMOD123", where, "",
                            Quote(path) + " is " + std::to_string(m_files[it->second].size / (1024 * 1024)) + " MB; installer images rarely need more than 1 MB.");
                }
            }

            void CheckInfo()
            {
                std::vector<std::string> missing;
                for (const char *k : {"name", "author", "version"})
                    if (!m_p.contains("info") || !m_p["info"].contains(k) || m_p["info"][k].get<std::string>().empty()) missing.push_back(k);
                if (!missing.empty())
                    Add(Severity::Info, "FOMOD127", "/info", "", "The info has no " + List(missing) + ": mod managers show these from info.xml.");
            }

            void CheckSortOrder()
            {
                const auto check = [&](const json &items, const std::string &order, const std::string &where, const std::string &ctx, const char *what) {
                    if (order == "Explicit" || items.size() < 2) return;
                    const auto idx = DisplayOrder(items, order);
                    bool same = true;
                    std::vector<std::string> names;
                    for (std::size_t i = 0; i < idx.size(); ++i)
                    {
                        same = same && idx[i] == i;
                        names.push_back(Quote(items[idx[i]]["name"].get<std::string>()));
                    }
                    if (!same)
                        Add(Severity::Info, "FOMOD126", where, ctx,
                            "The " + std::string(what) + " are sorted by name (" + order + "), so they show as " + List(names, 8) +
                                ", not in the order written. Use \"Explicit\" to keep the written order.");
                };
                const json &steps = Steps();
                check(steps, OrderOf(m_p, "stepOrder"), "/stepOrder", "", "pages");
                for (std::size_t s = 0; s < steps.size(); ++s)
                {
                    check(steps[s]["groups"], OrderOf(steps[s], "groupOrder"), "/steps/" + std::to_string(s) + "/groupOrder", StepLabel(s), "groups");
                    for (std::size_t g = 0; g < steps[s]["groups"].size(); ++g)
                        check(steps[s]["groups"][g]["options"], OrderOf(steps[s]["groups"][g], "optionOrder"),
                              "/steps/" + std::to_string(s) + "/groups/" + std::to_string(g) + "/optionOrder", GroupLabel(s, g), "options");
                }
            }
        };
    }

    bool IsGameFile(const std::string &path) { return kGameExts.count(Ext(path)) != 0; }

    bool IsInstallerFile(const std::string &path)
    {
        const std::string key = Key(path);
        return StartsWith(key, "fomod/") && (!IsGameFile(key) || key == "fomod/fomod.json");
    }

    std::vector<Finding> Analyze(const project::json &project, const std::vector<ModFile> &files, const ContentHasher &hasher)
    {
        return Analyzer(project, files, hasher).Run();
    }
}
