// fomod-tool: create and edit FOMODs through a JSON project file, validate a FOMOD, lint /
// pretty-print its XML. `fomod-tool help` (tools/project_text.cpp) is the full reference.
//
//   fomod-tool new <mod folder> [--name <text>] [--force]
//   fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]
//   fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json] [--strict] [--no-lint] [--stop-patterns <file>]
//   fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]
//   fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema]
//   fomod-tool format <file.xml> [--indent N] [--write]
//   fomod-tool schema | help | --version
//
// Exit code: 0 = no errors (with --strict: no errors or warnings), 1 = problems found,
// 2 = usage or I/O error.
#include "archive.hpp"
#include "delegates.hpp"
#include "dotnet.hpp"
#include "installer.hpp"
#include "json.hpp"
#include "project.hpp"
#include "validator.hpp"
#include "xmlscript.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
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
                     "  fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]\n"
                     "  fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json] [--strict] [--no-lint] [--stop-patterns <file>]\n"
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

    int New(const std::vector<std::string> &args)
    {
        std::string target, name;
        bool force = false;
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--force") force = true;
            else if (args[i] == "--name" && i + 1 < args.size()) name = args[++i];
            else if (target.empty()) target = args[i];
            else return Usage();
        }
        if (target.empty()) return Usage();
        const fs::path mod = fs::u8path(target);
        std::error_code ec;
        if (!fs::is_directory(mod, ec)) return Fail(target + " is not a folder: lay the mod's files out in a folder first");
        const bool named = !name.empty();
        if (!named) name = Display(FolderOf(mod).filename());
        const fs::path fomodDir = ChildIgnoringCase(mod, u"fomod");
        const fs::path projectFile = fomodDir / "fomod.json";
        if (!force && fs::exists(projectFile, ec))
            return Fail(Display(projectFile) + " already exists (--force replaces it)");
        const fs::path config = ChildIgnoringCase(fomodDir, u"ModuleConfig.xml");
        if (!force && fs::exists(config, ec))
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
                for (const auto &n : notes) Out("note: " + NoteLine(n));
                if (!info.is_null())
                {
                    p["info"] = info;
                    if (!named && info.contains("name") && !info["name"].get<std::string>().empty()) p["module"]["name"] = info["name"];
                    kept = "kept the contents of " + Display(infoFile) + " in it (build with --force the first time to replace it)\n";
                }
            }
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
        bool dryRun = false, force = false, asJson = false, strict = false;
        ValidateOptions options;
        for (const auto &p : kDefaultStopPatterns) options.stopPatterns.push_back(FromAscii(p));
        for (std::size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == "--dry-run") dryRun = true;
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

        const auto report = [&](bool written, const std::vector<std::string> &files, const ValidationReport *validation) {
            if (asJson)
            {
                json out = json::object();
                out["written"] = written;
                out["files"] = files;
                json errs = json::array();
                for (const auto &n : problems) errs.push_back(json{{"where", n.where}, {"message", n.message}});
                out["projectErrors"] = errs;
                out["validation"] = validation ? json::parse(Utf16ToUtf8(SerializeReport(*validation))) : json(nullptr);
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
            if (validation) PrintReport(*validation, Display(mod));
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
        const auto validation = ValidateFomod(archive.FileList(), [&](const ustr &name) -> std::optional<std::vector<std::uint8_t>> {
            if (const auto *e = archive.Find(name)) return e->data;
            return std::nullopt;
        }, options);
        report(!dryRun, files, &validation);
        return ExitCode(validation.diagnostics, strict);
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
