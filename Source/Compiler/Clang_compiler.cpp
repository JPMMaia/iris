module;

#include <stdio.h>

module iris.compiler.clang_compiler;

import std;
import llvm;
import clang;

import iris.common;
import iris.common.filesystem;
import iris.compiler.clang_data;

namespace iris::compiler
{
    clang::CompilerInstance& get_compiler_instance(Clang_data const& clang_data);

    std::filesystem::path find_clang(bool const use_clang_cl)
    {
        std::filesystem::path const local_path{use_clang_cl ? "clang-cl.exe" : "clang++"};
        std::filesystem::path const absolute_path = iris::common::get_executable_directory() / local_path;
        if (!std::filesystem::exists(absolute_path))
            iris::common::print_message_and_exit(std::format("Could not find clang in '{}'", absolute_path.generic_string()));

        if (use_clang_cl)
        {
            // Without its resource directory, clang-cl falls back to MSVC's intrinsic headers, which only
            // declare the SSE intrinsics, so any C++ source that uses them (for example through wmemcmp
            // in <wchar.h>) fails to link with undefined _mm_* symbols.
            std::filesystem::path const resource_parent_directory = absolute_path.parent_path() / "lib" / "clang";
            bool found_resource_directory = false;
            std::error_code error_code;
            for (std::filesystem::directory_entry const& entry : std::filesystem::directory_iterator{resource_parent_directory, error_code})
            {
                if (std::filesystem::exists(entry.path() / "include" / "emmintrin.h"))
                {
                    found_resource_directory = true;
                    break;
                }
            }

            if (!found_resource_directory)
                iris::common::print_message_and_exit(std::format("Could not find the clang resource directory: '{}' must contain '<version>/include/emmintrin.h'", resource_parent_directory.generic_string()));
        }

        return absolute_path;
    }

    static void add_argument(std::pmr::vector<std::pmr::string>& arguments, std::string_view const& value, bool const use_clang_cl)
    {
        if (use_clang_cl)
        {
            std::pmr::string const prefix = "/clang:";
            arguments.push_back(prefix + std::pmr::string{value});
        }
        else
        {
            arguments.push_back(std::pmr::string{value});
        }
    }

    static void add_include_directory_argument(std::pmr::vector<std::pmr::string>& arguments, std::string_view const& value, bool const use_clang_cl, bool const is_system_directory)
    {
        if (is_system_directory)
        {
            if (use_clang_cl)
            {
                // /imsvc adds the directory as if it were part of %INCLUDE%, that is after clang's resource
                // directory. -isystem would put it before, so MSVC's intrinsic headers (emmintrin.h, ...), which
                // only declare the SSE intrinsics, would hide clang's, which define them.
                arguments.push_back("/imsvc" + std::pmr::string{value});
            }
            else
            {
                arguments.push_back("-isystem");
                arguments.push_back(std::pmr::string{value});
            }
        }
        else
        {
            if (use_clang_cl)
            {
                arguments.push_back("/clang:-I" + std::pmr::string{value});
            }
            else
            {
                arguments.push_back("-I");
                arguments.push_back(std::pmr::string{value});
            }
        }
    }

    static void add_output_argument(std::pmr::vector<std::pmr::string>& arguments, std::string_view const& value, bool const use_clang_cl)
    {
        if (use_clang_cl)
        {
            arguments.push_back(std::pmr::string{"/clang:-o"} + std::pmr::string{value});
        }
        else
        {
            arguments.push_back("-o");
            arguments.push_back(std::pmr::string{value});
        }
    }

    static std::pmr::vector<char const*> to_c_string_vector(std::span<std::pmr::string const> const values)
    {
        std::pmr::vector<char const*> output;
        output.reserve(values.size());

        for (std::pmr::string const& value : values)
        {
            output.push_back(value.c_str());
        }

        return output;
    }

