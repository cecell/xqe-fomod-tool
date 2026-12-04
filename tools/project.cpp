#include "project.hpp"

#include "dotnet.hpp"
#include "xmlscript.hpp"

#include <libxml/tree.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>

namespace fomod::project
{
    namespace
    {
        struct DocDeleter
        {
            void operator()(xmlDoc *d) const { xmlFreeDoc(d); }
        };
        using DocPtr = std::unique_ptr<xmlDoc, DocDeleter>;

        const char *const kOrders[] = {"Ascending", "Descending", "Explicit"};
        const char *const kGroupTypes[] = {"SelectAtLeastOne", "SelectAtMostOne", "SelectExactlyOne", "SelectAll", "SelectAny"};
        const char *const kOptionTypes[] = {"Required", "Optional", "Recommended", "NotUsable", "CouldBeUsable"};
        const char *const kPluginStates[] = {"Active", "Inactive", "Missing"};
        const char *const kPositions[] = {"Left", "Right", "RightOfImage"};

        // condition key <-> XmlScript 5.0 element
        struct VersionKey
        {
            const char *key;
            const char *element;
        };
        const VersionKey kVersionKeys[] = {{"gameVersion", "gameDependency"}, {"skseVersion", "skseDependency"},
                                           {"f4seVersion", "f4seDependency"}, {"foseVersion", "foseDependency"},
                                           {"nvseVersion", "nvseDependency"}, {"fommVersion", "fommDependency"}};

        template <std::size_t N>
        bool OneOf(const std::string &s, const char *const (&values)[N])
        {
            for (const char *v : values)
                if (s == v) return true;
            return false;
        }

        template <std::size_t N>
        std::string ListOf(const char *const (&values)[N])
        {
            std::string out;
            for (const char *v : values) out += (out.empty() ? "" : ", ") + std::string(v);
            return out;
        }

        // ---- reading XML ----------------------------------------------------------------------
        std::string NameOf(const xmlNode *n)
        {
            return reinterpret_cast<const char *>(n->name);
        }

        bool Is(const xmlNode *n, const char *name)
        {
            return n && n->type == XML_ELEMENT_NODE && xmlStrcmp(n->name, BAD_CAST name) == 0;
        }

        std::vector<const xmlNode *> Kids(const xmlNode *n)
        {
            std::vector<const xmlNode *> out;
            for (const xmlNode *c = n->children; c; c = c->next)
                if (c->type == XML_ELEMENT_NODE) out.push_back(c);
            return out;
        }

        std::optional<std::string> Attr(const xmlNode *n, const char *name)
        {
            for (const xmlAttr *a = n->properties; a; a = a->next)
                if (!a->ns && xmlStrcmp(a->name, BAD_CAST name) == 0)
                {
                    xmlChar *v = xmlNodeListGetString(n->doc, a->children, 1);
                    std::string s = v ? reinterpret_cast<const char *>(v) : "";
                    xmlFree(v);
                    return s;
                }
            return std::nullopt;
        }

        std::string Text(const xmlNode *n)
        {
            return Utf16ToUtf8(xmlscript::ElementValue(n));
        }

        std::string Trimmed(const std::string &s)
        {
            return Utf16ToUtf8(Trim(Utf8ToUtf16(s)));
        }

        class Exporter
        {
        public:
            Exporter(int version, std::vector<Note> &notes) : m_v(version), m_notes(notes) {}

            json Config(const xmlNode *root)
            {
                json module = json::object();
                json image, dependencies, requiredFiles, steps, conditional;
                std::string stepOrder = "Explicit";
                bool haveName = false;
                for (const xmlNode *c : Kids(root))
                {
                    const std::string n = NameOf(c);
                    if (n == "moduleName" && !haveName)
                    {
                        haveName = true;
                        module["name"] = Text(c);
                        if (m_v >= 30)
                        {
                            const auto position = Attr(c, "position");
                            if (position && *position != "Left")
                            {
                                if (OneOf(*position, kPositions)) module["position"] = *position;
                                else Add(c, "position \"" + *position + "\" isn't one of " + ListOf(kPositions) + "; left out");
                            }
                            const auto colour = Attr(c, "colour");
                            if (colour && Trimmed(*colour) != "000000") module["colour"] = Trimmed(*colour);
                        }
                    }
                    else if (n == "moduleImage" && m_v >= 30)
                        image = Image(c);
                    else if (n == (m_v == 10 ? "moduleDependancies" : "moduleDependencies"))
                        dependencies = m_v < 30 ? ModuleList(c) : Top(c);
                    else if (n == "requiredInstallFiles")
                        requiredFiles = Files(c);
                    else if (n == "installSteps" && m_v >= 40)
                    {
                        stepOrder = Order(c);
                        steps = json::array();
                        for (const xmlNode *s : Kids(c))
                        {
                            if (Is(s, "installStep")) steps.push_back(Step(s));
                            else Ignored(s, "installSteps");
                        }
                    }
                    else if (n == "optionalFileGroups" && m_v < 40)
                    {
                        json step = json::object();
                        step["name"] = "";
                        // 1.0 and 2.0 keep the groups in document order; 3.0 has an order attribute
                        const std::string groupOrder = m_v == 30 ? Order(c) : "Explicit";
                        if (groupOrder != "Explicit") step["groupOrder"] = groupOrder;
                        step["groups"] = Groups(c);
                        if (step["groups"].empty())
                            Add(c, "<optionalFileGroups> has no groups, so there's no step");
                        else
                        {
                            steps = json::array({step});
                            Add(c, "XmlScript " + VersionText() + " has no install steps: its groups became one step with an empty name");
                        }
                    }
                    else if (n == "conditionalFileInstalls" && m_v >= 20)
                        conditional = ConditionalFiles(c);
                    else
                        Ignored(c, "config");
                }
                if (!haveName)
                {
                    m_notes.push_back({"ModuleConfig.xml", "there's no <moduleName>; the module name was set to \"\""});
                    module["name"] = "";
                }
                if (!image.is_null()) module["image"] = image;
                if (!dependencies.is_null()) module["dependencies"] = dependencies;

                json p = json::object();
                p["module"] = module;
                if (requiredFiles.is_array() && !requiredFiles.empty()) p["requiredFiles"] = requiredFiles;
                if (steps.is_array() && !steps.empty())
                {
                    if (stepOrder != "Explicit") p["stepOrder"] = stepOrder;
                    p["steps"] = steps;
                }
                if (conditional.is_array() && !conditional.empty()) p["conditionalFiles"] = conditional;
                return p;
            }

        private:
            int m_v; // 10, 20, 30, 40, 50
            std::vector<Note> &m_notes;

            std::string VersionText() const { return std::to_string(m_v / 10) + ".0"; }

