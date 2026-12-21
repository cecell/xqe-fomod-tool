// fomod-tool: create and edit FOMODs through a JSON project file, validate a FOMOD, lint /
// pretty-print its XML. `fomod-tool help` (tools/project_text.cpp) is the full reference.
//
//   fomod-tool new <mod folder> [--infer [--ask] ...] [--name <text>] [--force]
//   fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]
//   fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json] [--all] [--strict] [--no-lint] [--stop-patterns <file>]
//   fomod-tool check <mod folder|archive|fomod.json> [--json] [--all] [--strict] [--no-lint] [--stop-patterns <file>]
//   fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]
//   fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema]
//   fomod-tool format <file.xml> [--indent N] [--write]
//   fomod-tool schema | help | --version
//
// Exit code: 0 = no errors (with --strict: no errors or warnings), 1 = problems found,
// 2 = usage or I/O error.
#include "analysis.hpp"
#include "infer.hpp"
#include "plugins.hpp"
#include "strings.hpp"
#include "archive.hpp"
#include "delegates.hpp"
#include "dotnet.hpp"
#include "installer.hpp"
#include "json.hpp"
#include "project.hpp"
#include "validator.hpp"
#include "xmlscript.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

using namespace fomod;

namespace
{
    // Default stop patterns (the Skyrim set from the test data; they cover every
    // Gamebryo/Creation game's data folders well enough to find a path prefix).
    const char *kDefaultStopPatterns[] = {
        "(^|/)fomod(/|$)", "[^/]*\\.esp$", "[^/]*\\.esm$", "[^/]*\\.esl$", "[^/]*\\.bsa$", "[^/]*\\.ba2$",
        "fomod/ModuleConfig.xml$", "(^|/)distantlod(/|$)", "(^|/)textures(/|$)", "(^|/)meshes(/|$)",
        "(^|/)music(/|$)", "(^|/)shaders(/|$)", "(^|/)video(/|$)", "(^|/)interface(/|$)", "(^|/)fonts(/|$)",
        "(^|/)scripts(/|$)", "(^|/)facegen(/|$)", "(^|/)menus(/|$)", "(^|/)lodsettings(/|$)", "(^|/)lsdata(/|$)",
        "(^|/)sound(/|$)", "(^|/)strings(/|$)", "(^|/)trees(/|$)", "(^|/)asi(/|$)", "(^|/)tools(/|$)",
        "(^|/)calientetools(/|$)", "(^|/)skse(/|$)"};

    // Messages from the installer may hold "\r\n" (a .NET-style Environment.NewLine); stdout adds
    // the platform's line ending itself, so every line break goes out as one '\n'.
    void Out(std::string s)
    {
        for (std::size_t i = 0; (i = s.find("\r\n", i)) != std::string::npos;) s.erase(i, 1);
        std::fwrite(s.data(), 1, s.size(), stdout);
    }

    int Usage()
    {
        std::cerr << "usage:\n"
                     "  fomod-tool new <mod folder> [--name <text>] [--force]\n"
                     "  fomod-tool new <mod folder> --infer [--ask] [--answer <question>=<numbers>]... [--answers <file>] [--data <folder>]... [--skqe <file>] [--masters <file>] [--dry-run] [--json] [--all] [--name <text>] [--force]\n"
                     "  fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]\n"
                     "  fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json] [--all] [--strict] [--no-lint] [--stop-patterns <file>]\n"
                     "  fomod-tool check <mod folder|archive|fomod.json> [--json] [--all] [--strict] [--no-lint] [--stop-patterns <file>]\n"
                     "  fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]\n"
                     "  fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema] [--strict]\n"
                     "  fomod-tool format <file.xml> [--indent N] [--write]\n"
                     "  fomod-tool schema | help | --version\n"
                     "Run `fomod-tool help` for the full reference.\n";
        return 2;
    }

    // Refuses with a message (exit code 2).
    int Fail(const std::string &message)
    {
        std::cerr << "fomod-tool: " << message << "\n";
        return 2;
    }

    std::string Describe(const Diagnostic &d, const std::string &container)
    {
        std::string where = container;
        if (!d.file.empty()) where += (where.empty() ? "" : ":") + Utf16ToUtf8(d.file);
        if (d.line > 0)
        {
            where += ":" + std::to_string(d.line);
            if (d.column > 0) where += ":" + std::to_string(d.column);
        }
        return where + ": " + Utf16ToUtf8(ToString(d.severity)) + " " + Utf16ToUtf8(d.code) + ": " + Utf16ToUtf8(d.message) + "\n";
    }

    int ExitCode(const std::vector<Diagnostic> &diagnostics, bool strict)
    {
        for (const auto &d : diagnostics)
            if (d.severity == Severity::Error || (strict && d.severity == Severity::Warning)) return 1;
        return 0;
    }

    std::vector<ustr> LoadStopPatterns(const std::string &file)
    {
        auto bytes = tools::ReadFile(std::filesystem::u8path(file));
        if (!bytes) throw std::runtime_error("cannot read " + file);
        const json j = json::parse(std::string(bytes->begin(), bytes->end()));
        const json &arr = j.is_object() ? j.at("stopPatterns") : j;
        std::vector<ustr> out;
        for (const auto &p : arr) out.push_back(Utf8ToUtf16(p.get<std::string>()));
        return out;
    }

    void PrintSummary(const std::vector<Diagnostic> &diagnostics)
    {
        int e = 0, w = 0, i = 0;
        for (const auto &d : diagnostics)
            (d.severity == Severity::Error ? e : d.severity == Severity::Warning ? w : i)++;
        Out(std::to_string(e) + " error(s), " + std::to_string(w) + " warning(s), " + std::to_string(i) + " note(s)\n");
    }

    void PrintReport(const ValidationReport &report, const std::string &target)
    {
        Out(target + ": " + (report.scriptPath ? "script " + Utf16ToUtf8(*report.scriptPath) : std::string("no installer script")) +
            (report.scriptVersion ? " (XmlScript " + Utf16ToUtf8(*report.scriptVersion) + ")" : "") +
            (report.scriptPath ? (report.loadable ? ", loads in the installer" : ", does NOT load in the installer") : "") + "\n");
        for (const auto &d : report.diagnostics) Out(Describe(d, target));
        PrintSummary(report.diagnostics);
    }

