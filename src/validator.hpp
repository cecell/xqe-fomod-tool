// FOMOD validation and XML linting (additions; not part of the original C# library).
//
// ValidateFomod checks an existing FOMOD against everything the installer relies on:
// script discovery, encoding, well-formedness, the XmlScript XSD (all errors, with
// positions), whether this installer can actually load it, and the references inside it
// (sources, images, flags, names) resolved against the archive's file list exactly the way
// an install resolves them.
//
// LintXml is an xmllint-style pass (same libxml2 engine) plus FOMOD style rules, and
// FormatXml pretty-prints a document like `xmllint --format`.
#pragma once

#include "text.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace fomod
{
    enum class Severity { Error, Warning, Info };
    const char16_t *ToString(Severity s);

    struct Diagnostic
    {
        Severity severity = Severity::Error;
        ustr code;    // stable identifier, e.g. FOMOD014
        ustr message;
        ustr file;    // archive-relative path ("" when not file specific)
        int line = 0; // 1-based, 0 = unknown
        int column = 0;
    };

    struct ValidationReport
    {
        nstr scriptPath;          // the installer script that would be used
        nstr scriptVersion;       // e.g. "5.0"
        bool loadable = false;    // the installer can load the script (validate=true)
        std::vector<Diagnostic> diagnostics;

        int Count(Severity s) const;
        bool Valid() const { return Count(Severity::Error) == 0; }
    };

    // Reads an archive-relative file; nullopt when it cannot be read.
    using FileReader = std::function<std::optional<std::vector<std::uint8_t>>(const ustr &path)>;

    struct ValidateOptions
    {
        std::vector<ustr> stopPatterns; // used to find the path prefix for script.xml mods
        bool lint = true;               // include the style rules of LintXml
    };

    ValidationReport ValidateFomod(const std::vector<ustr> &modArchiveFileList, const FileReader &read,
                                   const ValidateOptions &options = {});

    // Lints one XML document (bytes as stored in the archive).
    std::vector<Diagnostic> LintXml(const std::vector<std::uint8_t> &bytes, const ustr &fileName, bool schemaCheck);

    // Pretty-prints (xmllint --format). Throws NetException on malformed input.
    std::string FormatXml(const std::vector<std::uint8_t> &bytes, int indent = 2);

    ustr SerializeReport(const ValidationReport &report);
}