            void Add(const xmlNode *n, std::string message)
            {
                m_notes.push_back({"ModuleConfig.xml:" + std::to_string(xmlGetLineNo(n)), std::move(message)});
            }

            void Ignored(const xmlNode *n, const char *parent)
            {
                Add(n, "<" + NameOf(n) + "> isn't allowed in <" + parent + "> in XmlScript " + VersionText() + "; left out");
            }

            std::string Order(const xmlNode *n)
            {
                const auto order = Attr(n, "order");
                if (!order) return "Ascending"; // the schema default
                if (OneOf(*order, kOrders)) return *order;
                Add(n, "order \"" + *order + "\" isn't one of " + ListOf(kOrders) + "; used Ascending");
                return "Ascending";
            }

            // xs:boolean as the installer reads it (Boolean.Parse).
            bool Bool(const xmlNode *n, const char *name, const std::string &raw)
            {
                const std::string v = Trimmed(raw);
                if (v == "true") return true;
                if (v == "false") return false;
                if (v == "1" || v == "0")
                {
                    Add(n, std::string(name) + "=\"" + v + "\": the installer can't read it (only true/false), so the original fails to load; exported as " +
                               (v == "1" ? "true" : "false"));
                    return v == "1";
                }
                Add(n, std::string(name) + "=\"" + raw + "\" isn't a boolean; exported as false");
                return false;
            }

            json Image(const xmlNode *c)
            {
                json image = json::object();
                if (const auto path = Attr(c, "path")) image["path"] = *path;
                if (const auto v = Attr(c, "showImage"); v && !Bool(c, "showImage", *v)) image["showImage"] = false;
                if (const auto v = Attr(c, "showFade"); v && !Bool(c, "showFade", *v)) image["showFade"] = false;
                if (const auto v = Attr(c, "height"))
                {
                    try
                    {
                        const int h = ParseInt32(Utf8ToUtf16(*v));
                        if (h != -1) image["height"] = h;
                    }
                    catch (const std::exception &)
                    {
                        Add(c, "height \"" + *v + "\" isn't a whole number; left out");
                    }
                }
                return image;
            }

            json Files(const xmlNode *list)
            {
                json files = json::array();
                for (const xmlNode *f : Kids(list))
                {
                    const bool folder = Is(f, "folder");
                    if (!folder && !Is(f, "file"))
                    {
                        Ignored(f, NameOf(list).c_str());
                        continue;
                    }
                    json item = json::object();
                    const auto source = Attr(f, "source");
                    if (!source) Add(f, "<" + NameOf(f) + "> has no source; exported as \"\"");
                    item[folder ? "folder" : "file"] = source.value_or("");
                    if (const auto dest = Attr(f, "destination")) item["destination"] = *dest;
                    if (const auto priority = Attr(f, "priority"))
                    {
                        try
                        {
                            const int p = ParseDecimalClampedToInt32(Utf8ToUtf16(*priority));
                            if (p != 0) item["priority"] = p;
                        }
                        catch (const std::exception &)
                        {
                            Add(f, "priority \"" + *priority + "\" isn't a whole number; left out");
                        }
                    }
                    if (const auto v = Attr(f, "alwaysInstall"); v && Bool(f, "alwaysInstall", *v)) item["alwaysInstall"] = true;
                    if (const auto v = Attr(f, "installIfUsable"); v && Bool(f, "installIfUsable", *v)) item["installIfUsable"] = true;
                    files.push_back(item);
                }
                return files;
            }

            json Step(const xmlNode *s)
            {
                json step = json::object();
                const auto name = Attr(s, "name");
                if (!name) Add(s, "<installStep> has no name; exported as \"\"");
                step["name"] = name.value_or("");
                json visible, groups = json::array();
                std::string groupOrder = "Explicit";
                for (const xmlNode *c : Kids(s))
                {
                    if (Is(c, "visible")) visible = Top(c);
                    else if (Is(c, "optionalFileGroups"))
                    {
                        groupOrder = Order(c);
                        groups = Groups(c);
                    }
                    else Ignored(c, "installStep");
                }
                if (!visible.is_null()) step["visible"] = visible;
                if (groupOrder != "Explicit") step["groupOrder"] = groupOrder;
                step["groups"] = groups;
                if (groups.empty()) Add(s, "step \"" + name.value_or("") + "\" has no groups; build will ask for at least one");
                return step;
            }

            json Groups(const xmlNode *list)
            {
                json groups = json::array();
                for (const xmlNode *g : Kids(list))
                {
                    if (Is(g, "group")) groups.push_back(Group(g));
                    else Ignored(g, "optionalFileGroups");
                }
                return groups;
            }

            json Group(const xmlNode *g)
            {
                json group = json::object();
                group["name"] = Attr(g, "name").value_or("");
                const std::string type = Attr(g, "type").value_or("");
                if (!OneOf(type, kGroupTypes)) Add(g, "group type \"" + type + "\" isn't one of " + ListOf(kGroupTypes));
                group["type"] = type;
                json options = json::array();
                // 1.0 and 2.0 always sort options by name
                std::string optionOrder = "Ascending";
                for (const xmlNode *c : Kids(g))
                {
                    if (!Is(c, "plugins"))
                    {
                        Ignored(c, "group");
                        continue;
                    }
                    if (m_v >= 30) optionOrder = Order(c);
                    for (const xmlNode *o : Kids(c))
                    {
                        if (Is(o, "plugin")) options.push_back(Option(o));
                        else Ignored(o, "plugins");
                    }
                }
                if (optionOrder != "Explicit") group["optionOrder"] = optionOrder;
                group["options"] = options;
                return group;
            }

            json Option(const xmlNode *o)
            {
                json option = json::object();
                option["name"] = Attr(o, "name").value_or("");
                json type, image, files, flags;
                std::string description;
                for (const xmlNode *c : Kids(o))
                {
                    if (Is(c, "description")) description = Trimmed(Text(c)); // the installer trims it
                    else if (Is(c, "image")) image = Attr(c, "path").value_or("");
                    else if (Is(c, "files")) files = Files(c);
                    else if (Is(c, "conditionFlags") && m_v >= 20)
                    {
                        flags = json::array();
                        for (const xmlNode *f : Kids(c))
                        {
                            if (!Is(f, "flag"))
                            {
                                Ignored(f, "conditionFlags");
                                continue;
                            }
                            flags.push_back(json{{"name", Attr(f, "name").value_or("")}, {"value", Text(f)}});
                        }
                    }
                    else if (Is(c, "typeDescriptor")) type = TypeDescriptor(c);
                    else Ignored(c, "plugin");
                }
                if (type.is_null())
                {
                    Add(o, "option \"" + option["name"].get<std::string>() + "\" has no type; exported as Optional");
                    type = "Optional";
                }
                option["type"] = type;
                option["description"] = description;
                if (!image.is_null()) option["image"] = image;
                if (files.is_array() && !files.empty()) option["files"] = files;
                if (flags.is_array() && !flags.empty()) option["flags"] = flags;
                return option;
            }

