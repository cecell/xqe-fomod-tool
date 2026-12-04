#include "validator.hpp"

#include "delegates.hpp"
#include "dotnet.hpp"
#include "installer.hpp"
#include "json.hpp"
#include "mod.hpp"
#include "xmlscript.hpp"

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <map>
#include <set>

namespace fomod
{
    const char16_t *ToString(Severity s)
    {
        switch (s)
        {
        case Severity::Error: return u"error";
        case Severity::Warning: return u"warning";
        case Severity::Info: return u"info";
        }
        return u"";
    }

    int ValidationReport::Count(Severity s) const
    {
        int n = 0;
        for (const auto &d : diagnostics)
            if (d.severity == s) ++n;
        return n;
    }

    namespace
    {
        struct Sink
        {
            std::vector<Diagnostic> &out;
            ustr file;

            void Add(Severity s, const char *code, ustr message, int line = 0, int column = 0)
            {
                out.push_back(Diagnostic{s, FromAscii(code), std::move(message), file, line, column});
            }
        };

        // ---- encoding ---------------------------------------------------------------------
        ustr DeclaredEncoding(const ustr &text)
        {
            if (!StartsWith(text, u"<?xml")) return ustr();
            const auto end = text.find(u"?>");
            const ustr decl = text.substr(0, end == ustr::npos ? text.size() : end);
            const auto pos = decl.find(u"encoding");
            if (pos == ustr::npos) return ustr();
            auto q = decl.find_first_of(u"\"'", pos);
            if (q == ustr::npos) return ustr();
            const char16_t quote = decl[q];
            const auto q2 = decl.find(quote, q + 1);
            if (q2 == ustr::npos) return ustr();
            return decl.substr(q + 1, q2 - q - 1);
        }

