# xqe-fomod-tool

A C++ FOMOD installer and FOMOD validation toolkit, built from the scripting source of
Vortex's [fomod-installer](https://github.com/Nexus-Mods/fomod-installer).

* **`ModInstaller.Native`** (`.dll` on Windows, `.so` on Linux): a C++20 reimplementation of
  fomod-installer's Native AOT library. Same file names, same C ABI
  (`include/ModInstaller.Native.h`), same behaviour; XML FOMOD scripts 1.0 to 5.0.
* **`fomod-tool`**: validates a FOMOD the way an install sees it, lints its XML, and
  pretty-prints it.
* **`validate_fomod`**: the validator, exported from the library
  (`include/FomodValidator.h`).

Built with MSVC 14.44 on Windows and GCC on Linux; dependencies come from vcpkg. No Node.js
or .NET is needed to build or use it.

```
scripts\build-windows.cmd        # Windows: build + test
scripts/build-linux.sh           # Linux / WSL: build + test
```

## Documentation

| doc | covers |
|---|---|
| [docs/building.md](docs/building.md) | toolchain, vcpkg, build scripts, CI |
| [docs/releasing.md](docs/releasing.md) | cutting a release: GitHub and the two Nexus Mods files |
| [docs/fomod-tool.md](docs/fomod-tool.md) | `validate`, `lint`, `format`, and every diagnostic code |
| [docs/abi.md](docs/abi.md) | the C ABI, its memory contract, `validate_fomod` |
| [docs/testing.md](docs/testing.md) | the test runner, test data, comparing against the .NET build |
| [docs/differences.md](docs/differences.md) | where this build deliberately differs from the .NET build |
| [docs/provenance.md](docs/provenance.md) | what came from upstream and how to refresh it |

## License

GPL-3.0 (see [LICENSE](LICENSE)), as is the fomod-installer code it is derived from.