            json TypeName(const xmlNode *n)
            {
                const std::string name = Attr(n, "name").value_or("");
                if (!OneOf(name, kOptionTypes)) Add(n, "option type \"" + name + "\" isn't one of " + ListOf(kOptionTypes));
                return name;
            }

            json TypeDescriptor(const xmlNode *td)
            {
                const auto kids = Kids(td);
                if (kids.empty())
                {
                    Add(td, "<typeDescriptor> is empty; exported as Optional");
                    return "Optional";
                }
                const xmlNode *d = kids.front();
                if (Is(d, "type")) return TypeName(d);
                if (Is(d, m_v == 10 ? "dependancyType" : "dependencyType"))
                {
                    json type = json::object();
                    json patterns = json::array();
                    type["default"] = "Optional";
                    for (const xmlNode *c : Kids(d))
                    {
                        if (Is(c, "defaultType")) type["default"] = TypeName(c);
                        else if (Is(c, "patterns"))
                            for (const xmlNode *p : Kids(c))
                            {
                                if (!Is(p, "pattern"))
                                {
                                    Ignored(p, "patterns");
                                    continue;
                                }
                                json pattern = json::object();
                                for (const xmlNode *q : Kids(p))
                                {
                                    if (Is(q, m_v == 10 ? "dependancies" : "dependencies")) pattern["when"] = Top(q);
                                    else if (Is(q, "type")) pattern["type"] = TypeName(q);
                                    else Ignored(q, "pattern");
                                }
                                patterns.push_back(pattern);
                            }
                        else Ignored(c, NameOf(d).c_str());
                    }
                    type["patterns"] = patterns;
                    return type;
                }
                Add(d, "<" + NameOf(d) + "> isn't a type descriptor the installer knows; exported as Optional");
                return "Optional";
            }

            json ConditionalFiles(const xmlNode *c)
            {
                json out = json::array();
                for (const xmlNode *ps : Kids(c))
                {
                    if (!Is(ps, "patterns"))
                    {
                        Ignored(ps, "conditionalFileInstalls");
                        continue;
                    }
                    for (const xmlNode *p : Kids(ps))
                    {
                        if (!Is(p, "pattern"))
                        {
                            Ignored(p, "patterns");
                            continue;
                        }
                        json entry = json::object();
                        json files = json::array();
                        for (const xmlNode *q : Kids(p))
                        {
                            if (Is(q, "dependencies")) entry["when"] = Top(q);
                            else if (Is(q, "files")) files = Files(q);
                            else Ignored(q, "pattern");
                        }
                        entry["files"] = files;
                        out.push_back(entry);
                    }
                }
                return out;
            }

            // A compositeDependency in a place where the XML needs one (module dependencies,
            // visible, a pattern's dependencies): a single plain condition under "And" stands
            // alone (build wraps it again). A single all/any stays wrapped, or build would
            // merge it into the outer element.
            json Top(const xmlNode *n)
            {
                json c = Composite(n);
                if (c.contains("all") && c["all"].size() == 1 && !c["all"][0].contains("all") && !c["all"][0].contains("any"))
                    return c["all"][0];
                return c;
            }

            json Composite(const xmlNode *n)
            {
                std::string op = Attr(n, "operator").value_or("And");
                if (op != "And" && op != "Or")
                {
                    Add(n, "operator \"" + op + "\" isn't And or Or; used And");
                    op = "And";
                }
                json items = json::array();
                for (const xmlNode *c : Kids(n))
                {
                    json item = Condition(c);
                    if (!item.is_null()) items.push_back(item);
                }
                return json{{op == "Or" ? "any" : "all", items}};
            }

            json Version(const char *key, const xmlNode *c)
            {
                return json{{key, Attr(c, "version").value_or("")}};
            }

            json Condition(const xmlNode *c)
            {
                const std::string n = NameOf(c);
                if ((m_v >= 20 && n == "fileDependency") || (m_v == 10 && n == "dependancy"))
                    return json{{"plugin", Attr(c, "file").value_or("")}, {"state", Attr(c, "state").value_or("")}};
                if (m_v >= 20 && n == "flagDependency")
                    return json{{"flag", Attr(c, "flag").value_or("")}, {"value", Attr(c, "value").value_or("")}};
                if ((m_v >= 20 && n == "dependencies") || (m_v == 10 && n == "dependancies")) return Composite(c);
                if (m_v >= 30)
                {
                    if (n == "fommDependency") return Version("fommVersion", c);
                    if (n == "foseDependency") return Version("foseVersion", c);
                    if (m_v < 50 && n == "falloutDependency") return Version("gameVersion", c);
                    if (m_v == 50)
                        for (const auto &k : kVersionKeys)
                            if (n == k.element) return Version(k.key, c);
                }
                Add(c, "<" + n + "> isn't a condition the installer accepts here in XmlScript " + VersionText() +
                           " (the original fails to load); left out");
                return nullptr;
            }

            // 1.0 / 2.0 module dependencies: a list, all required; a file must be active.
            json ModuleList(const xmlNode *list)
            {
                json items = json::array();
                const bool v10 = m_v == 10;
                for (const xmlNode *c : Kids(list))
                {
                    const std::string n = NameOf(c);
                    if (n == (v10 ? "fileDependancy" : "fileDependency"))
                        items.push_back(json{{"plugin", Attr(c, "file").value_or("")}, {"state", "Active"}});
                    else if (n == (v10 ? "falloutDependancy" : "falloutDependency"))
                        items.push_back(Version("gameVersion", c));
                    else if (n == (v10 ? "fommDependancy" : "fommDependency"))
                        items.push_back(Version("fommVersion", c));
                    else if (!v10 && n == "foseDependency")
                        items.push_back(Version("foseVersion", c));
                    else
                        Add(c, "<" + n + "> isn't a module dependency the installer accepts in XmlScript " + VersionText() +
                                   " (the original fails to load); left out");
                }
                if (items.empty()) return nullptr;
                if (items.size() == 1) return items[0];
                return json{{"all", items}};
            }
        };