    std::pmr::vector<std::pmr::string> create_compile_cpp_arguments(
        std::filesystem::path const& clang_path,
        std::filesystem::path const& source_file_path,
        std::filesystem::path const& output_file_path,
        std::optional<std::filesystem::path> const output_dependency_file_path,
        std::filesystem::path const& build_artifacts_directory,
        std::span<std::pmr::string const> const include_directories,
        std::span<std::pmr::string const> const additional_flags,
        bool const use_clang_cl,
        bool const debug,
        bool const optimize,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::string const source_file_path_string = source_file_path.generic_string();
        std::string const output_file_path_string = output_file_path.generic_string();

        std::pmr::vector<std::pmr::string> arguments{output_allocator};
        arguments.reserve(10 + include_directories.size() + additional_flags.size());

        arguments.push_back(std::pmr::string{clang_path.generic_string()});

        std::pmr::vector<std::filesystem::path> const default_header_search_directories = iris::common::get_default_header_search_directories();
        for (std::filesystem::path const& include_directory : default_header_search_directories)
        {
            add_include_directory_argument(arguments, include_directory.generic_string(), use_clang_cl, true);
        }

        std::filesystem::path const builtin_include_directory = iris::common::get_builtin_include_directory();
        add_include_directory_argument(arguments, builtin_include_directory.generic_string(), use_clang_cl, false);

        std::filesystem::path const build_directory = build_artifacts_directory.parent_path();
        std::filesystem::path const generated_headers_directory = std::filesystem::weakly_canonical(build_directory / "include");
        add_include_directory_argument(arguments, generated_headers_directory.generic_string(), use_clang_cl, false);

        for (std::pmr::string const& include_directory : include_directories)
        {
            add_include_directory_argument(arguments, include_directory, use_clang_cl, false);
        }

        for (std::pmr::string const& additional_flag : additional_flags)
            add_argument(arguments, additional_flag, use_clang_cl);

        add_output_argument(arguments, output_file_path_string, use_clang_cl);

        if (debug)
            add_argument(arguments, "-g", use_clang_cl);

        if (optimize)
            add_argument(arguments, "-O2", use_clang_cl);

        if (use_clang_cl)
        {
            if (debug)
                arguments.push_back("/MDd");
            else
                arguments.push_back("/MD");
            
            arguments.push_back("/EHsc");
        }

        if (output_dependency_file_path.has_value())
        {
            add_argument(arguments, "-MMD", use_clang_cl);
            std::pmr::string const dependency_file_argument = std::pmr::string{"-MF"} + std::pmr::string{output_dependency_file_path->generic_string()};
            add_argument(arguments, dependency_file_argument, use_clang_cl);
        }

        if (output_file_path_string.ends_with(".bc"))
        {
            add_argument(arguments, "-emit-llvm", use_clang_cl);
            add_argument(arguments, "-c", use_clang_cl);
        }
        else if (output_file_path_string.ends_with(".ll"))
        {
            add_argument(arguments, "-emit-llvm", use_clang_cl);
            add_argument(arguments, "-S", use_clang_cl);
        }
        else if (output_file_path_string.ends_with(".o") || output_file_path_string.ends_with(".obj"))
        {
            add_argument(arguments, "-c", use_clang_cl);
        }

        arguments.push_back(source_file_path_string.c_str());

        return arguments;
    }

    std::filesystem::path get_compile_cpp_output_log_path(std::filesystem::path const& output_file_path)
    {
        return std::filesystem::path{output_file_path}.concat(".log");
    }

    bool compile_cpp(
        Clang_data const& clang_data,
        std::string_view const target_triple,
        std::filesystem::path const& source_file_path,
        std::filesystem::path const& output_file_path,
        std::optional<std::filesystem::path> const output_dependency_file_path,
        std::filesystem::path const& build_artifacts_directory,
        std::span<std::pmr::string const> const include_directories,
        std::span<std::pmr::string const> const additional_flags,
        bool const use_clang_cl,
        bool const debug,
        bool const optimize,
        std::pmr::string& output,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        // The driver's own diagnostics, e.g. an unknown flag.
        std::string driver_output;
        llvm::raw_string_ostream driver_output_stream{driver_output};

        llvm::IntrusiveRefCntPtr<clang::DiagnosticIDs> diagnostic_ids{new clang::DiagnosticIDs{}};
        clang::DiagnosticOptions diagnostic_options{};
        clang::TextDiagnosticPrinter diagnostic_printer{driver_output_stream, diagnostic_options};
        clang::DiagnosticsEngine diagnostics_engine{diagnostic_ids, diagnostic_options, &diagnostic_printer, false};

        std::filesystem::path const clang_path = find_clang(use_clang_cl);
        
        std::pmr::vector<std::pmr::string> const arguments = create_compile_cpp_arguments(
            clang_path,
            source_file_path,
            output_file_path,
            output_dependency_file_path,
            build_artifacts_directory,
            include_directories,
            additional_flags,
            use_clang_cl,
            debug,
            optimize,
            temporaries_allocator
        );

        output.append(std::format("Compiling \"{}\"\n  Output is \"{}\"\n  Command line: ", source_file_path.generic_string(), output_file_path.generic_string()));
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            output.append(arguments[index]);
            output.append(" ");
        }
        output.append("\n");

        std::pmr::vector<char const*> c_string_arguments = to_c_string_vector(arguments);

        // The clang process writes its stdout and stderr to this file, which is then appended to output.
        std::filesystem::path const clang_output_file_path = get_compile_cpp_output_log_path(output_file_path);
        std::string const clang_output_file_path_string = clang_output_file_path.string();

        clang::driver::Driver clang_driver{clang_path.generic_string(), target_triple, diagnostics_engine};
        std::unique_ptr<clang::driver::Compilation> const compilation{clang_driver.BuildCompilation(c_string_arguments)};

        std::array<std::optional<llvm::StringRef>, 3> const redirects
        {
            std::optional<llvm::StringRef>{""},
            std::optional<llvm::StringRef>{clang_output_file_path_string},
            std::optional<llvm::StringRef>{clang_output_file_path_string},
        };
        compilation->Redirect(redirects);

        llvm::SmallVector<std::pair<int, const clang::driver::Command *>, 4> failing_commands;
        int const result = clang_driver.ExecuteCompilation(*compilation, failing_commands);

        output.append(driver_output);

        std::optional<std::pmr::string> const clang_output = iris::common::get_file_contents(clang_output_file_path);
        if (clang_output.has_value())
            output.append(*clang_output);

        std::error_code error_code;
        std::filesystem::remove(clang_output_file_path, error_code);

        // ExecuteCompilation can return 0 when a job fails, e.g. on a missing header, so the failing
        // jobs are what decides.
        return result == 0 && failing_commands.empty();
    }
}
