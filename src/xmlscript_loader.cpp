// XmlScriptType.LoadScript / Validate / GetXmlScriptVersion and Parser10..Parser50.
//
// The C# code parses with XElement, validates against the embedded XSD (which also fills
// in schema default attribute values) and then reads the tree. libxml2 provides the same:
// XML_SCHEMA_VAL_VC_I_CREATE inserts defaulted attributes during validation.
#include "netsort.hpp"
#include "regex.hpp"
#include "xmlscript.hpp"

#include <libxml/SAX2.h>
#include <libxml/parser.h>
#include <libxml/xmlsave.h>
#include <libxml/tree.h>
#include <libxml/xmlschemas.h>

#include <array>
#include <map>
#include <unordered_map>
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

        void CollectStructuredError(void *ctx, const xmlError *e)
        {
            // Warnings (e.g. an unloadable external DTD) are not errors in System.Xml either.
            if (e && e->level == XML_ERR_WARNING) return;
            auto *sink = static_cast<ErrorSink *>(ctx);
            ustr text = FormatError(e);
            if (e && e->line > 0)
                text += u" (Line " + ToString(e->line) + u", Pos " + ToString(e->int2) + u")";
            sink->messages.push_back(std::move(text));
        }

        // ---- the XML declaration, as System.Xml reads it -------------------------------------
        struct XmlDeclaration
        {
            std::optional<ustr> version, encoding;
            std::size_t versionPos = 0, encodingPos = 0; // 1-based column of the value
            std::size_t end = 0;                         // index just past "?>"
        };

        bool IsXmlSpace(char16_t c) { return c == u' ' || c == u'\t' || c == u'\r' || c == u'\n'; }

        std::optional<XmlDeclaration> ReadXmlDeclaration(uview t)
        {
            if (t.size() < 6 || t.substr(0, 5) != u"<?xml" || !IsXmlSpace(t[5])) return std::nullopt;
            XmlDeclaration d;
            std::size_t i = 5;
            while (true)
            {
                while (i < t.size() && IsXmlSpace(t[i])) ++i;
                if (i + 1 < t.size() && t[i] == u'?' && t[i + 1] == u'>')
                {
                    d.end = i + 2;
                    return d;
                }
                const std::size_t nameStart = i;
                while (i < t.size() && ((t[i] >= u'a' && t[i] <= u'z') || (t[i] >= u'A' && t[i] <= u'Z'))) ++i;
                const uview name = t.substr(nameStart, i - nameStart);
                while (i < t.size() && IsXmlSpace(t[i])) ++i;
                if (name.empty() || i >= t.size() || t[i] != u'=') return std::nullopt;
                ++i;
                while (i < t.size() && IsXmlSpace(t[i])) ++i;
                if (i >= t.size() || (t[i] != u'"' && t[i] != u'\'')) return std::nullopt;
                const char16_t quote = t[i++];
                const std::size_t valueStart = i;
                while (i < t.size() && t[i] != quote) ++i;
                if (i >= t.size()) return std::nullopt;
                const ustr value(t.substr(valueStart, i - valueStart));
                ++i;
                if (name == u"version") d.version = value, d.versionPos = valueStart + 1;
                else if (name == u"encoding") d.encoding = value, d.encodingPos = valueStart + 1;
            }
        }

        // XmlTextReader accepts only version 1.0.
        void CheckXmlVersion(const std::optional<XmlDeclaration> &decl)
        {
            if (decl && decl->version && *decl->version != u"1.0")
                Throw("System.Xml.XmlException", u"Version number '" + *decl->version + u"' is invalid. Line 1, position " +
                                                     ToString(static_cast<int>(decl->versionPos)) + u".");
        }

        // XmlScriptType.Validate reads the script from a UTF-16 (big-endian, BOM) stream, and its
        // regex only strips encoding="..." in double quotes. A declaration that survives makes
        // XmlTextReader switch encodings: the UTF-16 names keep the stream as it is, any other
        // encoding it knows garbles the rest (an invalid character right after the declaration),
        // and a name it does not know fails.
        void CheckDeclaredEncodingOnUtf16Stream(const std::optional<XmlDeclaration> &decl)
        {
            if (!decl || !decl->encoding) return;
            const ustr name = ToLowerInvariant(*decl->encoding);
            static const char16_t *keep[] = {u"ucs-2", u"utf-16", u"iso-10646-ucs-2", u"ucs-4", u"utf-16be", u"unicodefffe"};
            for (const char16_t *k : keep)
                if (name == k) return;
            // Encoding.GetEncoding with InvariantGlobalization and no code page provider
            static const char16_t *known[] = {
                u"ansi_x3.4-1968", u"ansi_x3.4-1986", u"ascii", u"cp367", u"cp819", u"csascii", u"csisolatin1", u"ibm367",
                u"ibm819", u"iso-8859-1", u"iso-ir-100", u"iso-ir-6", u"iso646-us", u"iso8859-1", u"iso_646.irv:1991",
                u"iso_8859-1", u"iso_8859-1:1987", u"l1", u"latin1", u"unicode", u"unicode-1-1-utf-8", u"unicode-2-0-utf-8",
                u"us", u"us-ascii", u"utf-16le", u"utf-32", u"utf-32be", u"utf-32le", u"utf-8", u"x-unicode-1-1-utf-8",
                u"x-unicode-2-0-utf-8"};
            for (const char16_t *k : known)
                if (name == k)
                    Throw("System.Xml.XmlException", u"'.', hexadecimal value 0x00, is an invalid character. Line 1, position " +
                                                         ToString(static_cast<int>(decl->end + 1)) + u".");
            Throw("System.Xml.XmlException",
                  u"System does not support '" + *decl->encoding + u"' encoding. Line 1, position " +
                      ToString(static_cast<int>(decl->encodingPos)) + u".",
                  "System.ArgumentException",
                  u"'" + *decl->encoding + u"' is not a supported encoding name. For information on defining a custom encoding, see "
                                           u"the documentation for the Encoding.RegisterProvider method. (Parameter 'name')");
        }

        // ---- parsing ---------------------------------------------------------------------
        // Nothing is ever loaded from outside the text: no external entities or DTDs, no
        // catalogs, no network. (System.Xml has no resolver here either: an external entity
        // expands to nothing.)
        xmlParserErrors RefuseResource(void *, const char *, const char *, xmlResourceType, xmlParserInputFlags, xmlParserInput **out)
        {
            *out = nullptr;
            return XML_IO_EACCES;
        }

        constexpr int kSafeOptions = XML_PARSE_NONET | XML_PARSE_NO_XXE | XML_PARSE_NO_SYS_CATALOG | XML_PARSE_IGNORE_ENC |
                                     XML_PARSE_HUGE | XML_PARSE_BIG_LINES;

        // Entity expansion is limited like XElement.Parse does it
        // (XmlReaderSettings.MaxCharactersFromEntities = 10,000,000), by counting before
        // expanding (EntityExpansionExceeds), so libxml2's own ratio-based guard is lifted.
        constexpr std::uint64_t kMaxCharactersFromEntities = 10000000;

        xmlDoc *SafeRead(xmlParserCtxtPtr ctxt, const std::string &utf8, int extraOptions)
        {
            xmlCtxtSetResourceLoader(ctxt, RefuseResource, nullptr);
            xmlCtxtSetMaxAmplification(ctxt, 1u << 30);
            return xmlCtxtReadMemory(ctxt, utf8.data(), static_cast<int>(utf8.size()), "ModuleConfig.xml", "UTF-8",
                                     kSafeOptions | extraOptions);
        }

        // UTF-16 length of UTF-8 text
        std::uint64_t Utf16Length(const xmlChar *s)
        {
            std::uint64_t n = 0;
            for (; s && *s; ++s)
            {
                if ((*s & 0xC0) != 0x80) ++n;
                if ((*s & 0xF8) == 0xF0) ++n; // a surrogate pair
            }
            return n;
        }

        // Characters an entity's expansion reads: its own text, and each nested expansion.
        struct EntityCounter
        {
            xmlDoc *doc;
            std::map<std::string, std::uint64_t> memo;
            std::vector<std::string> active;

            static std::uint64_t Add(std::uint64_t a, std::uint64_t b)
            {
                return std::min(a + b, kMaxCharactersFromEntities + 1);
            }

            std::uint64_t Expansion(const xmlChar *name)
            {
                const std::string key = reinterpret_cast<const char *>(name);
                if (const auto it = memo.find(key); it != memo.end()) return it->second;
                xmlEntity *e = xmlGetDocEntity(doc, name);
                // predefined entities are character references; external ones are never loaded
                if (!e || e->etype != XML_INTERNAL_GENERAL_ENTITY || !e->content) return 0;
                if (std::find(active.begin(), active.end(), key) != active.end()) return 0; // a loop fails the parse anyway
                active.push_back(key);
                std::uint64_t total = Utf16Length(e->content);
                for (const xmlChar *p = e->content; *p && total <= kMaxCharactersFromEntities; ++p)
                {
                    if (*p != '&' || p[1] == '#') continue;
                    const xmlChar *end = p + 1;
                    while (*end && *end != ';') ++end;
                    if (!*end) break;
                    const std::string ref(reinterpret_cast<const char *>(p + 1), static_cast<std::size_t>(end - p - 1));
                    total = Add(total, Expansion(BAD_CAST ref.c_str()));
                    p = end;
                }
                active.pop_back();
                memo[key] = total;
                return total;
            }
        };

        // True when expanding the document's entity references would read more than
        // MaxCharactersFromEntities characters. The document was parsed without substitution.
        bool EntityExpansionExceeds(xmlDoc *doc)
        {
            EntityCounter counter{doc, {}, {}};
            std::uint64_t total = 0;
            std::vector<xmlNode *> stack{doc->children};
            while (!stack.empty() && total <= kMaxCharactersFromEntities)
            {
                xmlNode *n = stack.back();
                stack.pop_back();
                for (; n; n = n->next)
                {
                    if (n->type == XML_DTD_NODE) continue;
                    if (n->type == XML_ENTITY_REF_NODE) total = EntityCounter::Add(total, counter.Expansion(n->name));
                    if (n->type == XML_ELEMENT_NODE)
                    {
                        for (xmlAttr *a = n->properties; a; a = a->next) stack.push_back(a->children);
                        stack.push_back(n->children);
                    }
                }
            }
            return total > kMaxCharactersFromEntities;
        }

        bool DeclaresEntities(const xmlDoc *doc)
        {
            return doc && doc->intSubset && doc->intSubset->entities;
        }

        const char16_t *kEntityLimitMessage =
            u"The input document has exceeded a limit set by MaxCharactersFromEntities.";

        // libxml2 keeps at most 65535 in a node's line field (with XML_PARSE_BIG_LINES it then
        // borrows a neighbour's line), so the line of each element is recorded as it is parsed.
        using LineMap = std::unordered_map<const xmlNode *, int>;

        void StartElementRecordingLine(void *ctx, const xmlChar *localname, const xmlChar *prefix, const xmlChar *uri, int nbNamespaces,
                                       const xmlChar **namespaces, int nbAttributes, int nbDefaulted, const xmlChar **attributes)
        {
            xmlSAX2StartElementNs(ctx, localname, prefix, uri, nbNamespaces, namespaces, nbAttributes, nbDefaulted, attributes);
            auto *ctxt = static_cast<xmlParserCtxtPtr>(ctx);
            if (ctxt->node && ctxt->input) (*static_cast<LineMap *>(ctxt->_private))[ctxt->node] = ctxt->input->line;
        }

        // For the validator's own walk: the line goes in the element's _private.
        void StartElementStoringLine(void *ctx, const xmlChar *localname, const xmlChar *prefix, const xmlChar *uri, int nbNamespaces,
                                     const xmlChar **namespaces, int nbAttributes, int nbDefaulted, const xmlChar **attributes)
        {
            xmlSAX2StartElementNs(ctx, localname, prefix, uri, nbNamespaces, namespaces, nbAttributes, nbDefaulted, attributes);
            auto *ctxt = static_cast<xmlParserCtxtPtr>(ctx);
            if (ctxt->node && ctxt->input) ctxt->node->_private = reinterpret_cast<void *>(static_cast<std::intptr_t>(ctxt->input->line));
        }

        int LineOf(const xmlError *e, const LineMap &lines)
        {
            if (!e) return 0;
            const auto *n = static_cast<const xmlNode *>(e->node);
            if (n && n->type == XML_ATTRIBUTE_NODE) n = n->parent;
            if (n)
                if (const auto it = lines.find(n); it != lines.end()) return it->second;
            return e->line;
        }

        // DtdProcessing.Prohibit: the reader fails at the DOCTYPE, before reading any of it.
        void StopAtDoctype(void *ctx, const xmlChar *, const xmlChar *, const xmlChar *)
        {
            auto *ctxt = static_cast<xmlParserCtxtPtr>(ctx);
            *static_cast<bool *>(ctxt->_private) = true;
            xmlStopParser(ctxt);
        }

        // Parses the document like XElement.Parse(string) (DTD processing on: internal
        // entities are expanded and ATTLIST defaults applied), or, with prohibitDtd, like the
        // validating XmlReader of XmlScriptType.Validate. The text is already decoded, so the
        // encoding declaration is ignored, except on Validate's UTF-16 stream.
        DocPtr ParseDocument(const ustr &text, bool validating)
        {
            EnsureLibXml();
            const auto decl = ReadXmlDeclaration(text);
            CheckXmlVersion(decl);
            if (validating) CheckDeclaredEncodingOnUtf16Stream(decl);
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ErrorSink sink;
            xmlCtxtSetErrorHandler(ctxt, CollectStructuredError, &sink);
            bool sawDoctype = false;
            if (validating)
            {
                ctxt->_private = &sawDoctype;
                ctxt->sax->internalSubset = StopAtDoctype;
            }
            // No XML_PARSE_NOERROR: it would also silence the structured handler. Entities are
            // counted first and only then substituted (see EntityExpansionExceeds).
            xmlDoc *doc = SafeRead(ctxt, utf8, XML_PARSE_DTDATTR);
            bool wellFormed = ctxt->wellFormed != 0;
            if (doc && wellFormed && !sawDoctype && DeclaresEntities(doc))
            {
                const bool exceeds = EntityExpansionExceeds(doc);
                xmlFreeDoc(doc);
                doc = nullptr;
                if (exceeds)
                {
                    xmlFreeParserCtxt(ctxt);
                    Throw("System.Xml.XmlException", kEntityLimitMessage);
                }
                sink.messages.clear();
                doc = SafeRead(ctxt, utf8, XML_PARSE_NOENT | XML_PARSE_DTDATTR);
                wellFormed = ctxt->wellFormed != 0;
            }
            xmlFreeParserCtxt(ctxt);
            DocPtr result(doc);
            if (sawDoctype)
                Throw("System.Xml.XmlException",
                      u"For security reasons DTD is prohibited in this XML document. To enable DTD processing set the "
                      u"DtdProcessing property on XmlReaderSettings to Parse and pass the settings into XmlReader.Create method.");
            if (!doc || !wellFormed)
            {
                ustr message = sink.messages.empty() ? ustr(u"Root element is missing.") : sink.messages.front();
                Throw("System.Xml.XmlException", message);
            }
            if (!xmlDocGetRootElement(doc))
                Throw("System.Xml.XmlException", u"Root element is missing.");
            return result;
        }

        // System.Xml's schema validation always allows the xml: attributes (xml.xsd), which the
        // XmlScript schemas do not declare. They are taken off before libxml2 validates; an
        // element's xml:space is kept in _private for XElement.Value's whitespace rules.
        const char *kXmlNamespace = "http://www.w3.org/XML/1998/namespace";
        char kSpacePreserve, kSpaceDefault;

        void TakeXmlAttributes(xmlNode *n)
        {
            for (; n; n = n->next)
            {
                if (n->type != XML_ELEMENT_NODE) continue;
                for (xmlAttr *a = n->properties; a;)
                {
                    xmlAttr *next = a->next;
                    if (a->ns && a->ns->href && xmlStrcmp(a->ns->href, BAD_CAST kXmlNamespace) == 0)
                    {
                        xmlChar *v = xmlNodeListGetString(n->doc, a->children, 1);
                        const std::string value = v ? reinterpret_cast<const char *>(v) : "";
                        xmlFree(v);
                        const std::string name = reinterpret_cast<const char *>(a->name);
                        bool known = name == "lang" || name == "base" || name == "id";
                        if (name == "space" && (value == "preserve" || value == "default"))
                        {
                            n->_private = value == "preserve" ? &kSpacePreserve : &kSpaceDefault;
                            known = true;
                        }
                        if (known) xmlRemoveProp(a);
                    }
                    a = next;
                }
                TakeXmlAttributes(n->children);
            }
        }

        bool SpacePreserved(const xmlNode *n)
        {
            for (; n && n->type == XML_ELEMENT_NODE; n = n->parent)
                if (n->_private) return n->_private == &kSpacePreserve;
            return false;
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
            TakeXmlAttributes(doc->children);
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
                    // XElement.Parse drops insignificant (whitespace-only) text nodes; under
                    // xml:space="preserve" they are significant.
                    if (!IsXmlWhitespaceOnly(c->content) || SpacePreserved(n))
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
            LineMap lines;
            ctxt->_private = &lines;
            ctxt->sax->startElementNs = StartElementRecordingLine;
            struct Collector
            {
                std::vector<XmlIssue> *out;
                const LineMap *lines;
            } collector{&issues, &lines};
            xmlCtxtSetErrorHandler(
                ctxt,
                [](void *ctx, const xmlError *e) {
                    if (e && e->level == XML_ERR_WARNING) return; // a warning is not a FOMOD010 error
                    auto *c = static_cast<Collector *>(ctx);
                    c->out->push_back(XmlIssue{e ? e->line : 0, e ? e->int2 : 0, FormatError(e)});
                },
                &collector);
            DocPtr doc(SafeRead(ctxt, utf8, XML_PARSE_DTDATTR));
            check.wellFormed = ctxt->wellFormed != 0 && doc && xmlDocGetRootElement(doc.get());
            if (check.wellFormed && DeclaresEntities(doc.get()))
            {
                if (EntityExpansionExceeds(doc.get()))
                {
                    xmlFreeParserCtxt(ctxt);
                    check.wellFormed = false;
                    check.parseErrors.push_back(XmlIssue{0, 0, ustr(kEntityLimitMessage) + u" The installer rejects the script."});
                    return check;
                }
                issues.clear();
                doc.reset();
                lines.clear();
                doc.reset(SafeRead(ctxt, utf8, XML_PARSE_NOENT | XML_PARSE_DTDATTR));
                check.wellFormed = ctxt->wellFormed != 0 && doc && xmlDocGetRootElement(doc.get());
            }
            xmlFreeParserCtxt(ctxt);
            // the installer rejects any XML version but 1.0, which libxml2 only warns about
            const auto decl = ReadXmlDeclaration(text);
            if (decl && decl->version && *decl->version != u"1.0")
                issues.insert(issues.begin(), XmlIssue{1, static_cast<int>(decl->versionPos),
                                                       u"XML version '" + *decl->version + u"' is not supported: only 1.0 is."});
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

            TakeXmlAttributes(doc->children);
            xmlSchemaPtr schema = GetSchema(*check.version, check.version->Major(), 0);
            xmlSchemaValidCtxtPtr vctxt = xmlSchemaNewValidCtxt(schema);
            std::vector<XmlIssue> schemaIssues;
            Collector schemaCollector{&schemaIssues, &lines};
            xmlSchemaSetValidStructuredErrors(
                vctxt,
                [](void *ctx, const xmlError *e) {
                    auto *c = static_cast<Collector *>(ctx);
                    c->out->push_back(XmlIssue{LineOf(e, *c->lines), e ? e->int2 : 0, FormatError(e)});
                },
                &schemaCollector);
            const int rc = xmlSchemaValidateDoc(vctxt, doc.get());
            xmlSchemaFreeValidCtxt(vctxt);
            if (rc != 0 && schemaIssues.empty()) schemaIssues.push_back(XmlIssue{0, 0, u"The document is not valid."});
            check.schemaErrors = std::move(schemaIssues);
            return check;
        }

        xmlDoc *ParseForInspection(const ustr &text)
        {
            EnsureLibXml();
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ctxt->sax->startElementNs = StartElementStoringLine;
            xmlDoc *doc = SafeRead(ctxt, utf8, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
            const bool wellFormed = ctxt->wellFormed != 0;
            xmlFreeParserCtxt(ctxt);
            if (doc && !wellFormed)
            {
                xmlFreeDoc(doc);
                doc = nullptr;
            }
            return doc;
        }

        xmlDoc *ParseAsLoaded(const ustr &text)
        {
            DocPtr doc = ParseDocument(text, false);
            TakeXmlAttributes(xmlDocGetRootElement(doc.get()));
            return doc.release();
        }

        ustr ElementValue(const xmlNode *el)
        {
            return Value(el);
        }

        std::string FormatDocument(const ustr &text, int indent)
        {
            EnsureLibXml();
            const std::string utf8 = Utf16ToUtf8(text);
            xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
            if (!ctxt) throw std::bad_alloc();
            ErrorSink sink;
            xmlCtxtSetErrorHandler(ctxt, CollectStructuredError, &sink);
            DocPtr doc(SafeRead(ctxt, utf8, XML_PARSE_NOBLANKS));
            const bool ok = ctxt->wellFormed != 0 && doc;
            xmlFreeParserCtxt(ctxt);
            if (!ok)
                Throw("System.Xml.XmlException", sink.messages.empty() ? ustr(u"Root element is missing.") : sink.messages.front());
            const std::string indentString =
                indent == 0 ? std::string("\t") : std::string(static_cast<std::size_t>(std::clamp(indent, 0, 16)), ' ');
            xmlBufferPtr buffer = xmlBufferCreate();
            if (!buffer) throw std::bad_alloc();
            xmlSaveCtxtPtr save = xmlSaveToBuffer(buffer, "UTF-8", XML_SAVE_FORMAT);
            if (!save)
            {
                xmlBufferFree(buffer);
                throw std::bad_alloc();
            }
            xmlSaveSetIndentString(save, indentString.c_str());
            xmlSaveDoc(save, doc.get());
            xmlSaveClose(save);
            std::string result(reinterpret_cast<const char *>(xmlBufferContent(buffer)), static_cast<std::size_t>(xmlBufferLength(buffer)));
            xmlBufferFree(buffer);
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