        // info.xml: the common elements by name, anything else kept under "other".
        json ExportInfo(const ustr &text, std::vector<Note> &notes)
        {
            DocPtr doc;
            try
            {
                doc.reset(xmlscript::ParseAsLoaded(text));
            }
            catch (const std::exception &e)
            {
                notes.push_back({"info.xml", "not well-formed (" + Utf16ToUtf8(DescribeException(e)) + "); left out"});
                return nullptr;
            }
            const xmlNode *root = xmlDocGetRootElement(doc.get());
            struct Known
            {
                const char *element;
                const char *key;
            };
            const Known known[] = {{"name", "name"}, {"author", "author"}, {"version", "version"}, {"id", "id"},
                                   {"website", "website"}, {"description", "description"}, {"groups", "categories"}};
            json info = json::object();
            json other = json::array();
            for (const xmlNode *c : Kids(root))
            {
                const ustr lower = ToLowerInvariant(Utf8ToUtf16(NameOf(c)));
                const char *key = nullptr;
                for (const auto &k : known)
                    if (lower == Utf8ToUtf16(k.element)) key = k.key;
                const bool hasAttributes = c->properties != nullptr;
                const bool hasChildren = !Kids(c).empty();
                if (key && std::strcmp(key, "categories") == 0 && !info.contains(key) && !hasAttributes)
                {
                    json categories = json::array();
                    for (const xmlNode *g : Kids(c)) categories.push_back(Trimmed(Text(g)));
                    info[key] = categories;
                    continue;
                }
                const bool versionAttributeOnly = key && std::strcmp(key, "version") == 0 && c->properties &&
                                                  !c->properties->next && Attr(c, "MachineVersion");
                if (key && !info.contains(key) && !hasChildren && (!hasAttributes || versionAttributeOnly))
                {
                    info[key] = Trimmed(Text(c));
                    if (versionAttributeOnly) info["machineVersion"] = *Attr(c, "MachineVersion");
                    continue;
                }
                if (!hasAttributes && !hasChildren)
                {
                    other.push_back(json{{"element", NameOf(c)}, {"text", Trimmed(Text(c))}});
                    continue;
                }
                xmlBufferPtr buf = xmlBufferCreate();
                xmlNodeDump(buf, doc.get(), const_cast<xmlNode *>(c), 0, 0);
                other.push_back(json{{"xml", std::string(reinterpret_cast<const char *>(xmlBufferContent(buf)))}});
                xmlBufferFree(buf);
            }
            if (!other.empty()) info["other"] = other;
            return info;
        }

        // ---- checking a project ---------------------------------------------------------------
        class Checker
        {
        public:
            explicit Checker(std::vector<Note> &errors) : m_errors(errors) {}

            void Project(const json &p)
            {
                if (!p.is_object())
                {
                    Err("", "the project must be a JSON object");
                    return;
                }
                Keys(p, "", {"$schema", "format", "info", "module", "requiredFiles", "stepOrder", "steps", "conditionalFiles"});
                if (!p.contains("format"))
                    Err("/format", "missing: set \"format\": " + std::to_string(kFormat));
                else if (!p["format"].is_number_integer() || p["format"].get<long long>() != kFormat)
                    Err("/format", "must be " + std::to_string(kFormat) + " (this fomod-tool reads format " + std::to_string(kFormat) + ")");
                if (p.contains("$schema") && !p["$schema"].is_string()) Err("/$schema", "must be a string");
                if (p.contains("info")) Info(p["info"], "/info");
                if (!p.contains("module")) Err("/module", "missing: the module needs at least a name, e.g. \"module\": {\"name\": \"My Mod\"}");
                else Module(p["module"], "/module");
                if (p.contains("requiredFiles")) FileList(p["requiredFiles"], "/requiredFiles", false);
                if (p.contains("stepOrder")) Enum(p["stepOrder"], "/stepOrder", kOrders);
                if (p.contains("steps") && Array(p["steps"], "/steps"))
                    for (std::size_t i = 0; i < p["steps"].size(); ++i) Step(p["steps"][i], "/steps/" + std::to_string(i));
                if (p.contains("conditionalFiles") && Array(p["conditionalFiles"], "/conditionalFiles"))
                    for (std::size_t i = 0; i < p["conditionalFiles"].size(); ++i)
                    {
                        const json &c = p["conditionalFiles"][i];
                        const std::string at = "/conditionalFiles/" + std::to_string(i);
                        if (!Object(c, at)) continue;
                        Keys(c, at, {"when", "files"});
                        if (!c.contains("when")) Err(at + "/when", "missing: the condition that installs these files");
                        else Condition(c["when"], at + "/when", 0);
                        if (!c.contains("files")) Err(at + "/files", "missing: the files to install");
                        else FileList(c["files"], at + "/files", true);
                    }
            }

        private:
            std::vector<Note> &m_errors;

            void Err(const std::string &at, std::string message) { m_errors.push_back({at, std::move(message)}); }

            bool Object(const json &j, const std::string &at)
            {
                if (j.is_object()) return true;
                Err(at, "must be an object");
                return false;
            }

            bool Array(const json &j, const std::string &at)
            {
                if (j.is_array()) return true;
                Err(at, "must be an array");
                return false;
            }

            void Keys(const json &j, const std::string &at, std::initializer_list<const char *> allowed)
            {
                for (auto it = j.begin(); it != j.end(); ++it)
                {
                    bool ok = false;
                    std::string list;
                    for (const char *a : allowed)
                    {
                        ok = ok || it.key() == a;
                        list += (list.empty() ? "" : ", ") + std::string(a);
                    }
                    if (!ok) Err(at + "/" + Escape(it.key()), "unknown key (allowed here: " + list + ")");
                }
            }

            static std::string Escape(const std::string &key)
            {
                std::string out;
                for (char c : key)
                {
                    if (c == '~') out += "~0";
                    else if (c == '/') out += "~1";
                    else out += c;
                }
                return out;
            }

            // A string XML 1.0 can hold.
            bool String(const json &j, const std::string &at)
            {
                if (!j.is_string())
                {
                    Err(at, "must be a string");
                    return false;
                }
                const ustr s = Utf8ToUtf16(j.get<std::string>());
                for (char16_t c : s)
                    if ((c < 0x20 && c != u'\t' && c != u'\n' && c != u'\r') || c == 0xFFFE || c == 0xFFFF)
                    {
                        Err(at, "holds a character XML can't contain (U+" + Hex(c) + ")");
                        return false;
                    }
                return true;
            }

            static std::string Hex(char16_t c)
            {
                char buf[8];
                std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>(c));
                return buf;
            }

            void Required(const json &j, const char *key, const std::string &at, const char *what)
            {
                if (!j.contains(key)) Err(at + "/" + key, std::string("missing: ") + what);
                else String(j[key], at + "/" + key);
            }

            template <std::size_t N>
            void Enum(const json &j, const std::string &at, const char *const (&values)[N])
            {
                if (!j.is_string() || !OneOf(j.get<std::string>(), values))
                    Err(at, "must be one of " + ListOf(values) + (j.is_string() ? " (got \"" + j.get<std::string>() + "\")" : ""));
            }

