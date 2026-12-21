# xqe-fomod-tool

A C++ FOMOD installer and FOMOD validation toolkit, built from the scripting source of
Vortex's [fomod-installer](https://github.com/Nexus-Mods/fomod-installer).

* **`ModInstaller.Native`** (`.dll` on Windows, `.so` on Linux): a C++20 reimplementation of
  fomod-installer's Native AOT library. Same file names, same C ABI
  (`ModInstaller.Native.h`), same behaviour; XML FOMOD scripts 1.0 to 5.0.
* **`fomod-tool`**: creates and edits FOMODs through a JSON project file, validates a FOMOD
  the way an install sees it, lints its XML, and pretty-prints it. Creating and editing are
  made for AI agents: `fomod-tool help` is a complete reference an agent can work from alone.
* **`validate_fomod`**: the validator, exported from the library (`FomodValidator.h`).

Runs on 64-bit Windows and on 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04 and later,
current Arch); nothing else needs to be installed.

## fomod-tool

```
fomod-tool new <mod folder> [--name <text>] [--force]
fomod-tool new <mod folder> --infer [--ask] [--answer <question>=<numbers>]... [--data <folder>]...
fomod-tool export-json <archive|mod folder|ModuleConfig.xml> [--write | --out <file>] [--force]
fomod-tool build <mod folder|fomod.json> [--mod <folder>] [--dry-run] [--force] [--json] [--all] [--strict]
fomod-tool check <mod folder|archive|fomod.json> [--json] [--all] [--strict]
fomod-tool validate <archive|folder> [--json] [--stop-patterns <file>] [--no-lint] [--strict]
fomod-tool lint <file.xml|archive|folder> [--json] [--no-schema] [--strict]
fomod-tool format <file.xml> [--indent N] [--write]
fomod-tool schema | help | --version
```

`new` starts a project (`fomod/fomod.json`), `export-json` turns an existing FOMOD into one,
and `build` writes `fomod/ModuleConfig.xml` and `fomod/info.xml` from it, then checks the
result. `check` reviews any FOMOD for what the installer will really do: files never
installed, conditions that can never hold, accidental overwrites, files in the wrong folder. Archives are anything libarchive reads (zip, 7z, rar, tar...). Exit code: 0 = no
errors (`--strict`: no errors or warnings), 1 = problems found, 2 = usage or I/O error.

## Building

Built with MSVC 14.44 on Windows and GCC on Linux; dependencies come from vcpkg. No Node.js
or .NET is needed to build or use it.

```
scripts\build-windows.cmd        # Windows: build + test
scripts/build-linux.sh           # Linux / WSL: build + test
```

## Documentation

The [wiki](https://github.com/cecell/xqe-fomod-tool/wiki) covers every diagnostic code, the C
ABI and its memory contract, building, testing and releasing.

## License

GPL-3.0 (see `LICENSE`), as is the fomod-installer code it is derived from. Third-party
licenses are in `THIRD_PARTY_NOTICES.md` and `LICENSES/` in each release.
