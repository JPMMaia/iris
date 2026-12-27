#include <filesystem>
#include <format>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/PassInstrumentation.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/StandardInstrumentations.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>

import iris.compiler;
import iris.compiler.diagnostic;
import iris.core;
import iris.parser.convertor;

#include <catch2/catch_test_macros.hpp>

namespace iris::compiler
{
    // Returns the LLVM IR of a module that validation accepts, and fails the test when code
    // generation rejects it. Without debug information, the IR does not have the names of the types.
    // Validation.tests.cpp and Ownership.tests.cpp call this. It is in its own file because those import std,
    // which cannot be mixed with the headers of LLVM.
    std::string generate_code(std::string_view const input_text, bool const debug)
    {
        std::string output;
        Compilation_options const compilation_options
        {
            .target_triple = "x86_64-pc-linux-gnu",
            .debug = debug,
        };

        LLVM_data llvm_data = initialize_llvm(compilation_options);

        std::optional<iris::Module> core_module = iris::parser::parse_and_convert_to_module(input_text, std::filesystem::path{"test.iris"}, {}, {});
        REQUIRE(core_module.has_value());

        std::pmr::vector<iris::Module> core_modules;
        add_builtin_module(core_modules);
        core_modules.push_back(core_module.value());

        INFO(input_text);

        try
        {
            Preprocessed_modules const preprocessed = preprocess_modules(llvm_data, {}, core_modules, compilation_options, {}, {});

            bool is_generated = false;
            for (iris::Module const& transformed_module : preprocessed.transformed_core_modules)
            {
                if (transformed_module.name != core_module->name)
                    continue;

                std::unique_ptr<llvm::Module> const llvm_module = create_llvm_module(
                    llvm_data,
                    transformed_module,
                    preprocessed.sorted_modules,
                    {},
                    preprocessed.declaration_database,
                    preprocessed.lambda_database,
                    compilation_options
                );
                is_generated = llvm_module != nullptr;
                if (is_generated)
                {
                    llvm::raw_string_ostream stream{ output };
                    llvm_module->print(stream, nullptr);
                }
            }

            CHECK(is_generated);
        }
        catch (Compile_error const& error)
        {
            unsigned const line = error.source_position.has_value() ? error.source_position->line : 0;
            FAIL_CHECK(std::format("Validation accepts this module but code generation rejects it at line {}: {}", line, error.what()));
        }

        return output;
    }

    void test_generate_code(std::string_view const input_text)
    {
        generate_code(input_text, true);
    }
}