            void Bool(const json &j, const std::string &at)
            {
                if (!j.is_boolean()) Err(at, "must be true or false");
            }

            void Int32(const json &j, const std::string &at)
            {
                // nlohmann keeps big positive numbers unsigned: read those as unsigned
                const bool ok = j.is_number_unsigned() ? j.get<unsigned long long>() <= static_cast<unsigned long long>(INT32_MAX)
                                                       : j.is_number_integer() && j.get<long long>() >= INT32_MIN && j.get<long long>() <= INT32_MAX;
                if (!ok)
                    Err(at, "must be a whole number from -2147483648 to 2147483647");
            }

            void Info(const json &info, const std::string &at)
            {
                if (!Object(info, at)) return;
                Keys(info, at, {"name", "author", "version", "machineVersion", "id", "website", "description", "categories", "other"});
                for (const char *k : {"name", "author", "version", "machineVersion", "id", "website", "description"})
                    if (info.contains(k)) String(info[k], at + "/" + k);
                if (info.contains("categories") && Array(info["categories"], at + "/categories"))
                    for (std::size_t i = 0; i < info["categories"].size(); ++i)
                        String(info["categories"][i], at + "/categories/" + std::to_string(i));
                if (info.contains("other") && Array(info["other"], at + "/other"))
                    for (std::size_t i = 0; i < info["other"].size(); ++i)
                    {
                        const json &o = info["other"][i];
                        const std::string oat = at + "/other/" + std::to_string(i);
                        if (!Object(o, oat)) continue;
                        Keys(o, oat, {"element", "text", "xml"});
                        if (o.contains("xml"))
                        {
                            if (o.contains("element") || o.contains("text")) Err(oat, "give either \"xml\" or \"element\" + \"text\", not both");
                            if (String(o["xml"], oat + "/xml"))
                            {
                                // pasted into info.xml as it is: one element, no declaration, DTD or
                                // anything else around it
                                const std::string xml = o["xml"].get<std::string>();
                                DocPtr doc(xmlscript::ParseForInspection(Utf8ToUtf16(xml)));
                                const std::size_t start = xml.find_first_not_of(" \t\r\n");
                                const bool element = start != std::string::npos && xml[start] == '<' && start + 1 < xml.size() &&
                                                     xml[start + 1] != '?' && xml[start + 1] != '!';
                                if (!doc || !element || doc->intSubset || doc->extSubset || !doc->children || doc->children->next)
                                    Err(oat + "/xml", "must be one well-formed XML element, with nothing around it");
                            }
                        }
                        else
                        {
                            if (!o.contains("element")) Err(oat + "/element", "missing: the element name");
                            else if (String(o["element"], oat + "/element") && !XmlName(o["element"].get<std::string>()))
                                Err(oat + "/element", "isn't a valid XML element name");
                            if (o.contains("text")) String(o["text"], oat + "/text");
                        }
                    }
            }

            static bool XmlName(const std::string &s)
            {
                if (s.empty()) return false;
                for (std::size_t i = 0; i < s.size(); ++i)
                {
                    const unsigned char c = static_cast<unsigned char>(s[i]);
                    const bool start = std::isalpha(c) || c == '_'; // ASCII names, as the JSON Schema says
                    if (i == 0 ? !start : !(start || std::isdigit(c) || c == '-' || c == '.')) return false;
                }
                return s.size() < 3 || !(std::tolower(static_cast<unsigned char>(s[0])) == 'x' && std::tolower(static_cast<unsigned char>(s[1])) == 'm' &&
                                         std::tolower(static_cast<unsigned char>(s[2])) == 'l');
            }

            void Module(const json &m, const std::string &at)
            {
                if (!Object(m, at)) return;
                Keys(m, at, {"name", "position", "colour", "image", "dependencies"});
                Required(m, "name", at, "the title shown at the top of the installer");
                if (m.contains("position")) Enum(m["position"], at + "/position", kPositions);
                if (m.contains("colour") && String(m["colour"], at + "/colour"))
                {
                    const std::string c = m["colour"].get<std::string>();
                    bool hex = !c.empty() && c.size() % 2 == 0 && c.size() <= 8;
                    for (char ch : c) hex = hex && std::isxdigit(static_cast<unsigned char>(ch));
                    if (!hex) Err(at + "/colour", "must be a hex colour like \"000000\" (RRGGBB)");
                }
                if (m.contains("image"))
                {
                    const json &i = m["image"];
                    if (Object(i, at + "/image"))
                    {
                        Keys(i, at + "/image", {"path", "showImage", "showFade", "height"});
                        if (i.contains("path")) String(i["path"], at + "/image/path");
                        if (i.contains("showImage")) Bool(i["showImage"], at + "/image/showImage");
                        if (i.contains("showFade")) Bool(i["showFade"], at + "/image/showFade");
                        if (i.contains("height")) Int32(i["height"], at + "/image/height");
                    }
                }
                if (m.contains("dependencies")) Condition(m["dependencies"], at + "/dependencies", 0);
            }

            void FileList(const json &files, const std::string &at, bool nonEmpty)
            {
                if (!Array(files, at)) return;
                if (nonEmpty && files.empty()) Err(at, "must list at least one file or folder");
                for (std::size_t i = 0; i < files.size(); ++i) FileItem(files[i], at + "/" + std::to_string(i));
            }

            void FileItem(const json &f, const std::string &at)
            {
                if (!Object(f, at)) return;
                Keys(f, at, {"file", "folder", "destination", "priority", "alwaysInstall", "installIfUsable"});
                const bool file = f.contains("file"), folder = f.contains("folder");
                if (file == folder)
                    Err(at, "give exactly one of \"file\" or \"folder\" (the source path in the mod)");
                else
                    String(f[file ? "file" : "folder"], at + (file ? "/file" : "/folder"));
                if (f.contains("destination")) String(f["destination"], at + "/destination");
                if (f.contains("priority")) Int32(f["priority"], at + "/priority");
                if (f.contains("alwaysInstall")) Bool(f["alwaysInstall"], at + "/alwaysInstall");
                if (f.contains("installIfUsable")) Bool(f["installIfUsable"], at + "/installIfUsable");
            }

            void Step(const json &s, const std::string &at)
            {
                if (!Object(s, at)) return;
                Keys(s, at, {"name", "visible", "groupOrder", "groups"});
                Required(s, "name", at, "the step's title");
                if (s.contains("visible")) Condition(s["visible"], at + "/visible", 0);
                if (s.contains("groupOrder")) Enum(s["groupOrder"], at + "/groupOrder", kOrders);
                if (!s.contains("groups")) Err(at + "/groups", "missing: a step needs at least one group");
                else if (Array(s["groups"], at + "/groups"))
                {
                    if (s["groups"].empty()) Err(at + "/groups", "a step needs at least one group");
                    for (std::size_t i = 0; i < s["groups"].size(); ++i) Group(s["groups"][i], at + "/groups/" + std::to_string(i));
                }
            }

