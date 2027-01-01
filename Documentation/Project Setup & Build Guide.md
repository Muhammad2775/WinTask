# WinTask Project Setup & Build Guide

This guide explains how to prepare the Windows x64 build environment, configure and build WinTask, run its validation/benchmark menu, and create the offline benchmark visualizations.

## 1. Supported environment

| Component | Requirement |
|---|---|
| Operating system | Windows 10/11 x64 (authoritative target) |
| C++ compiler | 64-bit Clang-cl **23.1.0 or newer** |
| Standard library and SDK | Microsoft STL, Windows SDK, and Visual Studio 2026 C++ Build Tools |
| C++ language mode | C++26; the CMake configuration does not fall back to an older standard |
| CMake | **4.3.2 or newer** |
| Build generator | Ninja (latest version preferred; older versions are supported) |
| Python | CPython **3.13.4 or newer**, required for `Visualizer.py` and validator case TC-035 |
| Python package | Matplotlib, required for offline visualizations and TC-035 |

The recorded Windows build used Clang-cl 23.1.5, CMake 4.3.2, Ninja 1.13.2, and the Microsoft STL. Clang-cl 23.1.5 is the tested version, but the project's minimum supported compiler is 23.1.0. The CMake configuration enforces that 23.1.0 minimum.

The Python minimum in this guide is 3.13.4. The README currently describes Python 3.14 or newer; this guide documents the requested 3.13.4+ compatibility floor for the offline visualizer. Python is not needed to compile `WinTask.exe`.

WinTask has no external C++ package dependencies. AVX2 is enabled by default for the optional slot-copy experiment, but the engine checks CPU/OS support at runtime before using it.

## 2. Install the C++ toolchain

### 2.1 Visual Studio 2026 Build Tools

