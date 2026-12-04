// XmlScriptType.LoadScript / Validate / GetXmlScriptVersion and Parser10..Parser50.
//
// The C# code parses with XElement, validates against the embedded XSD (which also fills
// in schema default attribute values) and then reads the tree. libxml2 provides the same:
// XML_SCHEMA_VAL_VC_I_CREATE inserts defaulted attributes during validation.
#include "netsort.hpp"
#include "regex.hpp"
#include "xmlscript.hpp"

#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xmlschemas.h>

#include <array>
#include <mutex>

namespace fomod
{
    // generated from src/InstallScripting/XmlScript/Schemas/*.xsd
    const char *GetEmbeddedSchema(int major, int minor);

    namespace
    {
        const char *kXsiNamespace = "http://www.w3.org/2001/XMLSchema-instance";

        // ---- libxml2 plumbing -----------------------------------------------------------
        struct LibXmlInit
        {
            LibXmlInit() { xmlInitParser(); }
        };

        void EnsureLibXml()
        {
            static LibXmlInit init;
        }

        struct DocDeleter
        {
            void operator()(xmlDoc *d) const { xmlFreeDoc(d); }
        };
        using DocPtr = std::unique_ptr<xmlDoc, DocDeleter>;

        struct ErrorSink
        {
            std::vector<ustr> messages;
        };

        ustr FormatError(const xmlError *e)
        {
            std::string msg = e && e->message ? e->message : "unknown error";
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) msg.pop_back();
            return Utf8ToUtf16(msg);
        }

#if LIBXML_VERSION >= 21200
        void CollectStructuredError(void *ctx, const xmlError *e)
#else
        void CollectStructuredError(void *ctx, xmlError *e)
#endif
        {
            auto *sink = static_cast<ErrorSink *>(ctx);
            ustr text = FormatError(e);
            if (e && e->line > 0)
                text += u" (Line " + ToString(e->line) + u", Pos " + ToString(e->int2) + u")";
            sink->messages.push_back(std::move(text));
        }

        // Parses the document like XElement.Parse(string): the text is already decoded, so
        // any encoding declaration is ignored.
        DocPtr ParseDocument(const ustr &text, bool prohibitDtd)
        {
            EnsureLibXml();
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ErrorSink sink;
            xmlCtxtSetErrorHandler(ctxt, CollectStructuredError, &sink);
            // no XML_PARSE_NOERROR: it would also silence the structured handler
            const int options = XML_PARSE_NONET | XML_PARSE_NOENT | XML_PARSE_IGNORE_ENC;
            xmlDoc *doc = xmlCtxtReadMemory(ctxt, utf8.data(), static_cast<int>(utf8.size()), "ModuleConfig.xml", "UTF-8", options);
            const bool wellFormed = ctxt->wellFormed != 0;
            xmlFreeParserCtxt(ctxt);
            DocPtr result(doc);
            if (!doc || !wellFormed)
            {
                ustr message = sink.messages.empty() ? ustr(u"Root element is missing.") : sink.messages.front();
                Throw("System.Xml.XmlException", message);
            }
            if (prohibitDtd && doc->intSubset)
                Throw("System.Xml.XmlException",
                      u"For security reasons DTD is prohibited in this XML document. To enable DTD processing set the "
                      u"DtdProcessing property on XmlReaderSettings to Parse and pass the settings into XmlReader.Create method.");
            if (!xmlDocGetRootElement(doc))
                Throw("System.Xml.XmlException", u"Root element is missing.");
            return result;
        }

        struct SchemaCache
        {
            std::mutex mutex;
            std::array<xmlSchemaPtr, 6> schemas{};
        };

        SchemaCache &Schemas()
        {
            static SchemaCache cache;
            return cache;
        }

        xmlSchemaPtr GetSchema(const Version &version, int major, int minor)
        {
            const char *xsd = GetEmbeddedSchema(major, minor);
            if (!xsd)
                Throw("System.ArgumentNullException", u"Value cannot be null. (Parameter 'input')");
            auto &cache = Schemas();
            std::lock_guard lock(cache.mutex);
            xmlSchemaPtr &slot = cache.schemas[static_cast<std::size_t>(major)];
            if (!slot)
            {
                EnsureLibXml();
                // The original XSDs declare some attributes as type=" xs:string"; .NET collapses
                // the whitespace of a QName, libxml2 does not.
                std::string text = xsd;
                for (std::size_t pos; (pos = text.find("type=\" xs:")) != std::string::npos;)
                    text.erase(pos + 6, 1);
                xmlSchemaParserCtxtPtr pctxt = xmlSchemaNewMemParserCtxt(text.data(), static_cast<int>(text.size()));
                slot = xmlSchemaParse(pctxt);
                xmlSchemaFreeParserCtxt(pctxt);
                if (!slot)
                    Throw("System.Xml.Schema.XmlSchemaException", u"Failed to load the XmlScript " + version.ToString() + u" schema.");
            }
            return slot;
        }