    int Validate(const std::vector<std::string> &args)
    {
        std::string target;
        bool asJson = false, strict = false;
        ValidateOptions options;
        for (const auto &p : kDefaultStopPatterns) options.stopPatterns.push_back(FromAscii(p));
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--json") asJson = true;
            else if (args[i] == "--strict") strict = true;
            else if (args[i] == "--no-lint") options.lint = false;
            else if (args[i] == "--stop-patterns" && i + 1 < args.size()) options.stopPatterns = LoadStopPatterns(args[++i]);
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        const auto archive = tools::ModArchive::Open(std::filesystem::u8path(target));
        const auto report = ValidateFomod(archive.FileList(), [&](const ustr &name) -> std::optional<std::vector<std::uint8_t>> {
            if (const auto *e = archive.Find(name)) return e->data;
            return std::nullopt;
        }, options);
        if (asJson)
            Out(Utf16ToUtf8(SerializeReport(report)) + "\n");
        else
            PrintReport(report, target);
        return ExitCode(report.diagnostics, strict);
    }

    // ---- project files: new, export-json, build -----------------------------------------------
    namespace fs = std::filesystem;
    using project::json;

    // The files the validator and export-json read; the rest of a mod folder is only listed.
    bool Wanted(uview name)
    {
        const ustr file = ToLowerInvariant(path::GetFileName(name));
        const auto dir = path::GetFileName(path::GetDirectoryName(ustr(name)));
        return (dir && EqualsIgnoreCase(*dir, u"fomod")) || file.find(u"moduleconfig.xml") != ustr::npos ||
               file.find(u"script.xml") != ustr::npos || file == u"script" || file == u"script.txt";
    }

    // dir/name, using an existing entry whose name differs only in case.
    fs::path ChildIgnoringCase(const fs::path &dir, const char16_t *name)
    {
        std::error_code ec;
        if (fs::is_directory(dir, ec))
            for (const auto &e : fs::directory_iterator(dir, ec))
                if (EqualsIgnoreCase(tools::FromPath(e.path().filename()), name)) return e.path();
        return dir / tools::ToPath(name);
    }

    // The absolute, normalized folder (libstdc++'s absolute(".") ends in "/.").
    fs::path FolderOf(const fs::path &p)
    {
        std::error_code ec;
        fs::path a = fs::absolute(p, ec).lexically_normal();
        if (!a.has_filename()) a = a.parent_path();
        return a;
    }

    std::string Display(const fs::path &p)
    {
        return Utf16ToUtf8(tools::FromPath(fs::path(p).make_preferred()));
    }

    // A path as a command-line argument in a suggested command.
    std::string Arg(const std::string &s)
    {
        return s.find_first_of(" '&()") == std::string::npos ? s : '"' + s + '"';
    }

    std::string Relative(const fs::path &p, const fs::path &base)
    {
        std::error_code ec;
        const fs::path r = fs::relative(p, base, ec);
        return Utf16ToUtf8(Replace(tools::FromPath(ec || r.empty() ? p : r), u'\\', u'/'));
    }

    // The name an archive listing of `base` gives `p`.
    ustr ListedName(const fs::path &p, const fs::path &base)
    {
        std::error_code ec;
        const fs::path r = fs::relative(p, base, ec);
        const ustr name = tools::FromPath(ec || r.empty() ? p : r);
        return Replace(Replace(name, u'/', path::DirectorySeparatorChar), u'\\', path::DirectorySeparatorChar);
    }