Install [Visual Studio 2026 Build Tools](https://visualstudio.microsoft.com/downloads/) with the C++ build tools, Microsoft STL, and a Windows SDK. In the Visual Studio Installer, select the **Desktop development with C++** workload and ensure the MSVC toolset and Windows SDK components are included. The compiler must target `x86_64-pc-windows-msvc` and use the Microsoft STL.

### 2.2 Clang-cl

Install a 64-bit LLVM/Clang package that includes `clang-cl.exe`, version **23.1.0 or newer**. LLVM releases are available from [llvm/llvm-project Releases](https://github.com/llvm/llvm-project/releases). You can install the Clang tools through the Visual Studio Installer or install LLVM separately. If installed separately, make sure the folder containing `clang-cl.exe` is on `PATH`.

Open **Developer PowerShell for VS 2026** (or the corresponding x64 Native Tools Command Prompt) so the Microsoft linker, STL, and Windows SDK environment is available. Verify:

```powershell
clang-cl --version
where.exe clang-cl
```

The version must be 23.1.0 or newer and the target should be Windows x64. If `clang-cl` is not recognized, add its `bin` folder to the system or user `Path`, save the change, and open a new terminal.

## 3. Install CMake and Ninja

Both tools must be discoverable on `PATH` because the build commands below use the Ninja generator. If either is already installed, check it in PowerShell:

```powershell
cmake --version
ninja --version
```

### 3.1 CMake requirement (4.3.2+)

WinTask requires **CMake 4.3.2 or newer**. If CMake is missing or older:

1. Download a current Windows x64 installer from the [official CMake download page](https://cmake.org/download/).
2. Run the installer and enable the option to add CMake to `PATH` (for all users or the current user).
3. If that option was unavailable, add the installed `bin` directory (commonly `C:\Program Files\CMake\bin`) to **System Properties → Environment Variables → Path**.
4. Save the change, open a new terminal, and verify `cmake --version` reports 4.3.2 or newer.

If you use the VS Code CMake Tools extension, set its **CMake Path** setting to the installed `cmake.exe` when automatic detection does not find it.

### 3.2 Ninja requirement

Ninja is the generator used in this guide. The latest release is preferred; an older version also works.

If `ninja --version` is not recognized:

1. Download the Windows archive (usually named `ninja-win.zip`) from [Ninja releases](https://github.com/ninja-build/ninja/releases).
2. Extract `ninja.exe` into a permanent folder, such as `C:\Tools\Ninja`.
3. Add that folder to the user or system `Path`.
4. Save the change, open a new terminal, and verify `ninja --version` prints a version.

Do not add the ZIP file itself to `Path`; add the directory containing `ninja.exe`.

## 4. Install Python for visualization (optional for C++ builds)

Install CPython 3.13.4 or newer from the [official Python downloads page](https://www.python.org/downloads/). In the installer, include the Python Launcher for Windows. Confirm the interpreter selected by the launcher meets the minimum:

```powershell
py -3 --version
py -3 -c "import sys; print(sys.executable); print(sys.version)"
```

Install Matplotlib into that same launcher-selected interpreter:

```powershell
py -3 -m pip install --upgrade pip
py -3 -m pip install matplotlib
py -3 -c "import matplotlib; print(matplotlib.__version__)"
```

The C++ validator's TC-035 invokes `py -3` directly to check and run the visualizer. Therefore Matplotlib must be importable by `py -3`; installing it only in a separate virtual environment may not satisfy that test. If you use a virtual environment for manual visualizer runs, install Matplotlib there as well.

## 5. Get the project

Clone the repository, or open the existing project directory in a terminal:

```powershell
git clone https://github.com/Muhammad2775/WinTask.git
Set-Location .\WinTask
```

Run all configuration and executable commands from the repository root. The validator locates `Visualizer.py` relative to the working directory, and benchmark CSV files are written there by default.

## 6. Configure and build

Use **Developer PowerShell for VS 2026** so Clang-cl can find the Microsoft STL, linker, and Windows SDK. From the repository root, configure a Release build with Ninja:

```powershell
cmake -S . -B build -G Ninja `
  -DCMAKE_CXX_COMPILER=clang-cl `
  -DCMAKE_BUILD_TYPE=Release
```

Then build the single C++ executable:

```powershell
cmake --build build --target WinTask --parallel
```

The executable is `build\WinTask.exe`. CMake verifies the Windows x64 target, Clang-cl version, and Microsoft STL. If configuration reports a missing STL or Windows SDK, reopen the Visual Studio developer shell and confirm the C++ Build Tools and Windows SDK components are installed.

To disable compilation of the optional AVX2 transfer path:

```powershell
cmake -S . -B build -G Ninja `
  -DCMAKE_CXX_COMPILER=clang-cl `
  -DCMAKE_BUILD_TYPE=Release `
  -DWINTASK_ENABLE_AVX2=OFF
```

If the `build` folder was previously configured with a different compiler or generator, configure into a new build directory (for example, `build-clang`) rather than reusing the incompatible CMake cache.

### VS Code

Open the repository root in VS Code. The command-line build above does not require a VS Code extension. For IDE integration, install the CMake Tools extension, select Ninja as the generator and Clang-cl as the C++ compiler, and make sure the VS Code terminal has the Visual Studio 2026 developer environment. The extension must use CMake 4.3.2+.

## 7. Run WinTask

Launch from the repository root so the validator can find the Python visualizer and benchmark output files stay in the project directory:

```powershell
.\build\WinTask.exe
```

The command-line menu offers:

1. **Run Validator** — execute the 40 validation cases.
2. **Run Benchmark** — run the default 1,000,000-request workload and write `BenchmarkResults.csv` and `BenchmarkSummary.csv`.
3. **Run Full Evaluation** — run validation, then benchmark only if validation passes.
4. **Exit** — close the application.

The benchmark output files are written to the current working directory, not beside the executable. Benchmark results and visualizations are ignored by Git.

## 8. Run the offline visualizer

After a benchmark completes, run from the project root:

```powershell
py -3 .\Visualizer.py
```

Or provide explicit input and output paths:

```powershell
py -3 .\Visualizer.py `
  --results .\BenchmarkResults.csv `
  --summary .\BenchmarkSummary.csv `
  --output-dir .\Visualizations
```

The script validates the CSV files and writes `Visualizations\LatencyPercentiles.csv` and four PNG charts. It uses Matplotlib, does not modify its CSV inputs, and calculates successful-request latency percentiles using nearest rank.

## 9. Troubleshooting

### CMake reports a version or compiler error

- Verify `cmake --version` is 4.3.2 or newer.
- Verify `clang-cl --version` is 23.1.0 or newer.
- Reopen the Visual Studio 2026 developer shell and ensure `clang-cl`, the Microsoft STL, and the Windows SDK are available.
- Configure a fresh build directory if the existing one has a cache created with a different compiler or generator.

### Ninja or CMake is not recognized

Confirm the directory containing `ninja.exe` or `cmake.exe` is on `PATH`, then open a new terminal. Re-run `ninja --version` or `cmake --version`.

### CMake cannot find the Microsoft STL or Windows SDK

Install the Visual Studio 2026 C++ Build Tools and Windows SDK, then configure from Developer PowerShell for VS 2026. A standalone Clang installation alone is not sufficient for the authoritative Windows build.

### Validator reports Python/Matplotlib unavailable

Check `py -3 --version` and `py -3 -c "import matplotlib"`. Install Matplotlib with `py -3 -m pip install matplotlib` into the interpreter selected by the launcher. Run `WinTask.exe` from the repository root so TC-035 can locate `Visualizer.py`.

### Visualizer cannot find benchmark files

Run a benchmark first, or pass the correct `--results` and `--summary` paths. By default, the C++ application writes the two CSV files in its current working directory.

## 10. Project documentation and implementation notes

- [README.md](../README.md) describes the project, runtime behavior, recorded benchmark and overall design.
- [Design & Specification Document.md](./Design%20%26%20Specification%20Document.md) documents architecture and requirements.
- [Test Case Specification & Execution Record.md](./Test%20Case%20Specification%20%26%20Execution%20Record.md) records the 40-case test suite and its recorded Windows results.
- `CMakeLists.txt` is authoritative for the enforced CMake and compiler version checks and build options.

The recorded 40/40 validation result and benchmark numbers describe a particular Windows x64 environment. Performance varies by machine, OS, toolchain, workload and build configuration; the 1,000,000 completed requests/second objective is a stretch target, not a guarantee.