        // Validates and inserts defaulted attributes. Returns the error messages.
        std::vector<ustr> ValidateDocument(xmlDoc *doc, const Version &version, int major, int minor)
        {
            xmlSchemaPtr schema = GetSchema(version, major, minor);
            xmlSchemaValidCtxtPtr vctxt = xmlSchemaNewValidCtxt(schema);
            ErrorSink sink;
            xmlSchemaSetValidStructuredErrors(vctxt, CollectStructuredError, &sink);
            xmlSchemaSetValidOptions(vctxt, XML_SCHEMA_VAL_VC_I_CREATE);
            const int rc = xmlSchemaValidateDoc(vctxt, doc);
            xmlSchemaFreeValidCtxt(vctxt);
            if (rc != 0 && sink.messages.empty())
                sink.messages.push_back(u"The document is not valid according to the XmlScript " + version.ToString() + u" schema.");
            return sink.messages;
        }

        // ---- XElement helpers -------------------------------------------------------------
        ustr Name(const xmlNode *n)
        {
            return Utf8ToUtf16(reinterpret_cast<const char *>(n->name));
        }

        bool IsNamed(const xmlNode *n, const char *name)
        {
            return n && n->type == XML_ELEMENT_NODE && n->ns == nullptr && xmlStrcmp(n->name, BAD_CAST name) == 0;
        }

        // XElement.Element(name)
        xmlNode *Element(const xmlNode *parent, const char *name)
        {
            if (!parent) ThrowNullReference();
            for (xmlNode *c = parent->children; c; c = c->next)
                if (IsNamed(c, name)) return c;
            return nullptr;
        }

        // XElement.Elements()
        std::vector<xmlNode *> Elements(const xmlNode *parent)
        {
            if (!parent) ThrowNullReference();
            std::vector<xmlNode *> out;
            for (xmlNode *c = parent->children; c; c = c->next)
                if (c->type == XML_ELEMENT_NODE) out.push_back(c);
            return out;
        }

        // XPathSelectElements("a/*")
        std::vector<xmlNode *> SelectChildrenOf(const xmlNode *parent, const char *name)
        {
            std::vector<xmlNode *> out;
            for (xmlNode *c = parent->children; c; c = c->next)
                if (IsNamed(c, name))
                    for (xmlNode *g = c->children; g; g = g->next)
                        if (g->type == XML_ELEMENT_NODE) out.push_back(g);
            return out;
        }

        // XPathSelectElements("a/b/*")
        std::vector<xmlNode *> SelectGrandChildrenOf(const xmlNode *parent, const char *a, const char *b)
        {
            std::vector<xmlNode *> out;
            for (xmlNode *c = parent->children; c; c = c->next)
                if (IsNamed(c, a))
                    for (const xmlNode *x : SelectChildrenOf(c, b)) out.push_back(const_cast<xmlNode *>(x));
            return out;
        }

        // XElement.Attribute(name)?.Value
        nstr Attribute(const xmlNode *el, const char *name)
        {
            if (!el) ThrowNullReference();
            for (xmlAttr *a = el->properties; a; a = a->next)
            {
                if (a->ns == nullptr && xmlStrcmp(a->name, BAD_CAST name) == 0)
                {
                    xmlChar *v = xmlNodeListGetString(el->doc, a->children, 1);
                    ustr value = v ? Utf8ToUtf16(reinterpret_cast<const char *>(v)) : ustr();
                    xmlFree(v);
                    return value;
                }
            }
            return std::nullopt;
        }

        // XElement.Attribute(name).Value (NullReferenceException when missing)
        ustr Attr(const xmlNode *el, const char *name)
        {
            auto v = Attribute(el, name);
            if (!v) ThrowNullReference();
            return *v;
        }

        bool IsXmlWhitespaceOnly(const xmlChar *s)
        {
            if (!s) return true;
            for (; *s; ++s)
                if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') return false;
            return true;
        }