            void Group(const json &g, const std::string &at)
            {
                if (!Object(g, at)) return;
                Keys(g, at, {"name", "type", "optionOrder", "options"});
                Required(g, "name", at, "the group's title");
                if (!g.contains("type")) Err(at + "/type", "missing: one of " + ListOf(kGroupTypes));
                else Enum(g["type"], at + "/type", kGroupTypes);
                if (g.contains("optionOrder")) Enum(g["optionOrder"], at + "/optionOrder", kOrders);
                if (!g.contains("options")) Err(at + "/options", "missing: a group needs at least one option");
                else if (Array(g["options"], at + "/options"))
                {
                    if (g["options"].empty()) Err(at + "/options", "a group needs at least one option");
                    for (std::size_t i = 0; i < g["options"].size(); ++i) Option(g["options"][i], at + "/options/" + std::to_string(i));
                }
            }

            void Option(const json &o, const std::string &at)
            {
                if (!Object(o, at)) return;
                Keys(o, at, {"name", "type", "description", "image", "files", "flags"});
                Required(o, "name", at, "the option's label");
                if (o.contains("type")) OptionType(o["type"], at + "/type");
                if (o.contains("description")) String(o["description"], at + "/description");
                if (o.contains("image")) String(o["image"], at + "/image");
                if (o.contains("files")) FileList(o["files"], at + "/files", false);
                if (o.contains("flags") && Array(o["flags"], at + "/flags"))
                    for (std::size_t i = 0; i < o["flags"].size(); ++i)
                    {
                        const json &f = o["flags"][i];
                        const std::string fat = at + "/flags/" + std::to_string(i);
                        if (!Object(f, fat)) continue;
                        Keys(f, fat, {"name", "value"});
                        Required(f, "name", fat, "the flag's name");
                        Required(f, "value", fat, "the value the flag is set to when this option is chosen");
                    }
            }

            void OptionType(const json &t, const std::string &at)
            {
                if (t.is_string())
                {
                    Enum(t, at, kOptionTypes);
                    return;
                }
                if (!t.is_object())
                {
                    Err(at, "must be one of " + ListOf(kOptionTypes) + ", or {\"default\": ..., \"patterns\": [...]}");
                    return;
                }
                Keys(t, at, {"default", "patterns"});
                if (!t.contains("default")) Err(at + "/default", "missing: the type when no pattern matches");
                else Enum(t["default"], at + "/default", kOptionTypes);
                if (!t.contains("patterns")) Err(at + "/patterns", "missing: at least one {\"when\": ..., \"type\": ...}");
                else if (Array(t["patterns"], at + "/patterns"))
                {
                    if (t["patterns"].empty()) Err(at + "/patterns", "needs at least one pattern (or use a plain type name)");
                    for (std::size_t i = 0; i < t["patterns"].size(); ++i)
                    {
                        const json &p = t["patterns"][i];
                        const std::string pat = at + "/patterns/" + std::to_string(i);
                        if (!Object(p, pat)) continue;
                        Keys(p, pat, {"when", "type"});
                        if (!p.contains("when")) Err(pat + "/when", "missing: the condition for this type");
                        else Condition(p["when"], pat + "/when", 0);
                        if (!p.contains("type")) Err(pat + "/type", "missing: one of " + ListOf(kOptionTypes));
                        else Enum(p["type"], pat + "/type", kOptionTypes);
                    }
                }
            }

            void Condition(const json &c, const std::string &at, int depth)
            {
                static const char *kShapes =
                    "a condition is one of {\"all\": [...]}, {\"any\": [...]}, {\"plugin\": \"x.esp\", \"state\": \"Active\"}, "
                    "{\"flag\": \"name\", \"value\": \"text\"}, or {\"gameVersion\"|\"skseVersion\"|\"f4seVersion\"|\"foseVersion\"|"
                    "\"nvseVersion\"|\"fommVersion\": \"1.2.3\"}";
                if (depth > 2000)
                {
                    Err(at, "conditions are nested too deeply (more than 2000 levels; the XML parser stops at 2048)");
                    return;
                }
                if (!c.is_object() || c.empty())
                {
                    Err(at, std::string("must be an object: ") + kShapes);
                    return;
                }
                if (c.contains("all") || c.contains("any"))
                {
                    const char *key = c.contains("all") ? "all" : "any";
                    Keys(c, at, {key});
                    if (Array(c[key], at + "/" + key))
                    {
                        for (std::size_t i = 0; i < c[key].size(); ++i)
                            Condition(c[key][i], at + "/" + key + "/" + std::to_string(i), depth + 1);
                    }
                    return;
                }
                if (c.contains("plugin"))
                {
                    Keys(c, at, {"plugin", "state"});
                    String(c["plugin"], at + "/plugin");
                    if (!c.contains("state")) Err(at + "/state", "missing: one of " + ListOf(kPluginStates));
                    else Enum(c["state"], at + "/state", kPluginStates);
                    return;
                }
                if (c.contains("flag"))
                {
                    Keys(c, at, {"flag", "value"});
                    String(c["flag"], at + "/flag");
                    if (!c.contains("value")) Err(at + "/value", "missing: the value to compare with (\"\" = the flag isn't set)");
                    else String(c["value"], at + "/value");
                    return;
                }
                for (const auto &k : kVersionKeys)
                    if (c.contains(k.key))
                    {
                        Keys(c, at, {k.key});
                        String(c[k.key], at + "/" + k.key);
                        return;
                    }
                Err(at, std::string("isn't a condition: ") + kShapes);
            }
        };

        // ---- writing XML ------------------------------------------------------------------------
        using Attrs = std::vector<std::pair<std::string, std::string>>;

        class Writer
        {
        public:
            std::string out;

            void Line(const std::string &s)
            {
                out.append(static_cast<std::size_t>(m_depth) * 2, ' ');
                out += s;
                out += '\n';
            }

            void Open(const std::string &name, const Attrs &attrs = {})
            {
                Line("<" + name + AttrText(attrs) + ">");
                ++m_depth;
            }

            void Close(const std::string &name)
            {
                --m_depth;
                Line("</" + name + ">");
            }

            void Empty(const std::string &name, const Attrs &attrs = {})
            {
                Line("<" + name + AttrText(attrs) + " />");
            }