        void CheckEncoding(const std::vector<std::uint8_t> &b, const ustr &text, Sink &sink)
        {
            ustr detected = u"UTF-8";
            std::size_t start = 0;
            bool bom = false;
            if (b.size() >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE)))
            {
                detected = u"UTF-16";
                bom = true;
            }
            else if (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF)
            {
                start = 3;
                bom = true;
            }
            if (detected == u"UTF-8")
            {
                const std::string_view sv(reinterpret_cast<const char *>(b.data()) + start, b.size() - start);
                const bool hadReplacementAlready = sv.find("\xEF\xBF\xBD") != std::string_view::npos;
                if (!hadReplacementAlready && Utf8ToUtf16(sv).find(u'�') != ustr::npos)
                    sink.Add(Severity::Warning, "FOMOD016",
                             u"The file is not valid UTF-8 and has no byte order mark. The installer decodes it as UTF-8, so "
                             u"non-ASCII characters (often Windows-1252 text) become U+FFFD replacement characters. Re-save it as UTF-8.");
            }
            const ustr declared = DeclaredEncoding(text);
            if (!declared.empty())
            {
                const ustr d = ToLowerInvariant(declared);
                const bool declaredUtf16 = d == u"utf-16" || d == u"utf-16le" || d == u"utf-16be" || d == u"unicode";
                const bool declaredUtf8 = d == u"utf-8" || d == u"utf8";
                if ((detected == u"UTF-8" && !declaredUtf8) || (detected == u"UTF-16" && !declaredUtf16))
                    sink.Add(Severity::Warning, "FOMOD017",
                             u"The XML declaration says encoding=\"" + declared + u"\" but the content is decoded as " + detected +
                                 (bom ? u" (byte order mark)" : u" (no byte order mark)") +
                                 u". The installer ignores the declaration; other tools may not.",
                             1, 1);
            }
        }

        // ---- style rules ----------------------------------------------------------------------
        void LintText(const ustr &text, Sink &sink)
        {
            if (!StartsWith(text, u"<?xml"))
                sink.Add(Severity::Info, "LINT004", u"No XML declaration (<?xml version=\"1.0\" encoding=\"UTF-8\"?>).", 1, 1);
            int line = 1, crlf = 0, lf = 0, firstTrailing = 0, trailingCount = 0, firstTabIndent = 0, firstSpaceIndent = 0;
            std::size_t i = 0;
            while (i <= text.size())
            {
                std::size_t end = text.find(u'\n', i);
                const bool last = end == ustr::npos;
                if (last) end = text.size();
                std::size_t contentEnd = end;
                if (!last)
                {
                    if (contentEnd > i && text[contentEnd - 1] == u'\r')
                    {
                        --contentEnd;
                        ++crlf;
                    }
                    else
                        ++lf;
                }
                const uview content(text.data() + i, contentEnd - i);
                if (!content.empty() && (content.back() == u' ' || content.back() == u'\t'))
                {
                    if (!firstTrailing) firstTrailing = line;
                    ++trailingCount;
                }
                if (!content.empty() && Trim(content).size() > 0)
                {
                    if (content[0] == u'\t' && !firstTabIndent) firstTabIndent = line;
                    if (content[0] == u' ' && !firstSpaceIndent) firstSpaceIndent = line;
                }
                if (last) break;
                i = end + 1;
                ++line;
            }
            if (crlf && lf)
                sink.Add(Severity::Info, "LINT001",
                         u"Mixed line endings: " + ToString(crlf) + u" CRLF and " + ToString(lf) + u" LF lines.");
            if (trailingCount)
                sink.Add(Severity::Info, "LINT002", ToString(trailingCount) + u" line(s) end with trailing whitespace.", firstTrailing, 1);
            if (firstTabIndent && firstSpaceIndent)
                sink.Add(Severity::Info, "LINT003", u"Indentation mixes tabs and spaces.", std::max(firstTabIndent, firstSpaceIndent), 1);
        }

        // ---- DOM helpers ----------------------------------------------------------------------
        struct DocDeleter
        {
            void operator()(xmlDoc *d) const { xmlFreeDoc(d); }
        };
        using DocPtr = std::unique_ptr<xmlDoc, DocDeleter>;

        DocPtr ParseForWalk(const ustr &text)
        {
            const std::string utf8 = Utf16ToUtf8(text);
            return DocPtr(xmlReadMemory(utf8.data(), static_cast<int>(utf8.size()), "ModuleConfig.xml", "UTF-8",
                                        XML_PARSE_NONET | XML_PARSE_IGNORE_ENC | XML_PARSE_NOERROR | XML_PARSE_NOWARNING |
                                            XML_PARSE_BIG_LINES));
        }

        bool Is(const xmlNode *n, const char *name)
        {
            return n && n->type == XML_ELEMENT_NODE && xmlStrcmp(n->name, BAD_CAST name) == 0;
        }

        nstr Attr(const xmlNode *n, const char *name)
        {
            xmlChar *v = xmlGetNoNsProp(n, BAD_CAST name);
            if (!v) return std::nullopt;
            ustr out = Utf8ToUtf16(reinterpret_cast<const char *>(v));
            xmlFree(v);
            return out;
        }

        int Line(const xmlNode *n)
        {
            return static_cast<int>(xmlGetLineNo(n));
        }

        void Walk(xmlNode *n, const std::function<void(xmlNode *)> &fn)
        {
            for (xmlNode *c = n; c; c = c->next)
            {
                if (c->type != XML_ELEMENT_NODE) continue;
                fn(c);
                Walk(c->children, fn);
            }
        }

        std::vector<xmlNode *> ChildElements(const xmlNode *n)
        {
            std::vector<xmlNode *> out;
            for (xmlNode *c = n->children; c; c = c->next)
                if (c->type == XML_ELEMENT_NODE) out.push_back(c);
            return out;
        }

        ustr ElementText(const xmlNode *n)
        {
            xmlChar *v = xmlNodeGetContent(n);
            ustr out = v ? Utf8ToUtf16(reinterpret_cast<const char *>(v)) : ustr();
            xmlFree(v);
            return out;
        }

        ustr Name(const xmlNode *n)
        {
            return Utf8ToUtf16(reinterpret_cast<const char *>(n->name));
        }

        ustr NormalizeSeparators(uview p)
        {
            return Replace(Replace(p, u'\\', path::DirectorySeparatorChar), u'/', path::DirectorySeparatorChar);
        }

        bool HasParentTraversal(const ustr &p)
        {
            const ustr n = Replace(p, u'\\', u'/');
            std::size_t i = 0;
            while (i <= n.size())
            {
                auto end = n.find(u'/', i);
                if (end == ustr::npos) end = n.size();
                if (n.substr(i, end - i) == u"..") return true;
                i = end + 1;
            }
            return false;
        }

        // ---- semantic checks on the script DOM ---------------------------------------------
        void CheckReferences(xmlNode *root, const Mod &mod, const ustr &prefix, Sink &sink)
        {
            // flags
            std::map<ustr, int> flagsSet, flagsUsed;
            Walk(root, [&](xmlNode *n) {
                if (Is(n, "flag") && n->parent && Is(n->parent, "conditionFlags"))
                {
                    if (auto name = Attr(n, "name")) flagsSet.emplace(*name, Line(n));
                }
                else if (Is(n, "flagDependency"))
                {
                    const auto flag = Attr(n, "flag");
                    const auto value = Attr(n, "value");
                    // a test for an empty value asks "is this flag unset", which needs no setter
                    if (flag && !IsNullOrEmpty(value)) flagsUsed.emplace(*flag, Line(n));
                }
            });
            for (const auto &[flag, line] : flagsUsed)
                if (!flagsSet.count(flag))
                    sink.Add(Severity::Warning, "FOMOD030",
                             u"Condition tests flag '" + flag + u"', but no option ever sets it, so the condition can never be true.", line);
            for (const auto &[flag, line] : flagsSet)
                if (!flagsUsed.count(flag))
                    sink.Add(Severity::Info, "FOMOD031", u"Flag '" + flag + u"' is set but never tested.", line);

            // names (presets match steps, groups and options by name)
            const auto checkDuplicates = [&](xmlNode *container, const char *childName, const char16_t *what) {
                std::map<ustr, int> seen;
                for (xmlNode *c : ChildElements(container))
                {
                    if (!Is(c, childName)) continue;
                    const auto name = Attr(c, "name");
                    if (!name) continue;
                    if (!seen.emplace(*name, Line(c)).second)
                        sink.Add(Severity::Warning, "FOMOD032",
                                 ustr(what) + u" name '" + *name + u"' is used more than once here; presets and saved choices "
                                 u"select by name and cannot tell them apart.",
                                 Line(c));
                }
            };
            Walk(root, [&](xmlNode *n) {
                if (Is(n, "installSteps")) checkDuplicates(n, "installStep", u"Step");
                if (Is(n, "optionalFileGroups")) checkDuplicates(n, "group", u"Group");
                if (Is(n, "plugins")) checkDuplicates(n, "plugin", u"Option");
            });

            // groups whose type the installer will rewrite
            Walk(root, [&](xmlNode *n) {
                if (!Is(n, "group")) return;
                const auto type = Attr(n, "type");
                if (!type || (*type != u"SelectAtMostOne" && *type != u"SelectExactlyOne")) return;
                int required = 0;
                for (xmlNode *plugins : ChildElements(n))
                    if (Is(plugins, "plugins"))
                        for (xmlNode *p : ChildElements(plugins))
                            for (xmlNode *td : ChildElements(p))
                                if (Is(td, "typeDescriptor"))
                                    for (xmlNode *t : ChildElements(td))
                                        if (Is(t, "type") && Attr(t, "name") == ustr(u"Required")) ++required;
                if (required > 1)
                    sink.Add(Severity::Info, "FOMOD033",
                             u"Group is " + *type + u" but has " + ToString(required) + u" Required options; the installer treats it as " +
                                 (*type == u"SelectAtMostOne" ? u"SelectAny." : u"SelectAtLeastOne."),
                             Line(n));
            });

            // files, folders, images
            Walk(root, [&](xmlNode *n) {
                const bool isFile = Is(n, "file"), isFolder = Is(n, "folder");
                if ((isFile || isFolder) && n->parent && (Is(n->parent, "files") || Is(n->parent, "requiredInstallFiles")))
                {
                    const int line = Line(n);
                    const auto source = Attr(n, "source");
                    if (!source) return;
                    for (const char *attr : {"alwaysInstall", "installIfUsable"})
                    {
                        const auto v = Attr(n, attr);
                        if (v && (Trim(*v) == u"1" || Trim(*v) == u"0"))
                            sink.Add(Severity::Error, "FOMOD034",
                                     FromAscii(attr) + u"=\"" + *v + u"\" passes the schema, but the installer only accepts true/false "
                                     u"and fails to load the script.",
                                     line);
                    }
                    for (const char *attr : {"source", "destination"})
                    {
                        const auto v = Attr(n, attr);
                        if (v && !v->empty() && Trim(*v) != *v)
                            sink.Add(Severity::Warning, "LINT005",
                                     FromAscii(attr) + u"=\"" + *v + u"\" has leading or trailing whitespace, which the installer keeps.", line);
                    }
                    if (const auto dest = Attr(n, "destination"))
                    {
                        if (path::IsPathRooted(*dest) || (dest->size() >= 2 && (*dest)[1] == u':'))
                            sink.Add(Severity::Warning, "FOMOD024", u"Destination '" + *dest + u"' is absolute; it should be relative to the data folder.", line);
                        else if (HasParentTraversal(*dest))
                            sink.Add(Severity::Warning, "FOMOD024", u"Destination '" + *dest + u"' climbs out of the data folder with '..'.", line);
                    }
                    const ustr combined = path::Combine(prefix, *source);
                    if (isFile)
                    {
                        const auto matches = mod.GetFileList(NormalizeSeparators(combined), true, false);
                        if (matches.empty())
                            sink.Add(Severity::Error, "FOMOD020", u"Source file '" + *source + u"' is not in the archive (looked for '" +
                                                                    NormalizeSeparators(combined) + u"').",
                                     line);
                        else if (matches.size() > 1)
                            sink.Add(Severity::Error, "FOMOD021", u"Source '" + *source + u"' is a folder but is listed as <file>; use <folder>.", line);
                    }
                    else
                    {
                        const auto matches = mod.GetFileList(combined, true, false);
                        if (matches.empty())
                            sink.Add(Severity::Warning, "FOMOD022", u"Folder '" + *source + u"' is empty or not in the archive; nothing will be installed from it.", line);
                        else
                        {
                            ustr from = NormalizeSeparators(combined);
                            if (!EndsWith(from, path::DirectorySeparatorChar)) from.push_back(path::DirectorySeparatorChar);
                            for (const auto &m : matches)
                                if (m.size() <= from.size())
                                {
                                    sink.Add(Severity::Error, "FOMOD025",
                                             u"Folder '" + *source + u"' cannot be installed: archive entry '" + m +
                                                 u"' does not lie inside it (the installer fails with \"Failed to install as folder\").",
                                             line);
                                    break;
                                }
                        }
                    }
                }
                else if ((Is(n, "image") || Is(n, "moduleImage")))
                {
                    const auto p = Attr(n, "path");
                    if (IsNullOrEmpty(p)) return;
                    const auto matches = mod.GetFileList(NormalizeSeparators(path::Combine(prefix, *p)), true, false);
                    if (matches.size() != 1)
                        sink.Add(Severity::Warning, "FOMOD023", u"Image '" + *p + u"' is not in the archive.", Line(n));
                }
                else if (Is(n, "description") && n->parent && Is(n->parent, "plugin"))
                {
                    if (Trim(ElementText(n)).empty())
                        sink.Add(Severity::Info, "LINT006", u"Option has an empty description.", Line(n));
                }
                else if (Is(n, "moduleName"))
                {
                    if (Trim(ElementText(n)).empty())
                        sink.Add(Severity::Warning, "FOMOD026", u"<moduleName> is empty; the installer dialog will have no title.", Line(n));
                }
            });
        }

        void AddXmlCheck(const xmlscript::XmlCheck &check, Sink &sink, bool fomodScript)
        {
            for (const auto &e : check.parseErrors)
                sink.Add(Severity::Error, "FOMOD010", e.message, e.line, e.column);
            if (!check.wellFormed) return;
            if (check.hasDtd)
                sink.Add(Severity::Warning, "FOMOD011",
                         u"The document has a DOCTYPE. The installer rejects DTDs when validation is enabled.");
            if (!fomodScript) return;
            if (!check.hasSchemaLocation)
                sink.Add(Severity::Error, "FOMOD012",
                         u"<config> has no xsi:noNamespaceSchemaLocation, so the installer cannot tell the script version "
                         u"(add e.g. xsi:noNamespaceSchemaLocation=\"http://qconsulting.ca/fo3/ModConfig5.0.xsd\").",
                         1, 1);
            else if (!check.version)
                sink.Add(Severity::Error, "FOMOD013", u"The schema location does not name a script version.");
            else if (!check.versionSupported)
                sink.Add(Severity::Error, "FOMOD013",
                         u"Script version " + check.version->ToString() + u" is not supported (1.0 to 5.0 are).");
            for (const auto &e : check.schemaErrors)
                sink.Add(Severity::Error, "FOMOD014", e.message, e.line, e.column);
        }

        bool IsFomodScriptRoot(const ustr &text)
        {
            DocPtr doc = ParseForWalk(text);
            if (!doc) return false;
            xmlNode *root = xmlDocGetRootElement(doc.get());
            return root && Is(root, "config");
        }
    }

    std::vector<Diagnostic> LintXml(const std::vector<std::uint8_t> &bytes, const ustr &fileName, bool schemaCheck)
    {
        std::vector<Diagnostic> out;
        Sink sink{out, fileName};
        const ustr text = ByteToString(bytes);
        CheckEncoding(bytes, text, sink);
        const auto check = xmlscript::CheckDocument(text);
        AddXmlCheck(check, sink, schemaCheck && check.wellFormed && IsFomodScriptRoot(text));
        LintText(text, sink);
        return out;
    }

    std::string FormatXml(const std::vector<std::uint8_t> &bytes, int indent)
    {
        return xmlscript::FormatDocument(ByteToString(bytes), indent);
    }

    ValidationReport ValidateFomod(const std::vector<ustr> &files, const FileReader &read, const ValidateOptions &options)
    {
        ValidationReport report;
        Sink general{report.diagnostics, ustr()};

        if (files.empty())
        {
            general.Add(Severity::Error, "FOMOD000", u"The archive is empty.");
            return report;
        }

        // root-level OMOD script: the installer tries to load it as an XML script and fails
        for (const auto &f : files)
            if (f == u"script" || f == u"script.txt")
            {
                Sink s{report.diagnostics, f};
                const auto bytes = read(f);
                try
                {
                    if (!bytes) Throw("System.IO.FileNotFoundException", u"File not found: " + f);
                    xmlscript::LoadScript(ByteToStringWithoutBOM(*bytes), true);
                }
                catch (const std::exception &e)
                {
                    s.Add(Severity::Error, "FOMOD003",
                          u"A root-level '" + f + u"' makes the installer try to load it as an XML script, and that fails: " +
                              DescribeException(e));
                }
                break;
            }

        // script discovery, exactly like ModFormatManager.GetRequirements
        std::vector<ustr> candidates;
        nstr chosen;
        for (const auto &name : xmlscript::FileNames())
            for (const auto &f : files)
                if (ScriptMatch(f, name))
                {
                    candidates.push_back(f);
                    if (!chosen) chosen = f;
                    break;
                }
        for (const auto &f : files)
        {
            const ustr fileName = path::GetFileName(uview(f));
            for (const auto &name : xmlscript::FileNames())
                if (ScriptMatch(f, name) && !EqualsIgnoreCase(fileName, name))
                    general.Add(Severity::Warning, "FOMOD002",
                                u"'" + f + u"' is treated as an installer script because its name contains '" + name +
                                    u"' (the installer matches by substring).");
        }

        if (!chosen)
        {
            bool hasFomodDir = false;
            for (const auto &f : files)
            {
                const auto dir = path::GetFileName(path::GetDirectoryName(f));
                if (dir && EqualsIgnoreCase(*dir, u"fomod")) hasFomodDir = true;
            }
            general.Add(hasFomodDir ? Severity::Warning : Severity::Info, "FOMOD000",
                        hasFomodDir ? u"There is a fomod folder but no ModuleConfig.xml or script.xml in it; the archive will be "
                                      u"installed as-is."
                                    : u"No installer script; the archive will be installed as-is.");
            return report;
        }
        if (candidates.size() > 1)
            general.Add(Severity::Warning, "FOMOD001",
                        u"More than one installer script was found (" + Join(candidates, u", ") + u"); '" + *chosen + u"' is used.");
        report.scriptPath = chosen;

        Sink sink{report.diagnostics, *chosen};
        const auto bytes = read(*chosen);
        if (!bytes)
        {
            sink.Add(Severity::Error, "FOMOD004", u"The installer script could not be read.");
            return report;
        }
        const ustr text = ByteToString(*bytes);
        CheckEncoding(*bytes, text, sink);
        const auto check = xmlscript::CheckDocument(text);
        if (check.version) report.scriptVersion = check.version->ToString();
        AddXmlCheck(check, sink, true);

        // the installer's own verdict
        try
        {
            xmlscript::LoadScript(text, true);
            report.loadable = true;
        }
        catch (const std::exception &e)
        {
            const bool alreadyExplained = !check.parseErrors.empty() || !check.schemaErrors.empty() || !check.hasSchemaLocation ||
                                          (check.version && !check.versionSupported);
            sink.Add(alreadyExplained ? Severity::Info : Severity::Error, "FOMOD015",
                     u"The installer cannot load this script: " + DescribeException(e));
        }

        if (options.lint) LintText(text, sink);

        // references, resolved with the prefix the installer would use
        if (check.wellFormed)
        {
            ustr prefix;
            const std::ptrdiff_t offset = IndexOfIgnoreCase(*chosen, path::Combine(u"fomod", u"ModuleConfig.xml"));
            try
            {
                prefix = offset == -1 ? FindPathPrefix(files, options.stopPatterns) : chosen->substr(0, static_cast<std::size_t>(offset));
            }
            catch (const std::exception &e)
            {
                general.Add(Severity::Error, "FOMOD005", u"The stop patterns are invalid: " + DescribeException(e));
            }
            Mod mod(files, options.stopPatterns, std::nullopt, ustr(), true);
            mod.SetPrefix(prefix);
            DocPtr doc = ParseForWalk(text);
            if (doc)
                if (xmlNode *root = xmlDocGetRootElement(doc.get())) CheckReferences(root, mod, prefix, sink);
        }

        // fomod/info.xml (read by mod managers for metadata)
        for (const auto &f : files)
        {
            const auto dir = path::GetFileName(path::GetDirectoryName(f));
            if (dir && EqualsIgnoreCase(*dir, u"fomod") && EqualsIgnoreCase(path::GetFileName(uview(f)), u"info.xml"))
            {
                if (const auto info = read(f))
                {
                    Sink infoSink{report.diagnostics, f};
                    const ustr infoText = ByteToString(*info);
                    CheckEncoding(*info, infoText, infoSink);
                    const auto infoCheck = xmlscript::CheckDocument(infoText);
                    for (const auto &e : infoCheck.parseErrors)
                        infoSink.Add(Severity::Warning, "FOMOD035", u"info.xml is not well-formed: " + e.message, e.line, e.column);
                }
                break;
            }
        }
        return report;
    }

    ustr SerializeReport(const ValidationReport &report)
    {
        JsonWriter w;
        w.BeginObject();
        w.PropBool("valid", report.Valid());
        w.PropBool("loadable", report.loadable);
        w.PropOpt("scriptPath", report.scriptPath);
        w.PropOpt("scriptVersion", report.scriptVersion);
        w.PropInt("errors", report.Count(Severity::Error));
        w.PropInt("warnings", report.Count(Severity::Warning));
        w.Name("diagnostics").BeginArray();
        for (const auto &d : report.diagnostics)
        {
            w.BeginObject();
            w.PropStr("severity", ToString(d.severity));
            w.PropStr("code", d.code);
            w.PropStr("message", d.message);
            w.PropStr("file", d.file);
            w.PropInt("line", d.line);
            w.PropInt("column", d.column);
            w.EndObject();
        }
        w.EndArray();
        w.EndObject();
        return w.Str();
    }
}