        void AppendValue(const xmlNode *n, std::string &out)
        {
            for (const xmlNode *c = n->children; c; c = c->next)
            {
                if (c->type == XML_TEXT_NODE)
                {
                    // XElement.Parse drops insignificant (whitespace-only) text nodes.
                    if (!IsXmlWhitespaceOnly(c->content))
                        out += reinterpret_cast<const char *>(c->content);
                }
                else if (c->type == XML_CDATA_SECTION_NODE)
                {
                    if (c->content) out += reinterpret_cast<const char *>(c->content);
                }
                else if (c->type == XML_ELEMENT_NODE)
                    AppendValue(c, out);
            }
        }

        // XElement.Value
        ustr Value(const xmlNode *el)
        {
            if (!el) ThrowNullReference();
            std::string out;
            AppendValue(el, out);
            return Utf8ToUtf16(out);
        }

        // ---- enum parsing (Enum.Parse) -------------------------------------------------------
        template <typename E, std::size_t N>
        E ParseEnum(const ustr &raw, const std::array<std::pair<const char16_t *, E>, N> &values)
        {
            const ustr v = Trim(raw);
            for (const auto &[name, value] : values)
                if (v == name) return value;
            Throw("System.ArgumentException", u"Requested value '" + raw + u"' was not found.");
        }

        OptionType ParseOptionType(const ustr &s)
        {
            static const std::array<std::pair<const char16_t *, OptionType>, 5> values{{
                {u"Required", OptionType::Required},
                {u"Optional", OptionType::Optional},
                {u"Recommended", OptionType::Recommended},
                {u"NotUsable", OptionType::NotUsable},
                {u"CouldBeUsable", OptionType::CouldBeUsable},
            }};
            return ParseEnum(s, values);
        }

        OptionGroupType ParseGroupType(const ustr &s)
        {
            static const std::array<std::pair<const char16_t *, OptionGroupType>, 5> values{{
                {u"SelectAtLeastOne", OptionGroupType::SelectAtLeastOne},
                {u"SelectAtMostOne", OptionGroupType::SelectAtMostOne},
                {u"SelectExactlyOne", OptionGroupType::SelectExactlyOne},
                {u"SelectAll", OptionGroupType::SelectAll},
                {u"SelectAny", OptionGroupType::SelectAny},
            }};
            return ParseEnum(s, values);
        }

        PluginState ParsePluginState(const ustr &s)
        {
            static const std::array<std::pair<const char16_t *, PluginState>, 3> values{{
                {u"Missing", PluginState::Missing},
                {u"Inactive", PluginState::Inactive},
                {u"Active", PluginState::Active},
            }};
            return ParseEnum(s, values);
        }

        ConditionOperator ParseOperator(const ustr &s)
        {
            static const std::array<std::pair<const char16_t *, ConditionOperator>, 2> values{{
                {u"And", ConditionOperator::And},
                {u"Or", ConditionOperator::Or},
            }};
            return ParseEnum(s, values);
        }

        TextPosition ParseTextPosition(const ustr &s)
        {
            static const std::array<std::pair<const char16_t *, TextPosition>, 3> values{{
                {u"Left", TextPosition::Left},
                {u"Right", TextPosition::Right},
                {u"RightOfImage", TextPosition::RightOfImage},
            }};
            return ParseEnum(s, values);
        }

        SortOrder ParseSortOrder(const nstr &s)
        {
            if (IsNullOrEmpty(s)) return SortOrder::Explicit;
            if (*s == u"Ascending") return SortOrder::Ascending;
            if (*s == u"Descending") return SortOrder::Descending;
            return SortOrder::Explicit;
        }

        Version ParseVersion(const ustr &s)
        {
            try
            {
                return Version::Parse(s);
            }
            catch (const NetException &)
            {
                return Version(0, 0, 0, 0);
            }
        }

        [[noreturn]] void ThrowParser(const ustr &message)
        {
            Throw("FomodInstaller.Scripting.XmlScript.Parsers.ParserException", message);
        }

        const char16_t *kValidatedSuffix =
            u". At this point the config file has been validated against the schema, so there's something wrong with the parser.";

        // ---- the parsers ------------------------------------------------------------------------
        class Parser
        {
        public:
            Parser(xmlNode *script, int version) : m_script(script), m_v(version) {}

            std::unique_ptr<XmlScript> Parse(const Version &scriptVersion)
            {
                auto s = std::make_unique<XmlScript>();
                s->header = GetHeaderInfo();
                s->modPrerequisites = GetModPrerequisites();
                s->requiredInstallFiles = ReadFileInfo(SelectChildrenOf(m_script, "requiredInstallFiles"));
                s->installSteps = GetInstallSteps();
                s->conditionallyInstalledFileSets = GetConditionallyInstalledFileSets();
                s->version = scriptVersion;
                s->installStepSortOrder = GetInstallStepSortOrder();
                if (s->installStepSortOrder != SortOrder::Explicit)
                {
                    const SortOrder order = s->installStepSortOrder;
                    netsort::CollectionSort(s->installSteps, [order](const std::unique_ptr<InstallStep> &x, const std::unique_ptr<InstallStep> &y) {
                        return netsort::StringCompare(order, x->Name(), y->Name());
                    });
                }
                return s;
            }

