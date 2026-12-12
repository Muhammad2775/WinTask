/*
 * WinTask.cpp
 * Sole application entry point for WinTask.
 *
 * Build target: Windows x64, C++26, Clang 23.1.5 using the MSVC STL and
 * Microsoft Build Tools for Visual Studio 2026. Enable AVX2 for the optional
 * 256-bit queue-slot transfer experiment (Clang-cl: /arch:AVX2).
 *
 * All substantive components are header-based by design. This translation
 * unit only starts the command-line interface and translates fatal startup
 * exceptions into a clear process exit code.
 */

#include "SystemInterface.hpp"

#include <exception>
#include <iostream>

int main() {
    try {
        const wintask::SystemInterface application{};
        return application.Run();
    } catch (const std::exception& exception) {
        std::cerr << "Fatal WinTask error: " << exception.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "Fatal WinTask error: unknown non-standard exception.\n";
        return 2;
    }
}