    void WriteBytes(const fs::path &p, const std::string &bytes)
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) throw std::runtime_error("cannot write " + Display(p));
    }

    bool WrittenByUs(const fs::path &p)
    {
        auto bytes = tools::ReadFile(p);
        if (!bytes) return false;
        const std::string head(bytes->begin(), bytes->begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(bytes->size(), 512)));
        return head.find(project::kGeneratedMarker) != std::string::npos;
    }

    std::string NoteLine(const project::Note &n)
    {
        return (n.where.empty() ? std::string() : n.where + ": ") + n.message + "\n";
    }

    // ---- check: validate + analysis, shown the same way by check and build ---------------------
    // The mod's files relative to the folder that holds fomod/ (the script's path prefix).
    ustr ModPrefix(const ValidationReport &report)
    {
        ustr prefix;
        if (report.scriptPath)
            prefix = path::GetDirectoryName(path::GetDirectoryName(nstr(*report.scriptPath))).value_or(ustr());
        if (!prefix.empty()) prefix += path::DirectorySeparatorChar;
        return prefix;
    }

    std::vector<analysis::ModFile> ModFiles(const tools::ModArchive &archive, const ValidationReport &report)
    {
        const ustr prefix = ModPrefix(report);
        std::vector<analysis::ModFile> files;
        for (const auto &e : archive.Entries())
        {
            if (e.isDirectory || !StartsWithIgnoreCase(e.name, prefix)) continue;
            const ustr rel = Replace(e.name.substr(prefix.size()), path::DirectorySeparatorChar, u'/');
            files.push_back(analysis::ModFile{Utf16ToUtf8(rel), e.size});
        }
        return files;
    }

    // Reads the files the analysis has to compare, from the mod's folder or archive.
    analysis::ContentHasher Hasher(const fs::path &mod, const ValidationReport &report)
    {
        return [mod, prefix = ModPrefix(report)](const std::vector<std::string> &paths) {
            std::map<ustr, std::string> names; // as the archive lists them -> as the analysis does
            for (const auto &p : paths) names[prefix + Replace(Utf8ToUtf16(p), u'/', path::DirectorySeparatorChar)] = p;
            std::map<std::string, std::string> out;
            for (const auto &[name, hash] : tools::HashFiles(mod, [&](uview n) { return names.count(ustr(n)) != 0; })) out[names[name]] = hash;
            return out;
        };
    }

    struct CheckReport
    {
        ValidationReport validation;
        std::vector<analysis::Finding> findings;
        std::string projectLabel; // where findings point: the fomod.json, or the ModuleConfig.xml they were exported from
    };

    const char *SeverityName(Severity s)
    {
        return s == Severity::Error ? "error" : s == Severity::Warning ? "warning" : "note";
    }

    // Prints the report (notes only with `all`) and gives the exit code.
    int PrintCheck(const CheckReport &r, const std::string &target, bool all, bool strict, bool asJson, json *into)
    {
        int errors = 0, warnings = 0, notes = 0, hidden = 0;
        const auto count = [&](Severity s) {
            (s == Severity::Error ? errors : s == Severity::Warning ? warnings : notes)++;
            if (s == Severity::Info && !all) ++hidden;
        };
        for (const auto &d : r.validation.diagnostics) count(d.severity);
        for (const auto &f : r.findings) count(f.severity);
        if (asJson || into)
        {
            json out = json::object();
            out["valid"] = errors == 0;
            out["scriptPath"] = r.validation.scriptPath ? json(Utf16ToUtf8(*r.validation.scriptPath)) : json(nullptr);
            out["loadable"] = r.validation.loadable;
            out["errors"] = errors;
            out["warnings"] = warnings;
            out["notes"] = notes;
            out["hiddenNotes"] = hidden;
            json list = json::array();
            for (const auto &d : r.validation.diagnostics)
            {
                if (d.severity == Severity::Info && !all) continue;
                list.push_back(json{{"severity", SeverityName(d.severity)}, {"code", Utf16ToUtf8(d.code)}, {"message", Utf16ToUtf8(d.message)},
                                    {"file", Utf16ToUtf8(d.file)}, {"line", d.line}});
            }
            for (const auto &f : r.findings)
            {
                if (f.severity == Severity::Info && !all) continue;
                list.push_back(json{{"severity", SeverityName(f.severity)}, {"code", f.code}, {"message", f.message},
                                    {"where", f.where}, {"context", f.context}});
            }
            out["findings"] = list;
            if (into)
                *into = out;
            else
                Out(out.dump() + "\n");
        }
        else
        {
            Out(target + ": " + (r.validation.scriptPath ? "script " + Utf16ToUtf8(*r.validation.scriptPath) : std::string("no installer script")) +
                (r.validation.scriptVersion ? " (XmlScript " + Utf16ToUtf8(*r.validation.scriptVersion) + ")" : "") +
                (r.validation.scriptPath ? (r.validation.loadable ? ", loads in the installer" : ", does NOT load in the installer") : "") + "\n");
            for (const auto &d : r.validation.diagnostics)
                if (d.severity != Severity::Info || all) Out(Describe(d, target));
            for (const auto &f : r.findings)
            {
                if (f.severity == Severity::Info && !all) continue;
                Out(r.projectLabel + (f.where.empty() ? "" : " " + f.where) + ": " + SeverityName(f.severity) + " " + f.code + ": " +
                    (f.context.empty() ? "" : f.context + ": ") + f.message + "\n");
            }
            Out(std::to_string(errors) + " error(s), " + std::to_string(warnings) + " warning(s)" +
                (hidden ? ", " + std::to_string(hidden) + " note(s) not shown (--all shows them)" : ", " + std::to_string(notes) + " note(s)") + "\n");
        }
        return errors || (strict && warnings) ? 1 : 0;
    }

    // ---- new --infer ---------------------------------------------------------------------------
    struct InferOptions
    {
        bool on = false, ask = false, dryRun = false, json = false, all = false;
        std::vector<std::string> data; // folders with other mods' plugins
        std::string skqe;
        std::string masters; // a file that says them, instead of skqe
        infer::Answers answers;
    };

    // "1,3" -> {0, 2}; "none" and "" -> {}.
    std::optional<std::vector<int>> ParseNumbers(const std::string &text)
    {
        std::vector<int> out;
        std::string token;
        const std::string t = strings::Lower(text) + ",";
        for (char c : t)
        {
            if (c != ',' && c != ' ')
            {
                token += c;
                continue;
            }
            if (token.empty() || token == "none") { token.clear(); continue; }
            if (token.size() > 6 || token.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
            const int n = std::stoi(token);
            if (n < 1) return std::nullopt;
            out.push_back(n - 1);
            token.clear();
        }
        return out;
    }

    // An answer file: {"<question>": [numbers] or number, ...}. Returns what's wrong with it, if anything.
    std::optional<std::string> ReadAnswers(const std::string &file, infer::Answers &answers)
    {
        const auto bytes = tools::ReadFile(fs::u8path(file));
        if (!bytes) return "cannot read " + file;
        const json j = json::parse(bytes->begin(), bytes->end(), nullptr, false, true);
        if (!j.is_object()) return file + " must be a JSON object: {\"<question>\": [numbers], ...}";
        for (const auto &[id, value] : j.items())
        {
            const json list = value.is_array() ? value : json::array({value});
            std::vector<int> numbers;
            for (const json &n : list)
            {
                if (!n.is_number_integer() || n.get<long long>() < 1 || n.get<long long>() > 1000000)
                    return file + ": " + id + ": answers are the numbers of choices, from 1";
                numbers.push_back(static_cast<int>(n.get<long long>()) - 1);
            }
            answers[id] = numbers;
        }
        return std::nullopt;
    }

    // Masters from a file instead of from skqe: {"<plugin>": ["Skyrim.esm", ...], ...}. A plugin is named by
    // its path in the mod, or by file name (also other mods' plugins). Returns what's wrong, if anything.
    std::optional<std::string> ReadMasters(const std::string &file, const std::vector<fs::path> &plugins, infer::Masters &masters)
    {
        const auto bytes = tools::ReadFile(fs::u8path(file));
        if (!bytes) return "cannot read " + file;
        const json j = json::parse(bytes->begin(), bytes->end(), nullptr, false, true);
        if (!j.is_object()) return file + " must be a JSON object: {\"<plugin>\": [\"Skyrim.esm\", ...], ...}";
        std::map<std::string, std::vector<std::string>> listed;
        for (const auto &[plugin, list] : j.items())
        {
            if (!list.is_array() || std::any_of(list.begin(), list.end(), [](const json &m) { return !m.is_string(); }))
                return file + ": " + plugin + ": must be a list of plugin names";
            listed[strings::Key(plugin)] = list.get<std::vector<std::string>>();
        }
        std::set<std::string> own;
        for (const auto &p : plugins)
        {
            const std::string key = strings::Key(Utf16ToUtf8(tools::FromPath(p))), name = strings::FileName(key);
            own.insert(key);
            own.insert(name);
            if (const auto it = listed.count(key) ? listed.find(key) : listed.find(name); it != listed.end()) masters.own[key] = it->second;
        }
        for (const auto &[plugin, list] : listed)
            if (!own.count(plugin)) masters.other[plugin] = list;
        return std::nullopt;
    }

    // Plugins in a Data folder, or one folder deeper (a folder of mods): lower-case name -> file.
    std::map<std::string, fs::path> PluginsIn(const std::vector<std::string> &folders)
    {
        std::map<std::string, fs::path> out;
        std::error_code ec;
        const auto scan = [&](const fs::path &folder, bool deeper, auto &&self) -> void {
            for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            {
                std::error_code type;
                if (it->is_directory(type))
                {
                    if (deeper) self(it->path(), false, self);
                    ec.clear();
                    continue;
                }
                const std::string name = Utf16ToUtf8(tools::FromPath(it->path().filename())), ext = strings::Ext(name);
                if (ext == "esp" || ext == "esm" || ext == "esl") out.emplace(strings::Lower(name), it->path());
            }
        };
        for (const auto &f : folders) scan(fs::u8path(f), true, scan);
        return out;
    }

    std::string QuestionText(const infer::Question &q)
    {
        std::string out = q.text + "\n";
        for (std::size_t i = 0; i < q.choices.size(); ++i)
        {
            const bool guess = std::find(q.answer.begin(), q.answer.end(), static_cast<int>(i)) != q.answer.end();
            out += "    " + std::to_string(i + 1) + ". " + q.choices[i] + (guess ? "   <- guess" : "") + "\n";
        }
        return out;
    }

    std::string Numbers(const std::vector<int> &answer)
    {
        std::string out;
        for (int a : answer) out += (out.empty() ? "" : ",") + std::to_string(a + 1);
        return out.empty() ? "none" : out;
    }

    int InferProject(const fs::path &mod, const std::string &name, json p, const fs::path &projectFile, const std::string &kept, InferOptions &options)
    {
        // the mod's files and its plugins' masters
        const auto archive = tools::ModArchive::Open(mod, [](uview) { return false; });
        const auto files = ModFiles(archive, {});
        infer::Masters masters;
        std::vector<std::string> notes;
        std::vector<fs::path> plugins;
        for (const auto &f : files)
            if (const std::string ext = strings::Ext(f.path); (ext == "esp" || ext == "esm" || ext == "esl") && !strings::StartsWith(strings::Key(f.path), "fomod/"))
                plugins.push_back(fs::u8path(f.path));
        if (!options.masters.empty())
        {
            if (const auto problem = ReadMasters(options.masters, plugins, masters)) return Fail(*problem);
            std::vector<std::string> unlisted;
            for (const auto &f : plugins)
                if (!masters.own.count(strings::Key(Utf16ToUtf8(tools::FromPath(f))))) unlisted.push_back(Display(f));
            if (!unlisted.empty()) notes.push_back(options.masters + " doesn't list " + strings::List(unlisted) + ", so their masters are unknown");
        }
        else if (!plugins.empty())
        {
            std::string why;
            const auto reader = tools::PluginReader::Find(options.skqe, why);
            if (!reader && !options.skqe.empty()) return Fail(why);
            if (!reader)
                notes.push_back("the plugins' masters weren't read, so patches aren't matched to their mods: " + why);
            else
            {
                std::vector<fs::path> full;
                for (const auto &f : plugins) full.push_back(mod / f);
                const auto facts = reader->Read(full);
                std::vector<std::string> unread;
                for (std::size_t i = 0; i < plugins.size(); ++i)
                    if (const auto it = facts.find(full[i]); it != facts.end())
                        masters.own[strings::Key(Utf16ToUtf8(tools::FromPath(plugins[i])))] = it->second.masters;
                    else
                        unread.push_back(Display(plugins[i]));
                if (!unread.empty()) notes.push_back("skqe couldn't read " + strings::List(unread) + ", so their masters are unknown");
                // the masters' own masters say which ones another already brings along
                const auto installed = PluginsIn(options.data);
                std::set<std::string> tried;
                for (int round = 0; round < 16; ++round)
                {
                    std::vector<fs::path> wanted;
                    std::vector<std::string> names;
                    for (const auto &m : infer::OutsideMasters(files, masters))
                        if (tried.insert(m).second)
                            if (const auto it = installed.find(m); it != installed.end())
                            {
                                wanted.push_back(it->second);
                                names.push_back(m);
                            }
                    if (wanted.empty()) break;
                    const auto found = reader->Read(wanted);
                    for (std::size_t i = 0; i < wanted.size(); ++i)
                        if (const auto it = found.find(wanted[i]); it != found.end()) masters.other[names[i]] = it->second.masters;
                }
                std::size_t missing = 0;
                const auto outside = infer::OutsideMasters(files, masters);
                for (const auto &m : outside) missing += !masters.other.count(m);
                if (missing && missing == outside.size())
                    notes.push_back("the guesses about which mods each patch is for get better with the other mods' plugins: pass --data <the game's Data folder>");
            }
        }

        auto result = infer::Infer(name, files, masters, options.answers);
        if (options.ask)
        {
            Out("Type the number of your answer (several as 1,3; none for none), or press Enter to keep the guess.\n\n");
            std::set<std::string> asked;
            for (bool again = true; again;)
            {
                again = false;
                for (const auto &q : result.questions)
                {
                    if (q.answered || asked.count(q.id) || (q.sure && strings::StartsWith(q.id, "when:"))) continue;
                    asked.insert(q.id);
                    Out(QuestionText(q));
                    for (;;)
                    {
                        Out("[" + Numbers(q.answer) + "] > ");
                        std::fflush(stdout);
                        std::string line;
                        if (!std::getline(std::cin, line)) return Fail("no more answers; nothing was written");
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        if (line.find_first_not_of(" \t") == std::string::npos) break;
                        const auto numbers = ParseNumbers(line);
                        const bool inRange = numbers && std::all_of(numbers->begin(), numbers->end(), [&](int n) { return n < static_cast<int>(q.choices.size()); });
                        if (inRange && (q.many || numbers->size() == 1))
                        {
                            options.answers[q.id] = *numbers;
                            again = true; // it can change the questions after it
                            break;
                        }
                        Out(q.many ? "Numbers from the list, separated by commas, or none.\n" : "One number from the list.\n");
                    }
                    Out("\n");
                    if (again) break;
                }
                if (again) result = infer::Infer(name, files, masters, options.answers);
            }
        }
        for (const auto &[id, _] : options.answers)
            if (std::none_of(result.questions.begin(), result.questions.end(), [&](const auto &q) { return q.id == id && q.answered; }))
                notes.push_back("the answer to " + strings::Quote(id) + " wasn't used: there is no such question, or not that choice");
        notes.insert(notes.end(), result.notes.begin(), result.notes.end());

        for (const char *key : {"requiredFiles", "steps", "conditionalFiles"})
            if (result.project.contains(key)) p[key] = result.project[key];
        if (const auto problems = project::Check(p); !problems.empty())
            throw std::runtime_error("the project it worked out isn't valid (please report this): " + NoteLine(problems[0]));
        if (!options.dryRun)
        {
            std::error_code ec;
            fs::create_directories(projectFile.parent_path(), ec);
            WriteBytes(projectFile, p.dump(2) + "\n");
        }

        if (options.json)
        {
            json questions = json::array();
            for (const auto &q : result.questions)
            {
                if (q.sure && !options.all) continue;
                json answer = json::array();
                for (int a : q.answer) answer.push_back(a + 1);
                questions.push_back(json{{"id", q.id}, {"text", q.text}, {"choices", q.choices}, {"many", q.many}, {"answer", answer},
                                         {"answered", q.answered}, {"sure", q.sure}});
            }
            json out{{"written", !options.dryRun}, {"file", Display(projectFile)}, {"notes", notes}, {"questions", questions}};
            if (options.dryRun) out["project"] = p;
            Out(out.dump(2) + "\n");
            return 0;
        }
        if (options.dryRun)
            Out(p.dump(2) + "\n");
        std::size_t choices = 0, unsure = 0;
        for (const json &s : p["steps"])
            for (const json &g : s["groups"]) choices += g["options"].size();
        std::string text = (options.dryRun ? "dry run, nothing written: " : "wrote " + Display(projectFile) + ": ") + std::to_string(p["steps"].size()) + " page(s), " +
                           std::to_string(choices) + " option(s), " + std::to_string(p["requiredFiles"].size()) + " item(s) always installed\n" + kept;
        for (const auto &n : notes) text += "note: " + n + "\n";
        std::string list;
        for (const auto &q : result.questions)
            if (!q.sure || options.all)
            {
                ++unsure;
                list += "  " + q.id + (q.answered ? "   (answered)" : "") + "\n    " + QuestionText(q);
            }
        if (unsure)
            text += "\nconfirm these guesses with the mod's author:\n" + list +
                    "  To change one, run this again with --force and --answer \"<question>=<numbers>\" for each (\"none\" for none), or edit fomod.json.\n";
        text += "next: check fomod.json against `fomod-tool help`, then run `fomod-tool build " + Arg(Display(mod)) + "`\n";
        if (options.dryRun) std::cerr << text;
        else Out(text);
        return 0;
    }

    int New(const std::vector<std::string> &args)
    {
        std::string target, name;
        bool force = false;
        InferOptions infer;
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--force") force = true;
            else if (args[i] == "--name" && i + 1 < args.size()) name = args[++i];
            else if (args[i] == "--infer") infer.on = true;
            else if (args[i] == "--ask") infer.on = infer.ask = true;
            else if (args[i] == "--dry-run") infer.dryRun = true;
            else if (args[i] == "--json") infer.json = true;
            else if (args[i] == "--all") infer.all = true;
            else if (args[i] == "--data" && i + 1 < args.size()) infer.data.push_back(args[++i]);
            else if (args[i] == "--skqe" && i + 1 < args.size()) infer.skqe = args[++i];
            else if (args[i] == "--masters" && i + 1 < args.size()) infer.masters = args[++i];
            else if (args[i] == "--answers" && i + 1 < args.size())
            {
                if (const auto problem = ReadAnswers(args[++i], infer.answers)) return Fail(*problem);
            }
            else if (args[i] == "--answer" && i + 1 < args.size())
            {
                const auto split = args[++i].rfind('=');
                const auto numbers = split == std::string::npos ? std::nullopt : ParseNumbers(args[i].substr(split + 1));
                if (!numbers) return Fail("--answer takes <question>=<numbers>, for example \"pages=1,3\" or \"pages=none\", not " + args[i]);
                infer.answers[args[i].substr(0, split)] = *numbers;
            }
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        if (!infer.on && (infer.dryRun || infer.json || infer.all || !infer.data.empty() || !infer.skqe.empty() || !infer.masters.empty() || !infer.answers.empty())) return Usage();
        if (infer.ask && infer.json) return Usage();
        if (!infer.masters.empty() && (!infer.skqe.empty() || !infer.data.empty())) return Fail("--masters takes the place of --skqe and --data: use one or the other");
        for (const auto &d : infer.data)
            if (std::error_code none; !fs::is_directory(fs::u8path(d), none)) return Fail("--data: " + d + " is not a folder");
        const fs::path mod = fs::u8path(target);
        std::error_code ec;
        if (!fs::is_directory(mod, ec)) return Fail(target + " is not a folder: lay the mod's files out in a folder first");
        const bool named = !name.empty();
        if (!named) name = Display(FolderOf(mod).filename());
        const fs::path fomodDir = ChildIgnoringCase(mod, u"fomod");
        const fs::path projectFile = fomodDir / "fomod.json";
        if (!force && !infer.dryRun && fs::exists(projectFile, ec))
            return Fail(Display(projectFile) + " already exists (--force replaces it)");
        const fs::path config = ChildIgnoringCase(fomodDir, u"ModuleConfig.xml");
        if (!force && !infer.dryRun && fs::exists(config, ec))
            return Fail("this mod already has an installer (" + Display(config) + "): run `fomod-tool export-json " + Arg(target) +
                        " --write` to edit it, or use --force to start over");
        json p = project::NewProject(name);
        std::string kept;
        const fs::path infoFile = ChildIgnoringCase(fomodDir, u"info.xml");
        if (fs::is_regular_file(infoFile, ec))
            if (auto b = tools::ReadFile(infoFile))
            {
                std::vector<project::Note> notes;
                json info = project::ImportInfo(ByteToString(*b), notes);
                if (!infer.json)
                    for (const auto &n : notes) Out("note: " + NoteLine(n));
                if (!info.is_null())
                {
                    p["info"] = info;
                    if (!named && info.contains("name") && !info["name"].get<std::string>().empty()) p["module"]["name"] = name = info["name"];
                    kept = "kept the contents of " + Display(infoFile) + " in it (build with --force the first time to replace it)\n";
                }
            }
        if (infer.on) return InferProject(mod, name, p, projectFile, kept, infer);
        fs::create_directories(fomodDir, ec);
        WriteBytes(projectFile, p.dump(2) + "\n");
        Out("wrote " + Display(projectFile) + "\n" + kept + "next: edit it (`fomod-tool help` describes the format), then run `fomod-tool build " +
            Arg(target) + "`\n");
        return 0;
    }

    int ExportJson(const std::vector<std::string> &args)
    {
        std::string target, outFile;
        bool write = false, force = false;
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--write") write = true;
            else if (args[i] == "--force") force = true;
            else if (args[i] == "--out" && i + 1 < args.size()) outFile = args[++i];
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty() || (write && !outFile.empty())) return Usage();
        const fs::path p = fs::u8path(target);
        std::error_code ec;
        ustr script;
        std::optional<ustr> info;
        fs::path writeTo;
        if (fs::is_regular_file(p, ec) && EqualsIgnoreCase(tools::FromPath(p.extension()), u".xml"))
        {
            auto bytes = tools::ReadFile(p);
            if (!bytes) return Fail("cannot read " + target);
            script = ByteToString(*bytes);
            const fs::path infoFile = ChildIgnoringCase(p.parent_path().empty() ? fs::path(".") : p.parent_path(), u"info.xml");
            if (fs::is_regular_file(infoFile, ec))
                if (auto b = tools::ReadFile(infoFile)) info = ByteToString(*b);
            writeTo = (p.parent_path().empty() ? fs::path(".") : p.parent_path()) / "fomod.json";
        }
        else
        {
            const auto archive = tools::ModArchive::Open(p, Wanted);
            ValidateOptions options;
            for (const auto &sp : kDefaultStopPatterns) options.stopPatterns.push_back(FromAscii(sp));
            options.lint = false;
            const auto reader = [&](const ustr &name) -> std::optional<std::vector<std::uint8_t>> {
                if (const auto *e = archive.Find(name)) return e->data;
                return std::nullopt;
            };
            const auto report = ValidateFomod(archive.FileList(), reader, options);
            if (!report.scriptPath) return Fail("no installer script (fomod/ModuleConfig.xml) in " + target);
            const auto bytes = reader(*report.scriptPath);
            if (!bytes) return Fail("cannot read " + Utf16ToUtf8(*report.scriptPath));
            script = ByteToString(*bytes);
            const ustr dir = path::GetDirectoryName(nstr(*report.scriptPath)).value_or(ustr());
            for (const auto &e : archive.Entries())
                if (!e.isDirectory && EqualsIgnoreCase(path::GetDirectoryName(nstr(e.name)).value_or(ustr()), dir) &&
                    EqualsIgnoreCase(path::GetFileName(uview(e.name)), u"info.xml"))
                    info = ByteToString(e.data);
            writeTo = p / tools::ToPath(dir) / "fomod.json";
            if (write && !fs::is_directory(p, ec)) return Fail("--write needs a mod folder; for an archive use --out <file>");
        }
        std::vector<project::Note> notes;
        const json result = project::Export(script, info, notes);
        const std::string text = result.dump(2) + "\n";
        if (!write && outFile.empty())
        {
            Out(text);
            for (const auto &n : notes) std::cerr << "note: " << NoteLine(n);
            return 0;
        }
        const fs::path dest = write ? writeTo : fs::u8path(outFile);
        if (!force && fs::exists(dest, ec)) return Fail(Display(dest) + " already exists (--force replaces it)");
        if (dest.has_parent_path()) fs::create_directories(dest.parent_path(), ec);
        WriteBytes(dest, text);
        for (const auto &n : notes) Out("note: " + NoteLine(n));
        Out("wrote " + Display(dest) + "\n");
        return 0;
    }

    int Build(const std::vector<std::string> &args)
    {
        std::string target, modArg;
        bool dryRun = false, force = false, asJson = false, strict = false, all = false;
        ValidateOptions options;
        for (const auto &p : kDefaultStopPatterns) options.stopPatterns.push_back(FromAscii(p));
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--dry-run") dryRun = true;
            else if (args[i] == "--all") all = true;
            else if (args[i] == "--force") force = true;
            else if (args[i] == "--json") asJson = true;
            else if (args[i] == "--strict") strict = true;
            else if (args[i] == "--no-lint") options.lint = false;
            else if (args[i] == "--mod" && i + 1 < args.size()) modArg = args[++i];
            else if (args[i] == "--stop-patterns" && i + 1 < args.size()) options.stopPatterns = LoadStopPatterns(args[++i]);
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        std::error_code ec;
        const fs::path t = fs::u8path(target);
        fs::path projectFile, mod;
        if (fs::is_directory(t, ec))
        {
            mod = t;
            projectFile = ChildIgnoringCase(t, u"fomod") / "fomod.json";
        }
        else
        {
            projectFile = t;
            const fs::path parent = t.parent_path().empty() ? fs::path(".") : t.parent_path();
            mod = EqualsIgnoreCase(tools::FromPath(FolderOf(parent).filename()), u"fomod") ? FolderOf(parent).parent_path() : parent;
        }
        if (!modArg.empty()) mod = fs::u8path(modArg);
        if (!fs::is_directory(mod, ec)) return Fail(Display(mod) + " is not a folder");
        const auto bytes = tools::ReadFile(projectFile);
        if (!bytes) return Fail("cannot read " + Display(projectFile) + (fs::is_directory(t, ec) ? " (run `fomod-tool new " + Arg(target) + "` to start one)" : ""));

        std::vector<project::Note> problems;
        json p;
        std::string text(bytes->begin(), bytes->end());
        if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
        try
        {
            p = json::parse(text, nullptr, true, true);
        }
        catch (const json::parse_error &e)
        {
            problems.push_back({"", std::string("not valid JSON: ") + e.what()});
        }
        if (problems.empty()) problems = project::Check(p);

        int exitCode = 1;
        const auto report = [&](bool written, const std::vector<std::string> &files, const CheckReport *check) {
            if (asJson)
            {
                json out = json::object();
                out["written"] = written;
                out["files"] = files;
                json errs = json::array();
                for (const auto &n : problems) errs.push_back(json{{"where", n.where}, {"message", n.message}});
                out["projectErrors"] = errs;
                json c = nullptr;
                if (check) exitCode = PrintCheck(*check, Display(mod), all, strict, true, &c);
                out["check"] = c;
                Out(out.dump() + "\n");
                return;
            }
            for (const auto &n : problems) Out(Display(projectFile) + ": " + (n.where.empty() ? "" : n.where + ": ") + "error: " + n.message + "\n");
            if (!problems.empty())
            {
                Out(std::to_string(problems.size()) + " error(s) in " + Display(projectFile) + "; nothing was written\n");
                return;
            }
            std::string list;
            for (const auto &f : files) list += (list.empty() ? "" : ", ") + f;
            Out((written ? "wrote " + list : "dry run, nothing written (would write " + list + ")") + "\n");
            if (check) exitCode = PrintCheck(*check, Display(mod), all, strict, false, nullptr);
        };
        if (!problems.empty())
        {
            report(false, {}, nullptr);
            return 1;
        }

        const std::string config = project::WriteModuleConfig(p);
        const auto infoXml = project::WriteInfo(p);
        const fs::path fomodDir = ChildIgnoringCase(mod, u"fomod");
        const fs::path configFile = ChildIgnoringCase(fomodDir, u"ModuleConfig.xml");
        const fs::path infoFile = ChildIgnoringCase(fomodDir, u"info.xml");
        if (!dryRun && !force && fs::exists(configFile, ec) && !WrittenByUs(configFile))
            return Fail(Display(configFile) + " wasn't written by fomod-tool: run `fomod-tool export-json " + Arg(Display(mod)) +
                        " --write` first if fomod.json doesn't hold it yet, then build with --force to replace it");
        if (!dryRun && !force && infoXml && fs::exists(infoFile, ec) && !WrittenByUs(infoFile))
            return Fail(Display(infoFile) + " wasn't written by fomod-tool: check that fomod.json's \"info\" holds what it should, "
                        "then build with --force to replace it");

        auto archive = tools::ModArchive::Open(mod, Wanted);
        archive.Put(ListedName(configFile, mod), std::vector<std::uint8_t>(config.begin(), config.end()));
        std::vector<std::string> files{Relative(configFile, mod)};
        if (infoXml)
        {
            archive.Put(ListedName(infoFile, mod), std::vector<std::uint8_t>(infoXml->begin(), infoXml->end()));
            files.push_back(Relative(infoFile, mod));
        }
        if (!dryRun)
        {
            fs::create_directories(fomodDir, ec);
            WriteBytes(configFile, config);
            if (infoXml) WriteBytes(infoFile, *infoXml);
        }
        CheckReport check;
        check.validation = ValidateFomod(archive.FileList(), [&](const ustr &name) -> std::optional<std::vector<std::uint8_t>> {
            if (const auto *e = archive.Find(name)) return e->data;
            return std::nullopt;
        }, options);
        check.findings = analysis::Analyze(p, ModFiles(archive, check.validation), Hasher(mod, check.validation));
        check.projectLabel = Display(projectFile);
        report(!dryRun, files, &check);
        return exitCode;
    }

    int Check(const std::vector<std::string> &args)
    {
        std::string target;
        bool asJson = false, strict = false, all = false;
        ValidateOptions options;
        for (const auto &p : kDefaultStopPatterns) options.stopPatterns.push_back(FromAscii(p));
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--json") asJson = true;
            else if (args[i] == "--strict") strict = true;
            else if (args[i] == "--all") all = true;
            else if (args[i] == "--no-lint") options.lint = false;
            else if (args[i] == "--stop-patterns" && i + 1 < args.size()) options.stopPatterns = LoadStopPatterns(args[++i]);
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        std::error_code ec;
        const fs::path t = fs::u8path(target);
        fs::path mod = t, projectFile;
        if (fs::is_regular_file(t, ec) && EqualsIgnoreCase(tools::FromPath(t.extension()), u".json"))
        {
            projectFile = t;
            const fs::path parent = t.parent_path().empty() ? fs::path(".") : t.parent_path();
            mod = EqualsIgnoreCase(tools::FromPath(FolderOf(parent).filename()), u"fomod") ? FolderOf(parent).parent_path() : parent;
        }
        auto archive = tools::ModArchive::Open(mod, Wanted);
        const auto reader = [&](const ustr &name) -> std::optional<std::vector<std::uint8_t>> {
            if (const auto *e = archive.Find(name)) return e->data;
            return std::nullopt;
        };
        CheckReport report;
        report.validation = ValidateFomod(archive.FileList(), reader, options);
        const ustr scriptDir = report.validation.scriptPath ? path::GetDirectoryName(nstr(*report.validation.scriptPath)).value_or(ustr()) : ustr(u"fomod");
        if (projectFile.empty() && fs::is_directory(mod, ec))
        {
            const fs::path candidate = mod / tools::ToPath(scriptDir) / "fomod.json";
            if (fs::is_regular_file(candidate, ec)) projectFile = candidate;
        }
        if (!projectFile.empty() && !fs::is_directory(mod, ec)) return Fail(Display(mod) + " is not a folder");

        json p;
        if (!projectFile.empty())
        {
            // the project is the source: check it, and that the built files are up to date
            auto bytes = tools::ReadFile(projectFile);
            if (!bytes) return Fail("cannot read " + Display(projectFile));
            std::string text(bytes->begin(), bytes->end());
            if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
            std::vector<project::Note> problems;
            try
            {
                p = json::parse(text, nullptr, true, true);
                problems = project::Check(p);
            }
            catch (const json::parse_error &e)
            {
                problems.push_back({"", std::string("not valid JSON: ") + e.what()});
            }
            if (!problems.empty())
            {
                for (const auto &n : problems) Out(Display(projectFile) + ": " + (n.where.empty() ? "" : n.where + ": ") + "error: " + n.message + "\n");
                Out(std::to_string(problems.size()) + " error(s) in " + Display(projectFile) + "; fix them before anything else can be checked\n");
                return 1;
            }
            report.projectLabel = Display(projectFile);
            const ustr configName = scriptDir + (scriptDir.empty() ? u"" : ustr(1, path::DirectorySeparatorChar)) + u"ModuleConfig.xml";
            const std::string expected = project::WriteModuleConfig(p);
            if (const auto *built = archive.Find(configName); !built)
                report.findings.push_back({Severity::Warning, "FOMOD125", "", "", "The project hasn't been built yet: run `fomod-tool build`."});
            else if (std::string(built->data.begin(), built->data.end()).find(project::kGeneratedMarker) == std::string::npos)
                report.findings.push_back({Severity::Warning, "FOMOD125", "", "",
                                           "ModuleConfig.xml wasn't built from fomod.json, so it doesn't install what fomod.json says: run `fomod-tool build --force`."});
            else if (std::string(built->data.begin(), built->data.end()) != expected)
                report.findings.push_back({Severity::Warning, "FOMOD125", "", "",
                                           "fomod.json changed since ModuleConfig.xml was built: run `fomod-tool build`."});
            // validate what the project builds, as build would write it
            archive.Put(Replace(configName, u'/', path::DirectorySeparatorChar), std::vector<std::uint8_t>(expected.begin(), expected.end()));
            if (const auto info = project::WriteInfo(p))
                archive.Put(scriptDir + (scriptDir.empty() ? u"" : ustr(1, path::DirectorySeparatorChar)) + u"info.xml",
                            std::vector<std::uint8_t>(info->begin(), info->end()));
            report.validation = ValidateFomod(archive.FileList(), reader, options);
        }
        else if (report.validation.scriptPath)
        {
            // no project: look at the installer through the project it exports to
            const auto bytes = reader(*report.validation.scriptPath);
            try
            {
                std::vector<project::Note> notes;
                std::optional<ustr> info;
                for (const auto &e : archive.Entries())
                    if (!e.isDirectory && EqualsIgnoreCase(path::GetDirectoryName(nstr(e.name)).value_or(ustr()), scriptDir) &&
                        EqualsIgnoreCase(path::GetFileName(uview(e.name)), u"info.xml"))
                        info = ByteToString(e.data);
                if (bytes) p = project::Export(ByteToString(*bytes), info, notes);
                if (!p.is_null() && !project::Check(p).empty()) p = nullptr;
            }
            catch (const std::exception &)
            {
                p = nullptr; // the validator has already said why it can't be read
            }
            report.projectLabel = Display(t) + ":" + Utf16ToUtf8(Replace(*report.validation.scriptPath, u'\\', u'/'));
        }
        if (!p.is_null())
        {
            const auto findings = analysis::Analyze(p, ModFiles(archive, report.validation), Hasher(mod, report.validation));
            report.findings.insert(report.findings.end(), findings.begin(), findings.end());
        }
        return PrintCheck(report, Display(t), all, strict, asJson, nullptr);
    }

    int Lint(const std::vector<std::string> &args)
    {
        std::string target;
        bool asJson = false, strict = false, schema = true;
        for (const auto &a : args)
        {
            if (a == "--json") asJson = true;
            else if (a == "--strict") strict = true;
            else if (a == "--no-schema") schema = false;
            else if (target.empty()) target = a;
            else return Usage();
        }
        if (target.empty()) return Usage();
        const auto p = std::filesystem::u8path(target);
        std::vector<Diagnostic> all;
        if (std::filesystem::is_regular_file(p) && (p.extension() == ".xml" || p.extension() == ".XML"))
        {
            auto bytes = tools::ReadFile(p);
            if (!bytes) throw std::runtime_error("cannot read " + target);
            all = LintXml(*bytes, ustr(), schema);
        }
        else
        {
            // every XML file in the fomod folder of an archive / unpacked mod
            const auto archive = tools::ModArchive::Open(p);
            for (const auto &e : archive.Entries())
            {
                if (e.isDirectory) continue;
                const auto dir = path::GetFileName(path::GetDirectoryName(e.name));
                if (!dir || !EqualsIgnoreCase(*dir, u"fomod") || !EqualsIgnoreCase(path::GetExtension(e.name), u".xml")) continue;
                auto d = LintXml(e.data, e.name, schema);
                all.insert(all.end(), d.begin(), d.end());
            }
        }
        if (asJson)
        {
            ValidationReport r;
            r.diagnostics = all;
            Out(Utf16ToUtf8(SerializeReport(r)) + "\n");
        }
        else
        {
            for (const auto &d : all) Out(Describe(d, target));
            PrintSummary(all);
        }
        return ExitCode(all, strict);
    }

    int Format(const std::vector<std::string> &args)
    {
        std::string target;
        int indent = 2;
        bool write = false;
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--write") write = true;
            else if (args[i] == "--indent" && i + 1 < args.size()) indent = std::stoi(args[++i]);
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        const auto p = std::filesystem::u8path(target);
        auto bytes = tools::ReadFile(p);
        if (!bytes) throw std::runtime_error("cannot read " + target);
        const std::string formatted = FormatXml(*bytes, indent);
        if (write)
        {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(formatted.data(), static_cast<std::streamsize>(formatted.size()));
            if (!out) throw std::runtime_error("cannot write " + target);
        }
        else
            Out(formatted);
        return 0;
    }
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    // argv arrives in the ANSI code page; take the real (UTF-16) command line instead.
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    std::vector<std::string> all;
    for (int i = 0; i < wargc; ++i)
    {
        const std::wstring w = wargv[i];
        all.push_back(Utf16ToUtf8(ustr(w.begin(), w.end())));
    }
    LocalFree(wargv);
#else
    std::vector<std::string> all(argv, argv + argc);
#endif
    (void)argc;
    (void)argv;
    if (all.size() < 2) return Usage();
    if (all.size() > 2 && (all[2] == "--help" || all[2] == "-h"))
    {
        Out(fomod::project::HelpText());
        return 0;
    }
    const std::string command = all[1];
    const std::vector<std::string> args(all.begin() + 2, all.end());
    try
    {
        if (command == "--version" || command == "version")
        {
            Out("fomod-tool " FOMOD_TOOL_VERSION "\n");
            return 0;
        }
        if (command == "help" || command == "--help" || command == "-h")
        {
            Out(project::HelpText());
            return 0;
        }
        if (command == "schema")
        {
            Out(project::JsonSchema());
            return 0;
        }
        if (command == "new") return New(args);
        if (command == "export-json") return ExportJson(args);
        if (command == "build") return Build(args);
        if (command == "check") return Check(args);
        if (command == "validate") return Validate(args);
        if (command == "lint") return Lint(args);
        if (command == "format") return Format(args);
        return Usage();
    }
    catch (const std::exception &e)
    {
        std::cerr << "fomod-tool: " << Utf16ToUtf8(DescribeException(e)) << "\n";
        return 2;
    }
}