            void TextElement(const std::string &name, Attrs attrs, const std::string &text)
            {
                // XElement.Value drops text that is all whitespace unless xml:space="preserve"
                bool allSpace = !text.empty();
                for (char c : text) allSpace = allSpace && (c == ' ' || c == '\t' || c == '\n' || c == '\r');
                if (allSpace) attrs.emplace_back("xml:space", "preserve");
                Line("<" + name + AttrText(attrs) + ">" + EscapeText(text) + "</" + name + ">");
            }

            void Raw(const std::string &xml)
            {
                out.append(static_cast<std::size_t>(m_depth) * 2, ' ');
                out += xml;
                out += '\n';
            }

            static std::string EscapeText(const std::string &s)
            {
                std::string out;
                for (char c : s)
                {
                    switch (c)
                    {
                    case '&': out += "&amp;"; break;
                    case '<': out += "&lt;"; break;
                    case '>': out += "&gt;"; break;
                    case '\r': out += "&#13;"; break;
                    default: out += c;
                    }
                }
                return out;
            }

            static std::string EscapeAttr(const std::string &s)
            {
                std::string out;
                for (char c : s)
                {
                    switch (c)
                    {
                    case '&': out += "&amp;"; break;
                    case '<': out += "&lt;"; break;
                    case '>': out += "&gt;"; break;
                    case '"': out += "&quot;"; break;
                    case '\t': out += "&#9;"; break;
                    case '\n': out += "&#10;"; break;
                    case '\r': out += "&#13;"; break;
                    default: out += c;
                    }
                }
                return out;
            }

        private:
            int m_depth = 0;

            static std::string AttrText(const Attrs &attrs)
            {
                std::string s;
                for (const auto &[k, v] : attrs) s += " " + k + "=\"" + EscapeAttr(v) + "\"";
                return s;
            }
        };

        std::string Str(const json &j, const char *key, const std::string &fallback = "")
        {
            return j.contains(key) ? j[key].get<std::string>() : fallback;
        }

        void WriteFiles(Writer &w, const json &files)
        {
            for (const json &f : files)
            {
                const bool folder = f.contains("folder");
                Attrs a{{"source", f[folder ? "folder" : "file"].get<std::string>()}};
                if (f.contains("destination")) a.emplace_back("destination", f["destination"].get<std::string>());
                if (f.value("alwaysInstall", false)) a.emplace_back("alwaysInstall", "true");
                if (f.value("installIfUsable", false)) a.emplace_back("installIfUsable", "true");
                if (f.contains("priority") && f["priority"].get<long long>() != 0)
                    a.emplace_back("priority", std::to_string(f["priority"].get<long long>()));
                w.Empty(folder ? "folder" : "file", a);
            }
        }

        void WriteConditionChildren(Writer &w, const json &items);

        void WriteLeafOrNested(Writer &w, const json &c)
        {
            if (c.contains("all") || c.contains("any"))
            {
                const bool any = c.contains("any");
                w.Open("dependencies", {{"operator", any ? "Or" : "And"}});
                WriteConditionChildren(w, c[any ? "any" : "all"]);
                w.Close("dependencies");
            }
            else if (c.contains("plugin"))
                w.Empty("fileDependency", {{"file", c["plugin"].get<std::string>()}, {"state", c["state"].get<std::string>()}});
            else if (c.contains("flag"))
                w.Empty("flagDependency", {{"flag", c["flag"].get<std::string>()}, {"value", c["value"].get<std::string>()}});
            else
                for (const auto &k : kVersionKeys)
                    if (c.contains(k.key)) w.Empty(k.element, {{"version", c[k.key].get<std::string>()}});
        }

        void WriteConditionChildren(Writer &w, const json &items)
        {
            for (const json &c : items) WriteLeafOrNested(w, c);
        }

        // A condition in a place the XML holds a compositeDependency (named `element`).
        void WriteComposite(Writer &w, const char *element, const json &c)
        {
            if (c.contains("all") || c.contains("any"))
            {
                const bool any = c.contains("any");
                w.Open(element, {{"operator", any ? "Or" : "And"}});
                WriteConditionChildren(w, c[any ? "any" : "all"]);
            }
            else
            {
                w.Open(element, {{"operator", "And"}});
                WriteLeafOrNested(w, c);
            }
            w.Close(element);
        }