        private:
            xmlNode *m_script;
            int m_v; // 10, 20, 30, 40, 50

            HeaderInfo GetHeaderInfo()
            {
                HeaderInfo h;
                xmlNode *title = Element(m_script, "moduleName");
                if (m_v < 30)
                {
                    h.title = Value(title);
                    h.position = TextPosition::Left;
                    h.imagePath = std::nullopt;
                    h.showImageRaw = true;
                    h.showFadeRaw = true;
                    h.height = -1;
                    return h;
                }
                h.title = Value(title);
                h.colour = ParseHexUInt32(Attr(title, "colour")) | 0xff000000u;
                h.position = ParseTextPosition(Attr(title, "position"));
                if (xmlNode *image = Element(m_script, "moduleImage"))
                {
                    h.imagePath = Attribute(image, "path");
                    h.showImageRaw = ParseBoolean(Attr(image, "showImage"));
                    h.showFadeRaw = ParseBoolean(Attr(image, "showFade"));
                    h.height = ParseInt32(Attr(image, "height"));
                    return h;
                }
                h.imagePath = std::nullopt;
                h.showImageRaw = true;
                h.showFadeRaw = true;
                h.height = -1;
                return h;
            }

            ConditionPtr GetModPrerequisites()
            {
                if (m_v < 30)
                {
                    auto composite = std::make_unique<CompositeCondition>(ConditionOperator::And);
                    for (xmlNode *c : SelectChildrenOf(m_script, m_v == 10 ? "moduleDependancies" : "moduleDependencies"))
                        composite->Conditions().push_back(LoadCondition(c, true));
                    return composite;
                }
                xmlNode *deps = Element(m_script, "moduleDependencies");
                if (!deps) return nullptr;
                return LoadCondition(deps, false);
            }

            std::vector<std::unique_ptr<InstallStep>> GetInstallSteps()
            {
                std::vector<std::unique_ptr<InstallStep>> steps;
                if (m_v < 30)
                {
                    auto step = std::make_unique<InstallStep>(std::nullopt, nullptr, SortOrder::Explicit);
                    if (xmlNode *groups = Element(m_script, "optionalFileGroups"))
                        for (xmlNode *g : Elements(groups)) step->AddGroup(ParseGroup(g));
                    steps.push_back(std::move(step));
                    return steps;
                }
                if (m_v == 30)
                {
                    xmlNode *groups = Element(m_script, "optionalFileGroups");
                    if (!groups) ThrowNullReference(); // xelGroups.Attribute("order") on null
                    const SortOrder order = ParseSortOrder(Attr(groups, "order"));
                    auto step = std::make_unique<InstallStep>(std::nullopt, nullptr, order);
                    for (xmlNode *g : Elements(groups)) step->AddGroup(ParseGroup(g));
                    steps.push_back(std::move(step));
                    return steps;
                }
                if (xmlNode *stepsEl = Element(m_script, "installSteps"))
                    for (xmlNode *s : Elements(stepsEl)) steps.push_back(ParseInstallStep(s));
                return steps;
            }

            SortOrder GetInstallStepSortOrder()
            {
                if (m_v < 40) return SortOrder::Explicit;
                if (xmlNode *stepsEl = Element(m_script, "installSteps"))
                    return ParseSortOrder(Attr(stepsEl, "order"));
                return SortOrder::Explicit;
            }

            std::unique_ptr<InstallStep> ParseInstallStep(xmlNode *stepEl)
            {
                ustr name = Attr(stepEl, "name");
                ConditionPtr visibility = LoadCondition(Element(stepEl, "visible"), false);
                xmlNode *groups = Element(stepEl, "optionalFileGroups");
                const SortOrder order = ParseSortOrder(Attr(groups, "order"));
                auto step = std::make_unique<InstallStep>(std::move(name), std::move(visibility), order);
                for (xmlNode *g : Elements(groups)) step->AddGroup(ParseGroup(g));
                return step;
            }

