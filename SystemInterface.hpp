/*
 * SystemInterface.hpp
 * Minimal command-line coordinator for the WinTask C++26 application.
 *
 * This header deliberately contains no queue or request-processing logic. It
 * exposes four operations only: the forty-case validator, the benchmark, a
 * validation-gated full evaluation, and clean exit. The validator and
 * benchmark both exercise the same WinTaskEngine implementation.
 */

#pragma once

#include "WinTaskBenchmark.hpp"
#include "WinTaskValidator.hpp"

#include <iostream>
#include <limits>
#include <string>
#include <string_view>

namespace wintask {

    class SystemInterface final {
    public:
        [[nodiscard]] int Run(std::istream& input = std::cin,
                            std::ostream& output = std::cout) const {
            for (;;) {
                PrintMenu(output);
                output << "Select an option: ";
                std::string selection;
                if (!std::getline(input, selection)) {
                    output << "Input stream closed. Exiting WinTask.\n";
                    return 0;
                }

                if (selection == "1") {
                    (void)WinTaskValidator::RunValidationSuite(output);
                } else if (selection == "2") {
                    (void)WinTaskBenchmark::RunBenchmarkSuite({}, output);
                } else if (selection == "3") {
                    output << "Starting validation-gated full evaluation...\n";
                    const ValidationSummary summary = WinTaskValidator::RunValidationSuite(output);
                    if (!summary.AllPassed()) {
                        output << "Benchmark not started: validation has failed or blocked cases.\n";
                        continue;
                    }
                    output << "All validation cases passed. Starting benchmark.\n";
                    (void)WinTaskBenchmark::RunBenchmarkSuite({}, output);
                } else if (selection == "4") {
                    output << "WinTask terminated cleanly.\n";
                    return 0;
                } else {
                    output << "Invalid selection. Enter 1, 2, 3 or 4.\n";
                }
                output << '\n';
            }
        }

    private:
        static void PrintMenu(std::ostream& output) {
            output << "==============================================\n"
                   << " WinTask: Priority-Based Task Processor\n"
                   << "==============================================\n"
                   << "1. Run Validator (40 test cases)\n"
                   << "2. Run Benchmark\n"
                   << "3. Run Full Evaluation (Validator + Benchmark)\n"
                   << "4. Exit\n";
        }
    };
} // namespace wintask