        void WriteOption(Writer &w, const json &o)
        {
            w.Open("plugin", {{"name", o["name"].get<std::string>()}});
            w.TextElement("description", {}, Str(o, "description"));
            if (o.contains("image")) w.Empty("image", {{"path", o["image"].get<std::string>()}});
            if (o.contains("files") && !o["files"].empty())
            {
                w.Open("files");
                WriteFiles(w, o["files"]);
                w.Close("files");
            }
            if (o.contains("flags") && !o["flags"].empty())
            {
                w.Open("conditionFlags");
                for (const json &f : o["flags"]) w.TextElement("flag", {{"name", f["name"].get<std::string>()}}, f["value"].get<std::string>());
                w.Close("conditionFlags");
            }
            w.Open("typeDescriptor");
            const json type = o.contains("type") ? o["type"] : json("Optional");
            if (type.is_string())
                w.Empty("type", {{"name", type.get<std::string>()}});
            else
            {
                w.Open("dependencyType");
                w.Empty("defaultType", {{"name", type["default"].get<std::string>()}});
                w.Open("patterns");
                for (const json &p : type["patterns"])
                {
                    w.Open("pattern");
                    WriteComposite(w, "dependencies", p["when"]);
                    w.Empty("type", {{"name", p["type"].get<std::string>()}});
                    w.Close("pattern");
                }
                w.Close("patterns");
                w.Close("dependencyType");
            }
            w.Close("typeDescriptor");
            w.Close("plugin");
        }
    }

    json Export(const ustr &moduleConfig, const std::optional<ustr> &info, std::vector<Note> &notes)
    {
        const auto check = xmlscript::CheckDocument(moduleConfig);
        if (!check.wellFormed)
        {
            std::string message = "ModuleConfig.xml isn't well-formed";
            if (!check.parseErrors.empty())
                message += ": line " + std::to_string(check.parseErrors.front().line) + ": " + Utf16ToUtf8(check.parseErrors.front().message);
            throw std::runtime_error(message);
        }
        if (!check.version) throw std::runtime_error("ModuleConfig.xml names no XmlScript version (xsi:noNamespaceSchemaLocation)");
        int v = 0;
        for (int m = 1; m <= 5; ++m)
            if (check.version->Major() == m && check.version->Minor() == 0) v = m * 10;
        if (v == 0) throw std::runtime_error("unsupported XmlScript version " + Utf16ToUtf8(check.version->ToString()));
        if (check.version->ToString() != ToString(v / 10) + u".0")
            notes.push_back({"ModuleConfig.xml", "the schema location names version " + Utf16ToUtf8(check.version->ToString()) +
                                                     ", which the installer rejects (it accepts exactly " + std::to_string(v / 10) +
                                                     ".0); exported as XmlScript " + std::to_string(v / 10) + ".0"});
        if (check.hasDtd)
            notes.push_back({"ModuleConfig.xml", "the original has a DOCTYPE, so the installer rejects it when it validates the script "
                                                 "(FOMOD011); the rebuilt script has none, with its entities written out"});
        for (const auto &e : check.schemaErrors)
            notes.push_back({"ModuleConfig.xml:" + std::to_string(e.line),
                             "the original doesn't pass the XmlScript " + std::to_string(v / 10) + ".0 schema: " + Utf16ToUtf8(e.message)});

        DocPtr doc(xmlscript::ParseAsLoaded(moduleConfig));
        const xmlNode *root = xmlDocGetRootElement(doc.get());
        if (!Is(root, "config")) throw std::runtime_error("ModuleConfig.xml's root element is <" + NameOf(root) + ">, not <config>");

        json project = json::object();
        project["format"] = kFormat;
        if (info)
        {
            json i = ExportInfo(*info, notes);
            if (!i.is_null()) project["info"] = i;
        }
        Exporter exporter(v, notes);
        const json config = exporter.Config(root);
        for (auto it = config.begin(); it != config.end(); ++it) project[it.key()] = it.value();
        return project;
    }

    std::vector<Note> Check(const json &project)
    {
        std::vector<Note> errors;
        Checker(errors).Project(project);
        return errors;
    }

    std::string WriteModuleConfig(const json &p)
    {
        Writer w;
        w.out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!-- " + std::string(kGeneratedMarker) +
                ". Edit fomod.json and run fomod-tool build: changes made here are lost. -->\n";
        w.Open("config", {{"xmlns:xsi", "http://www.w3.org/2001/XMLSchema-instance"},
                          {"xsi:noNamespaceSchemaLocation", "http://qconsulting.ca/fo3/ModConfig5.0.xsd"}});
        const json &m = p["module"];
        Attrs nameAttrs;
        if (m.contains("position")) nameAttrs.emplace_back("position", m["position"].get<std::string>());
        if (m.contains("colour")) nameAttrs.emplace_back("colour", m["colour"].get<std::string>());
        w.TextElement("moduleName", nameAttrs, m["name"].get<std::string>());
        if (m.contains("image"))
        {
            const json &i = m["image"];
            Attrs a;
            if (i.contains("path")) a.emplace_back("path", i["path"].get<std::string>());
            if (i.contains("showImage")) a.emplace_back("showImage", i["showImage"].get<bool>() ? "true" : "false");
            if (i.contains("showFade")) a.emplace_back("showFade", i["showFade"].get<bool>() ? "true" : "false");
            if (i.contains("height")) a.emplace_back("height", std::to_string(i["height"].get<long long>()));
            w.Empty("moduleImage", a);
        }
        if (m.contains("dependencies")) WriteComposite(w, "moduleDependencies", m["dependencies"]);
        if (p.contains("requiredFiles") && !p["requiredFiles"].empty())
        {
            w.Open("requiredInstallFiles");
            WriteFiles(w, p["requiredFiles"]);
            w.Close("requiredInstallFiles");
        }
        if (p.contains("steps") && !p["steps"].empty())
        {
            w.Open("installSteps", {{"order", Str(p, "stepOrder", "Explicit")}});
            for (const json &s : p["steps"])
            {
                w.Open("installStep", {{"name", s["name"].get<std::string>()}});
                if (s.contains("visible")) WriteComposite(w, "visible", s["visible"]);
                w.Open("optionalFileGroups", {{"order", Str(s, "groupOrder", "Explicit")}});
                for (const json &g : s["groups"])
                {
                    w.Open("group", {{"name", g["name"].get<std::string>()}, {"type", g["type"].get<std::string>()}});
                    w.Open("plugins", {{"order", Str(g, "optionOrder", "Explicit")}});
                    for (const json &o : g["options"]) WriteOption(w, o);
                    w.Close("plugins");
                    w.Close("group");
                }
                w.Close("optionalFileGroups");
                w.Close("installStep");
            }
            w.Close("installSteps");
        }
        if (p.contains("conditionalFiles") && !p["conditionalFiles"].empty())
        {
            w.Open("conditionalFileInstalls");
            w.Open("patterns");
            for (const json &c : p["conditionalFiles"])
            {
                w.Open("pattern");
                WriteComposite(w, "dependencies", c["when"]);
                w.Open("files");
                WriteFiles(w, c["files"]);
                w.Close("files");
                w.Close("pattern");
            }
            w.Close("patterns");
            w.Close("conditionalFileInstalls");
        }
        w.Close("config");
        return w.out;
    }

    std::optional<std::string> WriteInfo(const json &p)
    {
        if (!p.contains("info")) return std::nullopt;
        const json &i = p["info"];
        Writer w;
        w.out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!-- " + std::string(kGeneratedMarker) +
                ". Edit fomod.json and run fomod-tool build: changes made here are lost. -->\n";
        w.Open("fomod");
        const std::pair<const char *, const char *> fields[] = {{"name", "Name"}, {"author", "Author"}, {"version", "Version"}, {"id", "Id"},
                                                                {"website", "Website"}, {"description", "Description"}};
        for (const auto &[key, element] : fields)
        {
            if (!i.contains(key)) continue;
            Attrs a;
            if (std::strcmp(key, "version") == 0 && i.contains("machineVersion"))
                a.emplace_back("MachineVersion", i["machineVersion"].get<std::string>());
            w.TextElement(element, a, i[key].get<std::string>());
        }
        if (i.contains("categories") && !i["categories"].empty())
        {
            w.Open("Groups");
            for (const json &c : i["categories"]) w.TextElement("element", {}, c.get<std::string>());
            w.Close("Groups");
        }
        if (i.contains("other"))
            for (const json &o : i["other"])
            {
                if (o.contains("xml")) w.Raw(o["xml"].get<std::string>());
                else w.TextElement(o["element"].get<std::string>(), {}, Str(o, "text"));
            }
        w.Close("fomod");
        return w.out;
    }

    json ImportInfo(const ustr &info, std::vector<Note> &notes)
    {
        return ExportInfo(info, notes);
    }

    json NewProject(const std::string &name)
    {
        json p = json::object();
        p["format"] = kFormat;
        p["info"] = json{{"name", name}, {"author", ""}, {"version", "1.0"}, {"description", ""}};
        p["module"] = json{{"name", name}};
        p["requiredFiles"] = json::array();
        p["steps"] = json::array();
        return p;
    }
}