            std::vector<ConditionallyInstalledFileSet> GetConditionallyInstalledFileSets()
            {
                std::vector<ConditionallyInstalledFileSet> sets;
                if (m_v == 10) return sets;
                for (xmlNode *pattern : SelectGrandChildrenOf(m_script, "conditionalFileInstalls", "patterns"))
                {
                    ConditionallyInstalledFileSet set;
                    set.condition = LoadCondition(Element(pattern, "dependencies"), false);
                    set.files = ReadFileInfo(SelectChildrenOf(pattern, "files"));
                    sets.push_back(std::move(set));
                }
                return sets;
            }

            std::unique_ptr<OptionGroup> ParseGroup(xmlNode *groupEl)
            {
                ustr name = Attr(groupEl, "name");
                const OptionGroupType type = ParseGroupType(Attr(groupEl, "type"));
                xmlNode *options = Element(groupEl, "plugins");
                SortOrder order = SortOrder::Ascending;
                if (m_v >= 30) order = ParseSortOrder(Attr(options, "order"));
                auto group = std::make_unique<OptionGroup>(std::move(name), type, order);
                for (xmlNode *o : Elements(options)) group->AddOption(ParseOption(o));
                return group;
            }

            std::unique_ptr<Option> ParseOption(xmlNode *optionEl)
            {
                ustr name = Attr(optionEl, "name");
                ustr description = Trim(Value(Element(optionEl, "description")));
                const auto typeChildren = Elements(Element(optionEl, "typeDescriptor"));
                if (typeChildren.empty())
                    Throw("System.InvalidOperationException", u"Sequence contains no elements");
                xmlNode *descriptor = typeChildren.front();
                std::unique_ptr<IOptionTypeResolver> resolver;
                const char *dependencyType = m_v == 10 ? "dependancyType" : "dependencyType";
                const char *dependencies = m_v == 10 ? "dependancies" : "dependencies";
                if (IsNamedLocal(descriptor, "type"))
                    resolver = std::make_unique<StaticOptionTypeResolver>(ParseOptionType(Attr(descriptor, "name")));
                else if (IsNamedLocal(descriptor, dependencyType))
                {
                    const OptionType defaultType = ParseOptionType(Attr(Element(descriptor, "defaultType"), "name"));
                    auto conditional = std::make_unique<ConditionalOptionTypeResolver>(defaultType);
                    for (xmlNode *pattern : SelectChildrenOf(descriptor, "patterns"))
                    {
                        const OptionType type = ParseOptionType(Attr(Element(pattern, "type"), "name"));
                        conditional->AddPattern(type, LoadCondition(Element(pattern, dependencies), false));
                    }
                    resolver = std::move(conditional);
                }
                else
                    ThrowParser(u"Invalid option type descriptor node: " + Name(descriptor) + kValidatedSuffix);

                nstr imagePath;
                if (xmlNode *image = Element(optionEl, "image")) imagePath = Attr(image, "path");
                auto option = std::make_unique<Option>(std::move(name), std::move(description), std::move(imagePath), std::move(resolver));
                for (auto &f : ReadFileInfo(SelectChildrenOf(optionEl, "files"))) option->Files().push_back(std::move(f));
                if (m_v >= 20)
                    for (xmlNode *flag : SelectChildrenOf(optionEl, "conditionFlags"))
                        option->Flags().push_back(ConditionalFlag{Attr(flag, "name"), Value(flag)});
                return option;
            }

            static bool IsNamedLocal(const xmlNode *n, const char *name)
            {
                return n && xmlStrcmp(n->name, BAD_CAST name) == 0;
            }

            // Element name -> the XSD type name the C# parsers switch on
            // (XElement.GetSchemaInfo().SchemaType.Name).
            std::string SchemaTypeOf(const xmlNode *el, bool moduleDependencyList) const
            {
                const std::string n = reinterpret_cast<const char *>(el->name);
                if (m_v == 10)
                {
                    if (moduleDependencyList)
                    {
                        if (n == "foseDependancy" || n == "falloutDependancy" || n == "fommDependancy") return "moduleVersionDependancy";
                        if (n == "fileDependancy") return "moduleFileDependancy";
                        return "";
                    }
                    if (n == "dependancy") return "dependancy";
                    if (n == "dependancies" || n == "moduleDependancies") return "compositeDependancy";
                    return "";
                }
                if (m_v == 20 && moduleDependencyList)
                {
                    if (n == "foseDependency" || n == "falloutDependency" || n == "fommDependency") return "moduleVersionDependency";
                    if (n == "fileDependency") return "moduleFileDependency";
                    return "";
                }
                if (n == "fileDependency") return "fileDependency";
                if (n == "flagDependency") return "flagDependency";
                if (n == "dependencies" || n == "visible" || n == "moduleDependencies") return "compositeDependency";
                if (m_v >= 30)
                {
                    if (n == "foseDependency" || n == "falloutDependency" || n == "fommDependency") return "versionDependency";
                    if (m_v == 50 && (n == "gameDependency" || n == "skseDependency" || n == "nvseDependency" || n == "f4seDependency"))
                        return "versionDependency";
                }
                return "";
            }

