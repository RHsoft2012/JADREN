# Jadren

Jadren is an experimental systems and compute programming language focused on
safe native performance, predictable memory behaviour, data-parallel workloads,
and practical Unity integration.

**Windows x64 0.1.3-preview.14** is available as a portable ZIP and an
installer. Get the signed packages, SHA-256 checksums and detached signatures
from [Downloads](https://jadren.rhsoft.eu/downloads.html) or
[GitHub Releases](https://github.com/RHsoft2012/JADREN/releases/tag/v0.1.3-preview.14).

This is an experimental compiler for evaluation and integration testing.
The Windows update improves diagnostics for unknown calls and missing
parentheses, LLVM discovery and the installer. The other downloads,
including Linux and the Unity Integration Bundle, remain on `0.1.3-preview.13`.

## Windows x64 portable ZIP

Extract the entire ZIP. Keep `bin\LLVM-C.dll` beside `jadren.exe`.
Jadren uses a self-signed certificate for `Roman Hladky, C=SK` without a
timestamp. Windows may show an unknown publisher. [Check the download](docs/GETTING_STARTED.md#verify-the-windows-download)
before running it and keep Windows security protections enabled.
If Windows reports a missing `VCRUNTIME140.dll`, install the
[Microsoft Visual C++ v14 Redistributable for x64](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170).

### Check the example

Open PowerShell in the extracted folder containing `bin` and `examples`.
An unqualified `jadren` can select an older installation on PATH.
Use the explicit path for the ZIP.

```powershell
.\bin\jadren.exe version
.\bin\jadren.exe check .\examples\hello.jdn
```

For the 0.1.3 preview, expect `jadren 0.1.3` and a `checked` line with
`14 syntax tokens` and `1 top-level items`. This check requires no separate
LLVM installation. It validates the source without running the program.

### Build and run

Install `LLVM-22.1.8-win64.exe` from the
[official LLVM 22.1.8 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-22.1.8).
Set the installation folder for this PowerShell session. Adjust the path if
you selected a different location. Its `bin` folder must contain `clang.exe`,
`lld-link.exe` and `llvm-dlltool.exe`.

```powershell
$env:JADREN_LLVM_PREFIX = "$env:ProgramFiles\LLVM"
.\bin\jadren.exe doctor
.\bin\jadren.exe build .\examples\hello.jdn --profile release -o .\hello.exe
.\hello.exe
.\bin\jadren.exe run .\examples\hello.jdn --profile release -o .\run.exe
```

Check that `doctor` reports LLVM 22.1.8 at the selected location.
Both `.\hello.exe` and `run` should print `Hello, Jadren`.

## What Jadren is for

Jadren is designed for programs where data layout, predictable work, and an
explicit native boundary matter:

- game and simulation kernels;
- contiguous CPU and SIMD workloads;
- native libraries called from C# or Unity;
- bounded GPU compute operations;
- real-time code that must make allocation and ownership visible.

It does not promise that translating an object-heavy C# method automatically
makes it faster. The meaningful comparison is an equivalent algorithm with the
same data layout, precision, synchronization, and target hardware.

## Project goals

- safe defaults with explicit `unsafe`, FFI, and external-system boundaries;
- native CPU code with scalar and SIMD variants;
- ARM64/NEON and GPU compute paths for supported workloads;
- predictable allocation behaviour for real-time code;
- generated C ABI and C# bindings for Unity;
- one source model with capability-aware target selection and fallbacks.

## A small Jadren program

```jadren
module examples.hello

fn main() {
    print("Hello, Jadren")
}
```

The public repository is source-first. With Rust 1.97.0 and the pinned LLVM
toolchain available, the program can be checked, built, and run with:

```powershell
cargo run -p jadren-cli -- check examples/hello.jdn
cargo run -p jadren-cli -- build examples/hello.jdn
cargo run -p jadren-cli -- run examples/hello.jdn
```

## VS Code workflow on Windows

The local VS Code package provides syntax and LSP support, **Jadren: Debug
Current File** for a debug build with native breakpoints, and **Jadren: Build
Release EXE** for a standalone optimized executable. The latter writes
the executable to the configured release output location without starting a
debugger. See the
[VS Code extension guide](docs/VSCODE_EXTENSION.md) for installation and
configuration details.

## Windows desktop preview

The repository also contains `examples/windows-desktop-preview.jdn`: a tested
Windows x86-64 vertical slice that creates a native Win32 window. Direct Jadren
UI functions define labels, status text, buttons, dimensions, `0xRRGGBB`
colours, and corner radii in Jadren source. It is deliberately bounded preview
API, not a released
cross-platform GUI framework. See
[Getting started](docs/GETTING_STARTED.md#windows-desktop-preview) for the
build and launch command.

## Documentation

- [Getting started](docs/GETTING_STARTED.md) — requirements and first build;
- [Language overview](docs/LANGUAGE_OVERVIEW.md) — syntax, types, and safety;
- [Compiler and platforms](docs/COMPILER_AND_PLATFORMS.md) — capability policy;
- [Unity integration](docs/UNITY_INTEGRATION.md) — native and C# boundaries;
- [Unity project guide](docs/UNITY_PROJECT_GUIDE.md) — scene setup and testing;
- [Jadren Animation System](docs/ANIMATION_SYSTEM.md) — bounded animation path;
- [VS Code extension](docs/VSCODE_EXTENSION.md) — editor support;
- [Versioning](docs/VERSIONING.md) — release lines and compatibility.
- [Public roadmap](docs/ROADMAP.md) — user-facing next steps;
- [Security](SECURITY.md) — responsible reporting;
- [Contributing](CONTRIBUTING.md) — changes and development expectations.

## Unity distribution

Get the versioned **Unity Integration Bundle** from
[Downloads](https://jadren.rhsoft.eu/downloads.html). The public source
repository contains the [integration guide](docs/UNITY_INTEGRATION.md).
Keep the packages, native plugins, samples and documentation from the
same bundle together. Preview.14 leaves that bundle unchanged.

## Current scope

The reference compiler is written in Rust. The most mature local development
path is Windows x86-64 with LLVM and Unity native integration. Linux x86-64,
Android ARM64/NEON, and bounded GPU backends have separate capability gates.
Platform support is claimed only when the matching artifact was built and the
stated workload was executed on matching hardware.

The 0.1 preview deliberately does not claim full Unity Mecanim parity, general
GPU-kernel portability, broad mobile coverage, signed production packages, or
universal performance improvements.

## Versioning

The current language edition is `0.1-draft`. Syntax, diagnostics, ABI details,
and standard APIs may still change before the first stable edition. Examples
and release notes will describe user-visible migrations.

## License

Jadren is dual-licensed under Apache-2.0 or MIT, at your option.
