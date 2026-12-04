// fomod-tool: validate a FOMOD, lint / pretty-print its XML.
//
//   fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]
//   fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema]
//   fomod-tool format <file.xml> [--indent N] [--write]
//
// Exit code: 0 = no errors (with --strict: no errors or warnings), 1 = problems found,
// 2 = usage or I/O error.
#include "archive.hpp"
#include "delegates.hpp"
#include "dotnet.hpp"
#include "installer.hpp"
#include "json.hpp"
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
                     "  fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]\n"
                     "  fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema] [--strict]\n"
                     "  fomod-tool format <file.xml> [--indent N] [--write]\n"
                     "  fomod-tool --version\n";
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
        {
            Out(target + ": " + (report.scriptPath ? "script " + Utf16ToUtf8(*report.scriptPath) : std::string("no installer script")) +
                (report.scriptVersion ? " (XmlScript " + Utf16ToUtf8(*report.scriptVersion) + ")" : "") +
                (report.scriptPath ? (report.loadable ? ", loads in the installer" : ", does NOT load in the installer") : "") + "\n");
            for (const auto &d : report.diagnostics) Out(Describe(d, target));
            PrintSummary(report.diagnostics);
        }
        return ExitCode(report.diagnostics, strict);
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
    const std::string command = all[1];
    const std::vector<std::string> args(all.begin() + 2, all.end());
    try
    {
        if (command == "--version" || command == "version")
        {
            Out("fomod-tool " FOMOD_TOOL_VERSION "\n");
            return 0;
        }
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