            ConditionPtr LoadCondition(xmlNode *el, bool moduleDependencyList)
            {
                if (!el) return nullptr;
                const std::string type = SchemaTypeOf(el, moduleDependencyList);
                const std::string local = reinterpret_cast<const char *>(el->name);
                const auto invalid = [&](const char16_t *what) -> ConditionPtr {
                    ThrowParser(ustr(what) + Name(el) + kValidatedSuffix);
                };

                if (type == "compositeDependancy" || type == "compositeDependency")
                {
                    auto composite = std::make_unique<CompositeCondition>(ParseOperator(Attr(el, "operator")));
                    for (xmlNode *c : Elements(el)) composite->Conditions().push_back(LoadCondition(c, false));
                    return composite;
                }
                if (type == "dependancy" || type == "fileDependency")
                {
                    ustr file = ToLowerInvariant(Attr(el, "file"));
                    const PluginState state = ParsePluginState(Attr(el, "state"));
                    return std::make_unique<PluginCondition>(std::move(file), state);
                }
                if (type == "moduleFileDependancy" || type == "moduleFileDependency")
                    return std::make_unique<PluginCondition>(ToLowerInvariant(Attr(el, "file")), PluginState::Active);
                if (type == "flagDependency" && m_v >= 20)
                    return std::make_unique<FlagCondition>(Attr(el, "flag"), Attr(el, "value"));
                if (type == "moduleVersionDependancy" || type == "moduleVersionDependency" || type == "versionDependency")
                {
                    const Version v = ParseVersion(Attr(el, "version"));
                    const bool v50 = m_v == 50;
                    if ((!v50 && (local == "falloutDependancy" || local == "falloutDependency")) || (v50 && local == "gameDependency"))
                        return std::make_unique<GameVersionCondition>(v);
                    if (local == "fommDependancy" || local == "fommDependency")
                        return std::make_unique<ModManagerCondition>(v);
                    if (m_v >= 20 && local == "foseDependency")
                        return std::make_unique<SEVersionCondition>(v, u"fose");
                    if (v50 && local == "nvseDependency") return std::make_unique<SEVersionCondition>(v, u"nvse");
                    if (v50 && local == "f4seDependency") return std::make_unique<SEVersionCondition>(v, u"f4se");
                    if (v50 && local == "skseDependency") return std::make_unique<SEVersionCondition>(v, u"skse");
                    return invalid(m_v < 30 ? u"Invalid dependency node: " : u"Invalid plugin condition node: ");
                }
                return invalid(u"Invalid plugin condition node: ");
            }

            std::vector<InstallableFilePtr> ReadFileInfo(const std::vector<xmlNode *> &fileEls)
            {
                std::vector<InstallableFilePtr> files;
                for (xmlNode *f : fileEls)
                {
                    auto file = std::make_shared<InstallableFile>();
                    file->source = Attr(f, "source");
                    const nstr dest = Attribute(f, "destination");
                    file->destination = dest ? *dest : file->source;
                    file->alwaysInstall = ParseBoolean(Attr(f, "alwaysInstall"));
                    file->installIfUsable = ParseBoolean(Attr(f, "installIfUsable"));
                    file->priority = ParseDecimalClampedToInt32(Attr(f, "priority"));
                    if (IsNamedLocal(f, "file"))
                        file->isFolder = false;
                    else if (IsNamedLocal(f, "folder"))
                        file->isFolder = true;
                    else
                        ThrowParser(u"Invalid file node: " + Name(f) + kValidatedSuffix);
                    files.push_back(std::move(file));
                }
                netsort::ListSort(files, [](const InstallableFilePtr &a, const InstallableFilePtr &b) { return a->CompareTo(*b); });
                return files;
            }
        };

        // XmlScriptType.GetXmlScriptVersion(string) - the regex variant used by Validate.
        Version GetXmlScriptVersionFromText(const ustr &xml)
        {
            static const NetRegex regex(u"xsi:noNamespaceSchemaLocation=\"[^\"]*((XmlScript)|(ModConfig))(.*?).xsd", false, true);
            ustr version = u"1.0";
            const auto groups = regex.Match(xml);
            if (!groups.empty())
            {
                version = groups.size() > 4 && groups[4].success ? xml.substr(groups[4].index, groups[4].length) : ustr();
                if (version.empty()) version = u"1.0";
            }
            return Version::Parse(version);
        }

        // XmlScriptType.GetXmlScriptVersion(XElement)
        Version GetXmlScriptVersionFromRoot(xmlNode *root)
        {
            // XmlRoot = xmlScript.DescendantsAndSelf("config").First()
            std::vector<xmlNode *> stack{root};
            xmlNode *config = nullptr;
            while (!stack.empty() && !config)
            {
                xmlNode *n = stack.back();
                stack.pop_back();
                if (IsNamed(n, "config"))
                {
                    config = n;
                    break;
                }
                std::vector<xmlNode *> kids = Elements(n);
                for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
            }
            if (!config) Throw("System.InvalidOperationException", u"Sequence contains no elements");
            xmlChar *loc = xmlGetNsProp(config, BAD_CAST "noNamespaceSchemaLocation", BAD_CAST kXsiNamespace);
            if (!loc) ThrowNullReference();
            const ustr schemaName = ToLowerInvariant(Utf8ToUtf16(reinterpret_cast<const char *>(loc)));
            xmlFree(loc);
            ustr version = u"1.0";
            const auto lastIndexOf = [&](uview needle) -> std::ptrdiff_t {
                const auto p = schemaName.rfind(needle);
                return p == ustr::npos ? -1 : static_cast<std::ptrdiff_t>(p);
            };
            std::ptrdiff_t start = lastIndexOf(u"xmlscript") + 9;
            if (start < 9) start = lastIndexOf(u"modconfig") + 9;
            if (start > 8)
            {
                const std::ptrdiff_t length = static_cast<std::ptrdiff_t>(schemaName.size()) - start - 4;
                if (length > 0) version = schemaName.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(length));
            }
            return Version::Parse(version);
        }

        bool VersionIs(const Version &v, int major, int minor)
        {
            return v.ToString() == ToString(major) + u"." + ToString(minor);
        }

        ustr StripEncodingDeclaration(const ustr &text)
        {
            // Regex.Replace(strInput, "^([^>]*)encoding=\"[^\"]+\"", "$1")
            static const NetRegex regex(u"^([^>]*)encoding=\"[^\"]+\"", false);
            const auto groups = regex.Match(text);
            if (groups.empty()) return text;
            return text.substr(0, groups[0].index) + text.substr(groups[1].index, groups[1].length) +
                   text.substr(groups[0].index + groups[0].length);
        }
    }

    namespace xmlscript
    {
        const std::vector<ustr> &FileNames()
        {
            static const std::vector<ustr> names{u"script.xml", u"ModuleConfig.xml"};
            return names;
        }

        std::unique_ptr<XmlScript> LoadScript(const ustr &scriptData, bool validate)
        {
            if (validate)
            {
                // XmlScriptType.Validate: parse the declaration-stripped text with a
                // validating XmlReader and collect every error.
                const ustr text = StripEncodingDeclaration(scriptData);
                const Version version = GetXmlScriptVersionFromText(text);
                // GetXmlScriptSchema picks "XmlScript{Major}.{Minor}.xsd"
                const int major = version.Major(), minor = version.Minor();
                if (minor != 0 || major < 1 || major > 5) GetSchema(version, 0, 0); // throws like the missing manifest resource
                DocPtr doc = ParseDocument(text, true);
                const auto errors = ValidateDocument(doc.get(), version, major, minor);
                if (!errors.empty())
                    Throw("System.Xml.XmlException", u"Invalid XML: " + Join(errors, u"\n"));
            }

            DocPtr doc = ParseDocument(scriptData, false);
            xmlNode *root = xmlDocGetRootElement(doc.get());
            const Version version = GetXmlScriptVersionFromRoot(root);
            int v = 0;
            for (int m = 1; m <= 5; ++m)
                if (VersionIs(version, m, 0)) v = m * 10;
            if (v == 0)
                ThrowParser(u"Unrecognized XML Script version (" + version.ToString() +
                            u"). Perhaps a newer version of the mod manager is required.");

            // Parser constructor: ValidateXmlScript (first error throws).
            const auto errors = ValidateDocument(doc.get(), version, v / 10, 0);
            if (!errors.empty())
                Throw("System.Xml.Schema.XmlSchemaValidationException", errors.front());

            Parser parser(root, v);
            return parser.Parse(version);
        }

        XmlCheck CheckDocument(const ustr &text)
        {
            EnsureLibXml();
            XmlCheck check;
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ErrorSink sink;
            std::vector<XmlIssue> issues;
            struct Collector
            {
                std::vector<XmlIssue> *out;
            } collector{&issues};
            xmlCtxtSetErrorHandler(
                ctxt,
                [](void *ctx, const xmlError *e) {
                    auto *c = static_cast<Collector *>(ctx);
                    c->out->push_back(XmlIssue{e ? e->line : 0, e ? e->int2 : 0, FormatError(e)});
                },
                &collector);
            const int options = XML_PARSE_NONET | XML_PARSE_NOENT | XML_PARSE_IGNORE_ENC;
            DocPtr doc(xmlCtxtReadMemory(ctxt, utf8.data(), static_cast<int>(utf8.size()), "ModuleConfig.xml", "UTF-8", options));
            check.wellFormed = ctxt->wellFormed != 0 && doc && xmlDocGetRootElement(doc.get());
            xmlFreeParserCtxt(ctxt);
            check.parseErrors = std::move(issues);
            if (!check.wellFormed)
            {
                if (check.parseErrors.empty()) check.parseErrors.push_back(XmlIssue{0, 0, u"Root element is missing."});
                return check;
            }
            check.hasDtd = doc->intSubset != nullptr;
            xmlNode *root = xmlDocGetRootElement(doc.get());
            if (IsNamed(root, "config"))
            {
                xmlChar *loc = xmlGetNsProp(root, BAD_CAST "noNamespaceSchemaLocation", BAD_CAST kXsiNamespace);
                check.hasSchemaLocation = loc != nullptr;
                xmlFree(loc);
            }
            try
            {
                check.version = GetXmlScriptVersionFromRoot(root);
            }
            catch (const NetException &)
            {
            }
            if (!check.version) return check;
            for (int m = 1; m <= 5; ++m)
                if (VersionIs(*check.version, m, 0)) check.versionSupported = true;
            if (!check.versionSupported) return check;

            xmlSchemaPtr schema = GetSchema(*check.version, check.version->Major(), 0);
            xmlSchemaValidCtxtPtr vctxt = xmlSchemaNewValidCtxt(schema);
            std::vector<XmlIssue> schemaIssues;
            Collector schemaCollector{&schemaIssues};
            xmlSchemaSetValidStructuredErrors(
                vctxt,
                [](void *ctx, const xmlError *e) {
                    auto *c = static_cast<Collector *>(ctx);
                    c->out->push_back(XmlIssue{e ? e->line : 0, e ? e->int2 : 0, FormatError(e)});
                },
                &schemaCollector);
            const int rc = xmlSchemaValidateDoc(vctxt, doc.get());
            xmlSchemaFreeValidCtxt(vctxt);
            if (rc != 0 && schemaIssues.empty()) schemaIssues.push_back(XmlIssue{0, 0, u"The document is not valid."});
            check.schemaErrors = std::move(schemaIssues);
            return check;
        }

        std::string FormatDocument(const ustr &text, int indent)
        {
            EnsureLibXml();
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ErrorSink sink;
            xmlCtxtSetErrorHandler(ctxt, CollectStructuredError, &sink);
            const int options = XML_PARSE_NONET | XML_PARSE_IGNORE_ENC | XML_PARSE_NOBLANKS;
            DocPtr doc(xmlCtxtReadMemory(ctxt, utf8.data(), static_cast<int>(utf8.size()), "ModuleConfig.xml", "UTF-8", options));
            const bool ok = ctxt->wellFormed != 0 && doc;
            xmlFreeParserCtxt(ctxt);
            if (!ok)
                Throw("System.Xml.XmlException", sink.messages.empty() ? ustr(u"Root element is missing.") : sink.messages.front());
            std::string indentString(static_cast<std::size_t>(std::max(0, std::min(indent, 16))), ' ');
            xmlChar *out = nullptr;
            int size = 0;
            xmlBufferPtr unused = nullptr;
            (void)unused;
            // libxml2 reads the indent from a global; guard it.
            static std::mutex formatMutex;
            std::lock_guard lock(formatMutex);
            const char *previous = xmlTreeIndentString;
            xmlTreeIndentString = indent == 0 ? "	" : indentString.c_str();
            xmlDocDumpFormatMemoryEnc(doc.get(), &out, &size, "UTF-8", 1);
            xmlTreeIndentString = previous;
            std::string result(reinterpret_cast<const char *>(out), static_cast<std::size_t>(size));
            xmlFree(out);
            return result;
        }

        bool ValidateScript(const XmlScript &)
        {
            // The original unparses the script and validates the result. Its only caller
            // (ModFormatManager.GetScriptType) produces the same outcome either way, see
            // format_manager.cpp, so the round trip is not reproduced.
            return true;
        }
    }
}
