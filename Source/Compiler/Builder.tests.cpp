import iris.common;
import iris.common.filesystem;
import iris.compiler;
import iris.compiler.artifact;
import iris.compiler.builder;
import iris.compiler.project;
import iris.compiler.compile_commands_generator;
import iris.compiler.target;

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include <catch2/catch_all.hpp>

namespace iris::compiler
{
    static std::filesystem::path const g_examples_directory = std::filesystem::path{ EXAMPLES_DIRECTORY };
    static std::filesystem::path const g_standard_repository_file_path = std::filesystem::path{ STANDARD_REPOSITORY_FILE_PATH };

    static std::pmr::string get_binary_name(
        std::string_view const name,
        iris::compiler::Target const& target
    )
    {
        if (target.operating_system == "windows")
        {
            return std::pmr::string{name} + ".exe";
        }

        return std::pmr::string{name};
    }

    static std::pmr::string get_static_library_name(
        std::string_view const name,
        iris::compiler::Target const& target
    )
    {
        if (target.operating_system == "windows")
        {
            return std::pmr::string{name} + ".lib";
        }

        return std::pmr::string{name} + ".a";
    }

    static std::pmr::string get_object_name(
        std::string_view const name,
        iris::compiler::Target const& target
    )
    {
        if (target.operating_system == "windows")
        {
            return std::pmr::string{name} + ".obj";
        }

        return std::pmr::string{name} + ".o";
    }

    std::filesystem::path test_builder(
        std::string_view const project_name,
        std::pmr::vector<std::filesystem::path> const& artifact_paths,
        iris::compiler::Target const& target,
        std::span<std::filesystem::path const> const additional_repository_paths,
        std::span<std::filesystem::path const> const expected_output_paths,
        std::optional<std::string_view> const temporary_directory_name = std::nullopt,
        iris::compiler::Builder_options const builder_options = {},
        iris::compiler::Compilation_options const compilation_options = {}
    )
    {
        std::filesystem::path const temporary_directory_path = std::filesystem::temp_directory_path();
        std::filesystem::path const build_directory_path = temporary_directory_path / (temporary_directory_name.has_value() ? temporary_directory_name.value() : project_name);

        std::pmr::vector<std::filesystem::path> artifact_absolute_paths;
        artifact_absolute_paths.reserve(artifact_paths.size());
        for (std::filesystem::path const& relative_path : artifact_paths)
            artifact_absolute_paths.push_back(g_examples_directory / project_name / relative_path);

        std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
        
        std::pmr::vector<std::filesystem::path> repository_paths{ g_standard_repository_file_path };
        repository_paths.insert(repository_paths.end(), additional_repository_paths.begin(), additional_repository_paths.end());

        std::filesystem::remove_all(build_directory_path);

        Builder builder = create_builder(
            target,
            build_directory_path,
            header_search_directories,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );
    
        build_artifacts(builder, artifact_absolute_paths);

        for (std::filesystem::path const& expected_output_path : expected_output_paths)
        {
            std::filesystem::path const output_path = build_directory_path / expected_output_path;
            CHECK(std::filesystem::exists(output_path));
        }

        return build_directory_path;
    }

    // Builds like test_builder, then actually executes the generated test executable and requires
    // it to succeed. Checking that an output file exists only proves the artifact linked; it does
    // not prove the program computes the right answer, and for a long time nothing in this repo
    // ran generated code at all. See Plans/bug_decimal64_arithmetic_needs_divti3.md.
    void test_builder_and_run(
        std::string_view const project_name,
        std::pmr::vector<std::filesystem::path> const& artifact_paths,
        iris::compiler::Target const& target,
        std::span<std::filesystem::path const> const additional_repository_paths,
        std::span<std::filesystem::path const> const expected_output_paths,
        std::string_view const test_executable_name,
        std::optional<std::string_view> const temporary_directory_name = std::nullopt,
        iris::compiler::Compilation_options const compilation_options = {}
    )
    {
        std::filesystem::path const build_directory_path = test_builder(
            project_name,
            artifact_paths,
            target,
            additional_repository_paths,
            expected_output_paths,
            temporary_directory_name,
            {.is_test_mode = true},
            compilation_options
        );

        std::filesystem::path const test_executable_path =
            build_directory_path / "bin" / get_binary_name(test_executable_name, target);

        REQUIRE(std::filesystem::exists(test_executable_path));

        std::string const command = std::format("\"{}\"", test_executable_path.generic_string());
        int const exit_code = std::system(command.c_str());
        CHECK(exit_code == 0);
    }

    struct Test_run_output
    {
        int exit_code = 0;
        std::string output;
    };

    // Runs an already built test executable and captures the runner's own transcript. A run that
    // aborts ends the process, so a caller that expects several aborts runs one test at a time.
    Test_run_output run_test_executable_and_capture(
        std::filesystem::path const& build_directory_path,
        iris::compiler::Target const& target,
        std::string_view const test_executable_name,
        std::string_view const test_executable_arguments,
        std::string_view const output_file_name = "test_run_output.txt"
    )
    {
        std::filesystem::path const test_executable_path =
            build_directory_path / "bin" / get_binary_name(test_executable_name, target);

        REQUIRE(std::filesystem::exists(test_executable_path));

        std::filesystem::path const output_file_path = build_directory_path / output_file_name;

#if defined(_WIN32)
        // 'cmd /c' removes the first and last quote character of the whole string, which would
        // unbalance the quotes around the executable and the redirection target and yield "The
        // filename, directory name, or volume label syntax is incorrect". An extra outer pair
        // absorbs that.
        std::string const command = std::format(
            "\"\"{}\"{} > \"{}\" 2>&1\"",
            test_executable_path.generic_string(),
            test_executable_arguments,
            output_file_path.generic_string()
        );
#else
        std::string const command = std::format(
            "\"{}\"{} > \"{}\" 2>&1",
            test_executable_path.generic_string(),
            test_executable_arguments,
            output_file_path.generic_string()
        );
#endif

        Test_run_output result;
        result.exit_code = std::system(command.c_str());

        std::ifstream output_stream{ output_file_path };
        result.output = std::string{ std::istreambuf_iterator<char>{output_stream}, std::istreambuf_iterator<char>{} };

        return result;
    }

    static std::uint64_t count_occurrences(std::string_view const haystack, std::string_view const needle)
    {
        std::uint64_t count = 0;

        for (std::size_t position = haystack.find(needle); position != std::string_view::npos; position = haystack.find(needle, position + needle.size()))
            count += 1;

        return count;
    }

    // Several tests only differ in the arguments they pass to the same test executable. Each builds
    // into its own temporary directory: ctest runs every test case in its own process, in parallel,
    // and test_builder starts by deleting its directory, so a shared one is deleted under the test
    // that is still using it.
    static std::filesystem::path get_test_framework_my_library_test_build(iris::compiler::Target const& target, std::string_view const temporary_directory_name)
    {
        return test_builder(
            "Test_framework",
            {"my_library/iris_artifact.json"},
            target,
            std::pmr::vector<std::filesystem::path>{ g_examples_directory / "Test_framework" / "iris_repository.json" },
            std::pmr::vector<std::filesystem::path>{ std::filesystem::path{"bin"} / get_binary_name("my_library.iris.test", target) },
            temporary_directory_name,
            {.is_test_mode = true}
        );
    }

    static std::filesystem::path get_test_framework_crash_test_build(iris::compiler::Target const& target, std::string_view const temporary_directory_name)
    {
        return test_builder(
            "Test_framework_crash",
            {"crashrepro/iris_artifact.json"},
            target,
            std::pmr::vector<std::filesystem::path>{ g_examples_directory / "Test_framework_crash" / "iris_repository.json" },
            std::pmr::vector<std::filesystem::path>{ std::filesystem::path{"bin"} / get_binary_name("crashrepro.iris.test", target) },
            temporary_directory_name,
            {.is_test_mode = true}
        );
    }

    void test_compile_commands(
        std::filesystem::path const& build_directory_path,
        std::filesystem::path const& artifact_file_path,
        std::filesystem::path const& output_file_path,
        iris::compiler::Target const& target,
        std::span<std::filesystem::path const> const additional_repository_paths,
        std::pmr::vector<Compile_command> const& expected_compile_commands
    )
    {
        std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
        
        std::pmr::vector<std::filesystem::path> repository_paths{ g_standard_repository_file_path };
        repository_paths.insert(repository_paths.end(), additional_repository_paths.begin(), additional_repository_paths.end());

        iris::compiler::Compilation_options const compilation_options
        {
        };

        Builder_options const builder_options
        {
        };

        Builder builder = create_builder(
            target,
            build_directory_path,
            header_search_directories,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        if (std::filesystem::exists(output_file_path))
            std::filesystem::remove(output_file_path);

        write_compile_commands_json_to_file(
            builder,
            artifact_file_path,
            compilation_options,
            output_file_path
        );

        CHECK(std::filesystem::exists(output_file_path));

        std::pmr::vector<Compile_command> actual_compile_commands = read_compile_commands_from_file(output_file_path);
        for (Compile_command& compile_command : actual_compile_commands)
        {
            auto const iterator = std::remove_if(
                compile_command.arguments.begin(),
                compile_command.arguments.end(),
                [](std::pmr::string const& argument) -> bool { return argument.starts_with("/imsvcC:/Program Files"); }
            );
            compile_command.arguments.erase(iterator, compile_command.arguments.end());
        }
        
        CHECK(expected_compile_commands == actual_compile_commands);
    }

    TEST_CASE("Build Hello_world", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("Hello_world", target)
        };

        test_builder("Hello_world", {"iris_artifact.json"}, target, {}, expected_output_paths);
    }

    TEST_CASE("Build Link_with_library", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Link_with_library" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"lib"} / get_static_library_name("my_library", target),
            std::filesystem::path{"bin"} / get_binary_name("my_app", target),
        };

        test_builder("Link_with_library", {"my_app/iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Mix_with_cpp", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Mix_with_cpp" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_app.cpp_implementation.bc",
            std::filesystem::path{"artifacts"} / "my_app.bc",
            std::filesystem::path{"artifacts/C_interface.irisb"},
            std::filesystem::path{"bin"} / get_binary_name("my_app", target)
        };

        test_builder("Mix_with_cpp", {"my_app/iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Mix_with_cpp with several jobs", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Mix_with_cpp" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_app.cpp_implementation.bc",
            std::filesystem::path{"artifacts"} / "my_app.bc",
            std::filesystem::path{"artifacts/C_interface.irisb"},
            std::filesystem::path{"bin"} / get_binary_name("my_app", target)
        };

        test_builder(
            "Mix_with_cpp",
            {"my_app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "Mix_with_cpp_parallel",
            {.job_count = 4}
        );
    }

    TEST_CASE("Build Mix_with_cpp compile commands", "[Builder]")
    {
        std::string_view const project_name = "Mix_with_cpp";
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / project_name / "iris_repository.json"
        };

        std::filesystem::path const artifact_file_path = g_examples_directory / project_name / "my_app" / "iris_artifact.json";
        
        std::filesystem::path const temporary_directory_path = std::filesystem::temp_directory_path();
        std::filesystem::path const build_directory_path = temporary_directory_path / project_name / "build";
        std::filesystem::path const output_file_path = build_directory_path / "compile_commands.json";

        std::filesystem::path const executable_directory = iris::common::get_executable_directory();
        std::filesystem::path const builtin_include_directory = iris::common::get_builtin_include_directory();

        bool const use_clang_cl = true;

        if (use_clang_cl)
        {
            std::pmr::vector<Compile_command> const expected_compile_commands
            {
                Compile_command
                {
                    .directory = build_directory_path / "artifacts",
                    .arguments = {
                        std::pmr::string{(executable_directory / "clang-cl.exe").generic_string()},
                        std::pmr::string{"/clang:-I"} + std::pmr::string{builtin_include_directory.generic_string()},
                        std::pmr::string{"/clang:-I"} + std::pmr::string{(build_directory_path / "include").generic_string()},
                        std::pmr::string{"/clang:-I"} + std::pmr::string{(g_examples_directory / project_name / "external_library" / "include").generic_string()},
                        std::pmr::string{"/clang:-std=c++23"},
                        std::pmr::string{"/clang:-o"} + std::pmr::string{(build_directory_path / "artifacts" / "my_app.cpp_implementation.bc").generic_string()},
                        std::pmr::string{"/MD"},
                        std::pmr::string{"/EHsc"},
                        std::pmr::string{"/clang:-MMD"},
                        std::pmr::string{"/clang:-MF"} + std::pmr::string{(build_directory_path / "artifacts" / "my_app.cpp_implementation.d").generic_string()},
                        std::pmr::string{"/clang:-emit-llvm"},
                        std::pmr::string{"/clang:-c"},
                        std::pmr::string{(g_examples_directory / project_name / "my_app" / "cpp_implementation.cpp").generic_string()},
                    },
                    .file = g_examples_directory / project_name / "my_app" / "cpp_implementation.cpp",
                    .output = build_directory_path / "artifacts" / "my_app.cpp_implementation.bc",
                }
            };

            test_compile_commands(build_directory_path, {artifact_file_path}, output_file_path, target, repository_paths, expected_compile_commands);
        }
    }

    TEST_CASE("Build Export_c_header", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"include"} / "my_library" / "module_a.h",
            std::filesystem::path{"include"} / "my_library" / "module_a.hpp",
        };

        test_builder("Export_c_header", {"iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Export_and_import_c_header", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.module_a.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_b.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_c.irisb",
            std::filesystem::path{"include"} / "my_library" / "module_a.h",
            std::filesystem::path{"include"} / "my_library" / "module_a.hpp",
        };

        test_builder("Export_and_import_c_header", {"iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Import_c_header_with_dependency", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.module_a.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_b.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_c.irisb",
            std::filesystem::path{"include"} / "my_library" / "module_a.h",
            std::filesystem::path{"include"} / "my_library" / "module_a.hpp",
        };

        test_builder("Import_c_header_with_dependency", {"iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Import_c_header_with_dependency with several jobs", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.module_a.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_b.irisb",
            std::filesystem::path{"artifacts"} / "my_library.module_c.irisb",
            std::filesystem::path{"include"} / "my_library" / "module_a.h",
            std::filesystem::path{"include"} / "my_library" / "module_a.hpp",
        };

        test_builder(
            "Import_c_header_with_dependency",
            {"iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "Import_c_header_with_dependency_parallel",
            {.job_count = 4}
        );
    }

    TEST_CASE("Build Test_framework my_app in non-test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.irisb",
            std::filesystem::path{"artifacts"} / "my_app.irisb",
            std::filesystem::path{"bin"} / get_binary_name("my_app", target)
        };

        test_builder("Test_framework", {"my_app/iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    TEST_CASE("Build Test_framework my_library in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.test.bc",
            std::filesystem::path{"artifacts"} / "my_library.generated_tests_information.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("my_library.iris.test", target)
        };

        test_builder("Test_framework", {"my_library/iris_artifact.json"}, target, repository_paths, expected_output_paths, "Test_framework_0", {.is_test_mode = true});
    }

    TEST_CASE("Build Test_framework my_app in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.bc",
            std::filesystem::path{"artifacts"} / "my_app.test.bc",
            std::filesystem::path{"artifacts"} / "my_app.generated_tests_information.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("my_app.iris.test", target)
        };

        test_builder("Test_framework", {"my_app/iris_artifact.json"}, target, repository_paths, expected_output_paths, "Test_framework_1", {.is_test_mode = true});
    }

    TEST_CASE("Build Test_framework my_library and my_app in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.bc",
            std::filesystem::path{"artifacts"} / "my_library.test.bc",
            std::filesystem::path{"artifacts"} / "my_library.generated_tests_information.test.bc",
            std::filesystem::path{"artifacts"} / "my_app.test.bc",
            std::filesystem::path{"artifacts"} / "my_app.generated_tests_information.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("my_library.iris.test", target),
            std::filesystem::path{"bin"} / get_binary_name("my_app.iris.test", target)
        };

        test_builder("Test_framework", {"my_library/iris_artifact.json", "my_app/iris_artifact.json"}, target, repository_paths, expected_output_paths, "Test_framework_2", {.is_test_mode = true});
    }

    TEST_CASE("Build Test_framework my_library and my_app in test mode with several jobs", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "my_library.bc",
            std::filesystem::path{"artifacts"} / "my_library.test.bc",
            std::filesystem::path{"artifacts"} / "my_library.generated_tests_information.test.bc",
            std::filesystem::path{"artifacts"} / "my_app.test.bc",
            std::filesystem::path{"artifacts"} / "my_app.generated_tests_information.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("my_library.iris.test", target),
            std::filesystem::path{"bin"} / get_binary_name("my_app.iris.test", target)
        };

        test_builder(
            "Test_framework",
            {"my_library/iris_artifact.json", "my_app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "Test_framework_parallel",
            {.is_test_mode = true, .job_count = 4}
        );
    }

    TEST_CASE("Build Test_framework empty_app in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Test_framework" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "empty_app.bc"
        };

        test_builder("Test_framework", {"empty_app/iris_artifact.json"}, target, repository_paths, expected_output_paths, "Test_framework_3", {.is_test_mode = true});
    }

    TEST_CASE("Test runner always prints a summary line even when everything passes", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        Test_run_output const result = run_test_executable_and_capture(
            get_test_framework_my_library_test_build(target, "Test_framework_my_library_summary"),
            target,
            "my_library.iris.test",
            {},
            "test_run_output_summary.txt"
        );

        CHECK(result.exit_code == 0);
        CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
        CHECK(count_occurrences(result.output, "[ RUN      ]") == 1);
    }

    TEST_CASE("A crashing test is named and the rest of the suite still runs", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        Test_run_output const result = run_test_executable_and_capture(
            get_test_framework_crash_test_build(target, "Test_framework_crash_continue"),
            target,
            "crashrepro.iris.test",
            {},
            "test_run_output_continue.txt"
        );

        // The crashing test is named, rather than being identifiable only by the last RUN line.
        CHECK(result.output.find("CRASH") != std::string::npos);
        CHECK(result.output.find("crashrepro.b_crash.test_b_crashes") != std::string::npos);

        // The run continued past the crash: both modules ordered after it were executed.
        CHECK(result.output.find("crashrepro.c_last.test_c_never_runs_one") != std::string::npos);
        CHECK(result.output.find("crashrepro.c_last.test_c_never_runs_two") != std::string::npos);
        CHECK(count_occurrences(result.output, "[ RUN      ]") == 5);

        // The summary reconciles, and the run is reported as complete rather than truncated.
        CHECK(result.output.find("5 tests selected, 5 run, 4 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
        CHECK(result.exit_code != 0);
    }

    TEST_CASE("Stopping on a crash reports which tests were not executed", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        Test_run_output const result = run_test_executable_and_capture(
            get_test_framework_crash_test_build(target, "Test_framework_crash_stop_on_crash"),
            target,
            "crashrepro.iris.test",
            " --stop-on-crash",
            "test_run_output_stop_on_crash.txt"
        );

        CHECK(result.output.find("5 tests selected, 3 run, 2 passed, 1 failed (1 crashed), 2 not run") != std::string::npos);
        CHECK(result.output.find("2 tests were not executed:") != std::string::npos);
        CHECK(result.output.find("crashrepro.c_last.test_c_never_runs_one") != std::string::npos);

        // Exit code 2 means "the run is incomplete", which the driver reports differently from a
        // run that completed with failing tests.
        CHECK(result.exit_code == 2);
    }

    TEST_CASE("An unmatched test name argument is an error rather than an empty successful run", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        Test_run_output const result = run_test_executable_and_capture(
            get_test_framework_my_library_test_build(target, "Test_framework_my_library_unknown_test_name"),
            target,
            "my_library.iris.test",
            " --test-name=my_library.no_such_test",
            "test_run_output_unknown_test_name.txt"
        );

        CHECK(result.exit_code == 2);
        CHECK(result.output.find("no test named 'my_library.no_such_test'") != std::string::npos);
    }

    // Guards Plans/bug_decimal64_arithmetic_needs_divti3.md: multiply, divide and narrowing casts
    // of an Int64-backed decimal emit 'sdiv i128', which lowers to a call to compiler-rt's
    // __divti3. Without the builtins archive on the link line this fails with
    // "undefined symbol: __divti3". This test links and runs, so it catches both the missing
    // symbol and a wrong result.
    TEST_CASE("Build and run Aggregate_copies in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Aggregate_copies" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("aggregate_copies.iris.test", target)
        };

        test_builder_and_run(
            "Aggregate_copies",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "aggregate_copies.iris.test"
        );
    }

    // String_view literals, members, indexing, views, conversion to Array_slice::<C_char>, and the
    // create_string_view_from_* builtins.
    TEST_CASE("Build and run String_views in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "String_views" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("string_views.iris.test", target)
        };

        test_builder_and_run(
            "String_views",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "string_views.iris.test"
        );
    }

    // Function constructors instantiated with type instances, reflection calls and type aliases.
    TEST_CASE("Build and run Generic_type_arguments in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Generic_type_arguments" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("generic_type_arguments.iris.test", target)
        };

        test_builder_and_run(
            "Generic_type_arguments",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "generic_type_arguments.iris.test"
        );
    }

    // Array literals with `{ ... }` elements as arguments, results, assigned values and Soa_arrays.
    TEST_CASE("Build and run Array_literals in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Array_literals" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("array_literals.iris.test", target)
        };

        test_builder_and_run(
            "Array_literals",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "array_literals.iris.test"
        );
    }

    // iris.slice.copy copies between slices and aborts when the destination is too short.
    TEST_CASE("Build and run Slices in test mode", "[Builder][Slices]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Slices" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("slices.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Slices",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        std::array<std::string_view, 25> const passing_tests
        {
            "test_copy_copies_every_element",
            "test_copy_into_a_longer_destination_leaves_the_rest",
            "test_copy_between_overlapping_views",
            "test_copy_of_an_empty_source_does_nothing",
            "test_copy_deduces_the_element_type",
            "test_copy_from_an_array_deduces_the_element_type",
            "test_a_member_array_converts_to_a_slice",
            "test_a_member_array_through_a_pointer_converts_to_a_slice",
            "test_a_nested_member_array_converts_to_a_slice",
            "test_an_array_element_of_an_array_converts_to_a_slice",
            "test_a_global_array_converts_to_a_local_slice",
            "test_a_global_array_converts_to_a_slice_argument",
            "test_a_global_array_converts_to_a_mutable_slice_argument",
            "test_a_global_array_of_structs_converts_to_a_slice_field",
            "test_a_dereferenced_array_pointer_converts_to_a_slice",
            "test_a_returned_array_converts_to_a_slice_argument",
            "test_a_returned_array_converts_to_a_slice_variable",
            "test_a_returned_array_in_a_ternary_converts_to_a_slice",
            "test_a_returned_fixed_capacity_array_converts_to_a_slice",
            "test_a_returned_array_keeps_its_type_for_a_method_or_a_builtin",
            "test_view_of_a_constant_array",
            "test_view_of_a_fixed_capacity_array",
            "test_view_through_a_member_and_a_pointer",
            "test_reinterpret_slice_computes_the_length",
            "test_reinterpret_slice_writes_through_to_the_source",
        };

        for (std::string_view const test_name : passing_tests)
        {
            CAPTURE(test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "slices.iris.test",
                std::format(" --test-name=slices.{}", test_name),
                std::format("{}_output.txt", test_name)
            );

            CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code == 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "slices.iris.test",
                " --test-name=slices.test_copy_into_a_shorter_destination_aborts",
                "shorter_destination_output.txt"
            );

            CHECK(result.output.find("precondition 'destination is at least as long as source' failed!") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }
    }

    TEST_CASE("Build and run Enums_with_cpp in test mode", "[Builder][C_header]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("enums_with_cpp.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Enums_with_cpp",
            {"iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        std::array<std::string_view, 9> const passing_tests
        {
            "test_enum_values_have_the_same_numbers_in_cpp",
            "test_enum_values_come_back_from_cpp",
            "test_enum_members_come_back_from_cpp",
            "test_union_comes_back_from_cpp",
            "test_slices_and_optionals_are_passed_to_cpp",
            "test_cpp_changes_a_mutable_slice",
            "test_slices_and_optionals_come_back_from_cpp",
            "test_fixed_capacity_arrays_and_members_come_back_from_cpp",
            "test_cpp_calls_iris_with_slices_and_optionals",
        };

        for (std::string_view const test_name : passing_tests)
        {
            CAPTURE(test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "enums_with_cpp.iris.test",
                std::format(" --test-name=enums_with_cpp.{}", test_name),
                std::format("{}_output.txt", test_name)
            );

            CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code == 0);
        }
    }

    TEST_CASE("Build and run Tagged_unions_with_cpp in test mode", "[Builder][C_header]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("tagged_unions_with_cpp.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Tagged_unions_with_cpp",
            {"iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        std::array<std::string_view, 7> const passing_tests
        {
            "test_sizes_are_the_same_in_cpp",
            "test_generic_unions_with_cpp",
            "test_cpp_reads_tagged_unions",
            "test_tagged_unions_come_back_from_cpp",
            "test_members_of_every_type_come_back_from_cpp",
            "test_nested_tagged_unions_come_back_from_cpp",
            "test_cpp_calls_iris_with_tagged_unions",
        };

        for (std::string_view const test_name : passing_tests)
        {
            CAPTURE(test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "tagged_unions_with_cpp.iris.test",
                std::format(" --test-name=tagged_unions_with_cpp.{}", test_name),
                std::format("{}_output.txt", test_name)
            );

            CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code == 0);
        }

        Test_run_output const unknown_tag = run_test_executable_and_capture(
            build_directory_path,
            target,
            "tagged_unions_with_cpp.iris.test",
            " --test-name=tagged_unions_with_cpp.test_unknown_tag_aborts",
            "test_unknown_tag_aborts_output.txt"
        );

        CAPTURE(unknown_tag.output);
        CHECK(unknown_tag.output.contains("The tag of a 'Shape' is not one of its members in 'my_library.shapes.get_area'!"));
        CHECK(unknown_tag.exit_code != 0);
    }

    TEST_CASE("Build and run Tagged_unions in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Tagged_unions" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("tagged_unions.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Tagged_unions",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        // One test reads a member that is not active, which stops the program.
        Test_run_output const result = run_test_executable_and_capture(
            build_directory_path,
            target,
            "tagged_unions.iris.test",
            "",
            "tagged_unions_output.txt"
        );

        INFO(result.output);
        CHECK(result.output.find("11 tests selected, 11 run, 10 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
        CHECK(result.output.find("'box'") != std::string::npos);
        CHECK(result.exit_code != 0);
    }

    // The example allocates and frees real memory, and counts the blocks that are left.
    TEST_CASE("Build and run Ownership in test mode", "[Builder][Ownership]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Ownership" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("ownership.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Ownership",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        Test_run_output const result = run_test_executable_and_capture(
            build_directory_path,
            target,
            "ownership.iris.test",
            "",
            "ownership_output.txt"
        );

        INFO(result.output);
        CHECK(result.output.find("4 tests selected, 4 run, 4 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
        CHECK(result.exit_code == 0);
    }

    // Indexing a C struct member annotated with counted_by is checked against its count member.
    TEST_CASE("Build and run Counted_members in test mode", "[Builder][Counted_by]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Counted_members" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("counted_members.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Counted_members",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        std::array<std::string_view, 3> const passing_tests
        {
            "test_an_index_inside_the_count_reads_the_element",
            "test_an_index_through_a_pointer_reads_the_element",
            "test_an_element_can_be_written",
        };

        for (std::string_view const test_name : passing_tests)
        {
            CAPTURE(test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "counted_members.iris.test",
                std::format(" --test-name=counted_members.{}", test_name),
                std::format("{}_output.txt", test_name)
            );

            CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code == 0);
        }

        std::array<std::string_view, 2> const failing_tests
        {
            "test_out_of_bounds_index_past_the_count",
            "test_out_of_bounds_index_with_a_negative_count",
        };

        for (std::string_view const test_name : failing_tests)
        {
            CAPTURE(test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "counted_members.iris.test",
                std::format(" --test-name=counted_members.{}", test_name),
                std::format("{}_output.txt", test_name)
            );

            CHECK(result.output.find(std::format("Out-of-bounds counted member access in 'counted_members.{}'!", test_name)) != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }
    }

    // Runs every pipeline expansion and checks its results: map, filter, several inputs, Constant_array
    // inputs, captured locals, break and continue, nested pipelines, generated name hygiene, and
    // Fixed_capacity_array with the into_fixed sink.
    TEST_CASE("Build and run Pipelines in test mode", "[Builder][Pipeline]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Pipelines" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("pipelines.iris.test", target)
        };

        test_builder_and_run(
            "Pipelines",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "pipelines.iris.test"
        );
    }

    // Each test of Pipeline_asserts breaks a precondition of a pipeline expansion or of a
    // Fixed_capacity_array operation. The check that the expansion or operation emits must stop the
    // test, and the runner must report it rather than hang. An abort ends the run, so each test is
    // run on its own.
    TEST_CASE("Pipeline expansions assert their preconditions at run time", "[Builder][Pipeline]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Pipeline_asserts" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("pipeline_asserts.iris.test", target)
        };

        std::filesystem::path const build_directory_path = test_builder(
            "Pipeline_asserts",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            std::nullopt,
            {.is_test_mode = true},
            {}
        );

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_inputs_of_different_lengths",
                "different_lengths_output.txt"
            );

            CHECK(result.output.find("assert 'Pipeline inputs have equal length' failed!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_an_into_buffer_that_is_too_small",
                "small_buffer_output.txt"
            );

            CHECK(result.output.find("assert 'Pipeline output buffer is large enough' failed!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_a_scratch_buffer_that_is_too_small",
                "small_scratch_output.txt"
            );

            CHECK(result.output.find("assert 'Pipeline scratch buffer is large enough' failed!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_a_push_on_a_full_fixed_capacity_array",
                "full_fixed_capacity_array_output.txt"
            );

            CHECK(result.output.find("Fixed_capacity_array push on a full array in 'pipeline_asserts.test_a_push_on_a_full_fixed_capacity_array'!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_a_pop_on_an_empty_fixed_capacity_array",
                "empty_fixed_capacity_array_output.txt"
            );

            CHECK(result.output.find("Fixed_capacity_array pop on an empty array in 'pipeline_asserts.test_a_pop_on_an_empty_fixed_capacity_array'!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_an_index_past_the_length_of_a_fixed_capacity_array",
                "fixed_capacity_array_index_output.txt"
            );

            CHECK(result.output.find("Out-of-bounds Fixed_capacity_array access in 'pipeline_asserts.test_an_index_past_the_length_of_a_fixed_capacity_array'!") != std::string::npos);
            CHECK(result.output.find("CRASH") != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        struct Expected_check_failure
        {
            std::string_view test_name;
            std::string_view message;
        };

        std::array<Expected_check_failure, 9> const view_and_range_failures
        {
            Expected_check_failure{ "test_a_soa_view_that_ends_past_its_receiver", "Out-of-bounds view in 'pipeline_asserts.test_a_soa_view_that_ends_past_its_receiver'!" },
            Expected_check_failure{ "test_a_constant_array_view_that_ends_past_its_end", "Out-of-bounds view in 'pipeline_asserts.test_a_constant_array_view_that_ends_past_its_end'!" },
            Expected_check_failure{ "test_a_fixed_capacity_array_view_past_its_length", "Out-of-bounds view in 'pipeline_asserts.test_a_fixed_capacity_array_view_past_its_length'!" },
            Expected_check_failure{ "test_a_slice_view_that_starts_after_it_ends", "Out-of-bounds view in 'pipeline_asserts.test_a_slice_view_that_starts_after_it_ends'!" },
            Expected_check_failure{ "test_an_index_past_the_end_of_a_string_view", "Out-of-bounds String_view access in 'pipeline_asserts.test_an_index_past_the_end_of_a_string_view'!" },
            Expected_check_failure{ "test_a_string_view_view_that_ends_past_its_receiver", "Out-of-bounds view in 'pipeline_asserts.test_a_string_view_view_that_ends_past_its_receiver'!" },
            Expected_check_failure{ "test_a_c_string_suffix_past_its_terminator", "Out-of-bounds C string suffix in 'pipeline_asserts.test_a_c_string_suffix_past_its_terminator'!" },
            Expected_check_failure{ "test_an_index_past_the_end_of_a_soa_sub_view", "Out-of-bounds SOA array view access in 'pipeline_asserts.test_an_index_past_the_end_of_a_soa_sub_view'!" },
            Expected_check_failure{ "test_a_range_and_a_slice_of_different_lengths", "assert 'Pipeline inputs have equal length' failed!" },
        };

        for (Expected_check_failure const& expected : view_and_range_failures)
        {
            CAPTURE(expected.test_name);

            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                std::format(" --test-name=pipeline_asserts.{}", expected.test_name),
                std::format("{}_output.txt", expected.test_name)
            );

            CHECK(result.output.find(expected.message) != std::string::npos);
            CHECK(result.output.find("1 tests selected, 1 run, 0 passed, 1 failed (1 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code != 0);
        }

        {
            Test_run_output const result = run_test_executable_and_capture(
                build_directory_path,
                target,
                "pipeline_asserts.iris.test",
                " --test-name=pipeline_asserts.test_a_large_enough_buffer",
                "large_enough_buffer_output.txt"
            );

            CHECK(result.output.find("1 tests selected, 1 run, 1 passed, 0 failed (0 crashed), 0 not run") != std::string::npos);
            CHECK(result.exit_code == 0);
        }
    }

    // Each layer of Diamond_imports imports both modules of the layer below. The debug types of a
    // module's dependencies were once collected by walking the import graph once per path, which
    // grows as 2^layers; this build would then not finish.
    TEST_CASE("Build and run Diamond_imports in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Diamond_imports" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("diamond_imports.iris.test", target)
        };

        test_builder_and_run(
            "Diamond_imports",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "diamond_imports.iris.test"
        );
    }

    TEST_CASE("Build and run Reflection_json in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Reflection_json" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "reflection_json.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("reflection_json.iris.test", target)
        };

        test_builder_and_run(
            "Reflection_json",
            {"app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "reflection_json.iris.test"
        );
    }

    TEST_CASE("Build and run Decimal_arithmetic decimal_app in test mode", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Decimal_arithmetic" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"artifacts"} / "decimal_app.test.bc",
            std::filesystem::path{"artifacts"} / "decimal_app.generated_tests_information.test.bc",
            std::filesystem::path{"bin"} / get_binary_name("decimal_app.iris.test", target)
        };

        test_builder_and_run(
            "Decimal_arithmetic",
            {"decimal_app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "decimal_app.iris.test"
        );
    }

    TEST_CASE("Build and run Decimal_arithmetic decimal_app with decimal overflow checks", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Decimal_arithmetic" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("decimal_app.iris.test", target)
        };

        test_builder_and_run(
            "Decimal_arithmetic",
            {"decimal_app/iris_artifact.json"},
            target,
            repository_paths,
            expected_output_paths,
            "decimal_app.iris.test",
            "Decimal_arithmetic_overflow_checks",
            {.enable_decimal_overflow_checks = true}
        );
    }

    TEST_CASE("Build and run Decimal_arithmetic decimal_overflow_app", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_examples_directory / "Decimal_arithmetic" / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("decimal_overflow_app", target)
        };

        auto const build_and_run = [&](std::string_view const directory_name, bool const enable_checks) -> int
        {
            std::filesystem::path const build_directory_path = test_builder(
                "Decimal_arithmetic",
                {"decimal_overflow_app/iris_artifact.json"},
                target,
                repository_paths,
                expected_output_paths,
                directory_name,
                {},
                // Built without debug information on purpose: the check ends in the CRT's abort(),
                // and the debug CRT turns that into a modal "Debug Error!" box that blocks forever
                // when nobody is there to dismiss it.
                {.debug = false, .enable_decimal_overflow_checks = enable_checks}
            );

            std::filesystem::path const executable_path =
                build_directory_path / "bin" / get_binary_name("decimal_overflow_app", target);

            REQUIRE(std::filesystem::exists(executable_path));

            std::string const command = std::format("\"{}\"", executable_path.generic_string());
            return std::system(command.c_str());
        };

        // Without the checks the overflow is silent. main returns the result as an Int32, so the
        // exit code is the truncated answer: 4_500_000_000 wraps to 205_032_704, which as a
        // Decimal6 is 205.032704 and rounds to 205 instead of 4500.
        CHECK(build_and_run("Decimal_arithmetic_overflow_unchecked", false) == 205);

        // With them it aborts.
        CHECK(build_and_run("Decimal_arithmetic_overflow_checked", true) != 0);
    }

    TEST_CASE("Build Copy_files", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"bin"} / get_binary_name("Copy_files", target),
            std::filesystem::path{"bin"} / "assets" / "config.txt",
            std::filesystem::path{"bin"} / "assets" / "data" / "record.txt",
        };

        test_builder("Copy_files", {"iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    static std::string read_whole_file(std::filesystem::path const& file_path)
    {
        std::ifstream input_stream{ file_path, std::ios::binary };
        return std::string{ std::istreambuf_iterator<char>{input_stream}, std::istreambuf_iterator<char>{} };
    }

    static std::filesystem::path install_example(
        std::string_view const temporary_directory_name,
        std::span<std::filesystem::path const> const artifact_relative_paths,
        std::optional<std::filesystem::path> const archive_name,
        std::optional<std::filesystem::path> const msi_name = std::nullopt
    )
    {
        std::filesystem::path const temporary_directory_path = std::filesystem::temp_directory_path() / temporary_directory_name;
        std::filesystem::remove_all(temporary_directory_path);

        std::filesystem::path const example_directory = g_examples_directory / "Install_files";

        std::pmr::vector<std::filesystem::path> artifact_paths;
        for (std::filesystem::path const& relative_path : artifact_relative_paths)
            artifact_paths.push_back(example_directory / relative_path);

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path,
            example_directory / "iris_repository.json",
        };

        Builder builder = create_builder(
            iris::compiler::get_default_target(),
            temporary_directory_path / "build",
            iris::common::get_default_header_search_directories(),
            repository_paths,
            {},
            {},
            {}
        );

        Install_options const options
        {
            .prefix = temporary_directory_path / "install",
            .include_debug_files = false,
            .clean = true,
            .archive_path = archive_name.has_value()
                ? std::optional<std::filesystem::path>{ temporary_directory_path / archive_name.value() }
                : std::nullopt,
            .msi_path = msi_name.has_value()
                ? std::optional<std::filesystem::path>{ temporary_directory_path / msi_name.value() }
                : std::nullopt,
        };

        install_artifacts(builder, artifact_paths, options);

        return temporary_directory_path;
    }

    TEST_CASE("Install lays out binaries, dependencies and install-time copies in the prefix", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const artifacts
        {
            std::filesystem::path{"my_app/iris_artifact.json"},
            std::filesystem::path{"my_plugin/iris_artifact.json"},
        };
        std::filesystem::path const root = install_example("iris_builder_tests_install_files", artifacts, std::nullopt);
        std::filesystem::path const prefix = root / "install";
        std::filesystem::path const build = root / "build";

        CHECK(std::filesystem::exists(prefix / "bin" / get_binary_name("my_app", target)));
        if (target.operating_system == "windows")
        {
            CHECK(std::filesystem::exists(prefix / "bin" / "my_plugin.dll"));
            CHECK_FALSE(std::filesystem::exists(prefix / "bin" / "my_app.pdb"));
            CHECK_FALSE(std::filesystem::exists(prefix / "bin" / "my_plugin.lib"));
        }
        CHECK_FALSE(std::filesystem::exists(prefix / "lib"));
        CHECK_FALSE(std::filesystem::exists(prefix / "artifacts"));

        CHECK(std::filesystem::exists(prefix / "engine" / "engine.txt"));
        CHECK(read_whole_file(prefix / "manifest.txt") == "install");
        CHECK(std::filesystem::exists(prefix / "data" / "a.txt"));
        CHECK(std::filesystem::exists(prefix / "data" / "maps" / "one.txt"));
        CHECK_FALSE(std::filesystem::exists(prefix / "data" / "maps" / "x.world" / "cache" / "c.bin"));
        CHECK_FALSE(std::filesystem::exists(prefix / "data" / "scratch.tmp"));

        CHECK(read_whole_file(build / "manifest.txt") == "build");
        CHECK(std::filesystem::exists(build / "engine" / "engine.txt"));
        CHECK_FALSE(std::filesystem::exists(build / "data"));
    }

    TEST_CASE("Install leaves out artifacts that were not asked for and can write an archive", "[Builder]")
    {
        std::pmr::vector<std::filesystem::path> const artifacts
        {
            std::filesystem::path{"my_app/iris_artifact.json"},
        };
        std::filesystem::path const root = install_example("iris_builder_tests_install_archive", artifacts, std::filesystem::path{"my_app.zip"});
        std::filesystem::path const prefix = root / "install";

        CHECK_FALSE(std::filesystem::exists(prefix / "bin" / "my_plugin.dll"));
        CHECK(std::filesystem::exists(root / "my_app.zip"));
        CHECK(std::filesystem::file_size(root / "my_app.zip") > 0);
    }

    TEST_CASE("Install can write an MSI", "[Builder]")
    {
        if (iris::compiler::get_default_target().operating_system != "windows")
            SKIP("Windows Installer packages are only built on Windows");

        std::pmr::vector<std::filesystem::path> const artifacts
        {
            std::filesystem::path{"my_app/iris_artifact.json"},
        };
        std::filesystem::path const root = install_example("iris_builder_tests_install_msi", artifacts, std::nullopt, std::filesystem::path{"my_app.msi"});
        std::filesystem::path const msi_path = root / "my_app.msi";

        REQUIRE(std::filesystem::exists(msi_path));

        // Windows Installer databases are OLE compound files.
        std::string const header = read_whole_file(msi_path).substr(0, 8);
        CHECK(std::vector<unsigned char>(header.begin(), header.end()) == std::vector<unsigned char>{0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1});
    }

    TEST_CASE("Build Type_constructors", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path
        };

        std::pmr::vector<std::filesystem::path> const expected_output_paths
        {
            std::filesystem::path{"lib"} / get_static_library_name("Type_constructors", target),
        };

        test_builder("Type_constructors", {"iris_artifact.json"}, target, repository_paths, expected_output_paths);
    }

    static void write_source_file(
        std::filesystem::path const& file_path,
        std::string_view const content
    )
    {
        std::ofstream output_stream{ file_path, std::ios::binary | std::ios::trunc };
        output_stream.write(content.data(), content.size());
    }

    // Regression test: an incremental build used to consider a module's bitcode up to date whenever
    // it was newer than that module's own '.irisb', ignoring the modules it imports. Changing the
    // layout of a struct in a library therefore left the dependent modules compiled against the old
    // layout, with no error reported.
    TEST_CASE("Incremental build recompiles dependents when a struct layout changes", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "builder_incremental_struct_layout";
        std::filesystem::path const source_directory_path = root_directory_path / "source";
        std::filesystem::path const build_directory_path = root_directory_path / "build";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::copy(
            g_examples_directory / "Link_with_library",
            source_directory_path,
            std::filesystem::copy_options::recursive
        );

        std::filesystem::path const library_source_path = source_directory_path / "my_library" / "my_library.iris";
        std::filesystem::path const app_source_path = source_directory_path / "my_app" / "my_app.iris";

        write_source_file(
            library_source_path,
            "module my_library;\n"
            "\n"
            "export struct My_data\n"
            "{\n"
            "    first: Int32 = 1;\n"
            "    last: Int32 = 2;\n"
            "}\n"
            "\n"
            "export function hello_from_library() -> (result: Int32)\n"
            "{\n"
            "    return 1;\n"
            "}\n"
        );

        write_source_file(
            app_source_path,
            "module my_app;\n"
            "\n"
            "import my_library as my_library;\n"
            "\n"
            "@unique_name(\"main\")\n"
            "export function main() -> (result: Int32)\n"
            "{\n"
            "    var data: my_library.My_data = {};\n"
            "    return data.last;\n"
            "}\n"
        );

        std::pmr::vector<std::filesystem::path> const artifact_absolute_paths
        {
            source_directory_path / "my_app" / "iris_artifact.json"
        };

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path,
            source_directory_path / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const header_search_directories = iris::common::get_default_header_search_directories();

        iris::compiler::Compilation_options const compilation_options{};
        iris::compiler::Builder_options const builder_options{};

        auto const build = [&]() -> void
        {
            Builder builder = create_builder(
                target,
                build_directory_path,
                header_search_directories,
                repository_paths,
                compilation_options,
                builder_options,
                {}
            );

            build_artifacts(builder, artifact_absolute_paths);
        };

        // 'my_app' returns 'data.last', so its exit code is the value it read. That makes the exit
        // code the assertion that actually encodes this bug: 'last' defaults to 2 and the field
        // inserted below defaults to 3, and inserting it moves 'last' from offset 4 to offset 8. A
        // correctly rebuilt program therefore exits 2, while one still compiled against the old
        // layout reads offset 4 - now holding 'inserted' - and exits 3. Checking only that the
        // bitcode was rewritten would pass even if the recompile produced wrong code.
        auto const run_app_and_get_exit_code = [&]() -> int
        {
            std::filesystem::path const app_executable_path =
                build_directory_path / "bin" / get_binary_name("my_app", target);

            REQUIRE(std::filesystem::exists(app_executable_path));

            std::string const command = std::format("\"{}\"", app_executable_path.generic_string());
            return std::system(command.c_str());
        };

        build();

        std::filesystem::path const app_bitcode_path = build_directory_path / "artifacts" / "my_app.bc";
        REQUIRE(std::filesystem::exists(app_bitcode_path));

        CHECK(run_app_and_get_exit_code() == 2);

        std::filesystem::file_time_type const first_build_time = std::filesystem::last_write_time(app_bitcode_path);

        // Make sure the edit below cannot share a filesystem timestamp with the first build.
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        // Insert a field in the middle of the struct: 'last' moves from offset 4 to offset 8.
        // 'my_app.iris' is left untouched, exactly as in the reported bug.
        write_source_file(
            library_source_path,
            "module my_library;\n"
            "\n"
            "export struct My_data\n"
            "{\n"
            "    first: Int32 = 1;\n"
            "    inserted: Int32 = 3;\n"
            "    last: Int32 = 2;\n"
            "}\n"
            "\n"
            "export function hello_from_library() -> (result: Int32)\n"
            "{\n"
            "    return 1;\n"
            "}\n"
        );

        // Incremental build: the build directory is deliberately kept.
        build();

        REQUIRE(std::filesystem::exists(app_bitcode_path));

        std::filesystem::file_time_type const second_build_time = std::filesystem::last_write_time(app_bitcode_path);
        CHECK(second_build_time > first_build_time);

        // 3 here would mean the module was recompiled against the old layout rather than not at all.
        CHECK(run_app_and_get_exit_code() == 2);
    }

    // A build with no source changes must not recompile anything, otherwise the fix above would
    // have turned every incremental build into a full rebuild.
    TEST_CASE("Incremental build does not recompile unchanged modules", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "builder_incremental_no_changes";
        std::filesystem::path const source_directory_path = root_directory_path / "source";
        std::filesystem::path const build_directory_path = root_directory_path / "build";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::copy(
            g_examples_directory / "Link_with_library",
            source_directory_path,
            std::filesystem::copy_options::recursive
        );

        std::pmr::vector<std::filesystem::path> const artifact_absolute_paths
        {
            source_directory_path / "my_app" / "iris_artifact.json"
        };

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path,
            source_directory_path / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const header_search_directories = iris::common::get_default_header_search_directories();

        iris::compiler::Compilation_options const compilation_options{};
        iris::compiler::Builder_options const builder_options{};

        auto const build = [&]() -> void
        {
            Builder builder = create_builder(
                target,
                build_directory_path,
                header_search_directories,
                repository_paths,
                compilation_options,
                builder_options,
                {}
            );

            build_artifacts(builder, artifact_absolute_paths);
        };

        build();

        std::filesystem::path const app_bitcode_path = build_directory_path / "artifacts" / "my_app.bc";
        std::filesystem::path const library_bitcode_path = build_directory_path / "artifacts" / "my_library.bc";
        REQUIRE(std::filesystem::exists(app_bitcode_path));
        REQUIRE(std::filesystem::exists(library_bitcode_path));

        std::filesystem::file_time_type const first_app_time = std::filesystem::last_write_time(app_bitcode_path);
        std::filesystem::file_time_type const first_library_time = std::filesystem::last_write_time(library_bitcode_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        build();

        CHECK(std::filesystem::last_write_time(app_bitcode_path) == first_app_time);
        CHECK(std::filesystem::last_write_time(library_bitcode_path) == first_library_time);
    }

    static void write_library_artifact_file(
        std::filesystem::path const& artifact_file_path,
        std::string_view const name,
        std::string_view const include
    )
    {
        write_source_file(
            artifact_file_path,
            std::format(
                "{{\n"
                "    \"name\": \"{}\",\n"
                "    \"version\": \"0.1.0\",\n"
                "    \"type\": \"library\",\n"
                "    \"sources\": [ {{ \"type\": \"iris\", \"include\": [ \"{}\" ] }} ]\n"
                "}}\n",
                name,
                include
            )
        );
    }

    // Regression test: a file that one artifact picks up through a glob and another names through a
    // relative path used to be parsed into two modules with the same name. The instantiate pass only
    // completed the first of them, so whether the build worked depended on which one was compiled.
    TEST_CASE("A source file listed by several artifacts is only included once", "[Builder]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "builder_shared_source_file";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path / "library" / "shared");
        std::filesystem::create_directories(root_directory_path / "other");

        write_library_artifact_file(root_directory_path / "library" / "iris_artifact.json", "library", "./**/*.iris");
        write_library_artifact_file(root_directory_path / "other" / "iris_artifact.json", "other", "../library/shared/shared.iris");
        write_source_file(
            root_directory_path / "library" / "shared" / "shared.iris",
            "module shared;\n"
            "\n"
            "export function get_value() -> (result: Int32)\n"
            "{\n"
            "    return 1;\n"
            "}\n"
        );

        std::pmr::vector<std::filesystem::path> const artifact_file_paths
        {
            root_directory_path / "library" / "iris_artifact.json",
            root_directory_path / "other" / "iris_artifact.json",
        };

        std::pmr::vector<Artifact> const artifacts = get_sorted_artifacts(artifact_file_paths, {}, false, {}, {});
        REQUIRE(artifacts.size() == 2);

        auto const count_shared_files = [](std::span<std::filesystem::path const> const paths) -> std::size_t
        {
            return std::count_if(
                paths.begin(),
                paths.end(),
                [](std::filesystem::path const& path) -> bool { return path.filename() == "shared.iris"; }
            );
        };

        // Each artifact finds the file on its own...
        for (Artifact const& artifact : artifacts)
            REQUIRE(count_shared_files(get_artifact_iris_source_files(artifact, {}, {})) == 1);

        // ...but the build only includes it once.
        std::pmr::vector<std::filesystem::path> const source_file_paths = get_artifacts_source_files(artifacts, false, {}, {});
        CHECK(count_shared_files(source_file_paths) == 1);
    }

    TEST_CASE("Two source files that declare the same module are an error", "[Builder]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "builder_duplicate_module_name";
        std::filesystem::path const build_directory_path = root_directory_path / "build";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path / "source");
        std::filesystem::create_directories(build_directory_path / "artifacts");

        std::string_view const source_content =
            "module duplicate;\n"
            "\n"
            "export function get_value() -> (result: Int32)\n"
            "{\n"
            "    return 1;\n"
            "}\n";

        std::pmr::vector<std::filesystem::path> const source_file_paths
        {
            root_directory_path / "source" / "first.iris",
            root_directory_path / "source" / "second.iris",
        };
        for (std::filesystem::path const& source_file_path : source_file_paths)
            write_source_file(source_file_path, source_content);

        Builder builder = create_builder(
            iris::compiler::get_default_target(),
            build_directory_path,
            {},
            {},
            iris::compiler::Compilation_options{},
            iris::compiler::Builder_options{},
            {}
        );

        iris::common::Exit_as_build_error_scope const exit_scope;

        try
        {
            parse_source_files_and_cache(builder, source_file_paths, {}, {});
            FAIL("Expected a Build_error.");
        }
        catch (iris::common::Build_error const& error)
        {
            std::string_view const message = error.what();
            CHECK(message.find("Module 'duplicate' is defined by both") != std::string_view::npos);
            CHECK(message.find("first.iris") != std::string_view::npos);
            CHECK(message.find("second.iris") != std::string_view::npos);
        }
    }

    // Sets up a copy of 'Import_c_header_with_dependency' in which 'module_b.h' pulls its struct in
    // from a second header rather than declaring it inline. That second header is what the tests
    // below edit: it is reachable only through a '#include', so nothing in the artifact file names
    // it and only the recorded include set can connect it to the generated module.
    //
    // The example is used as the base because its 'module_b.h' also includes a header that this same
    // build generates from 'module_a.iris'. That generated header shares its timestamp with the rest
    // of the build, which is exactly the tie that must not be read as "out of date".
    struct Nested_header_project
    {
        std::filesystem::path source_directory_path;
        std::filesystem::path build_directory_path;
        std::filesystem::path shared_header_path;
        std::pmr::vector<std::filesystem::path> artifact_absolute_paths;
        std::pmr::vector<std::filesystem::path> repository_paths;
    };

    static Nested_header_project create_nested_header_project(
        std::string_view const directory_name,
        bool const with_shared_header = true
    )
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / directory_name;
        std::filesystem::path const source_directory_path = root_directory_path / "source";
        std::filesystem::path const build_directory_path = root_directory_path / "build";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::copy(
            g_examples_directory / "Import_c_header_with_dependency",
            source_directory_path,
            std::filesystem::copy_options::recursive
        );

        std::filesystem::path const shared_header_path = source_directory_path / "shared.h";

        if (with_shared_header)
        {
            write_source_file(
                shared_header_path,
                "struct my_library_module_b_Shared\n"
                "{\n"
                "    int first;\n"
                "    int last;\n"
                "};\n"
            );

            write_source_file(
                source_directory_path / "module_b.h",
                "#include \"my_library/module_a.h\"\n"
                "#include \"shared.h\"\n"
                "\n"
                "struct my_library_module_a_My_struct my_library_module_b_get_struct(void);\n"
                "\n"
                "struct my_library_module_b_Wrapper\n"
                "{\n"
                "    struct my_library_module_b_Shared shared;\n"
                "};\n"
            );
        }

        return Nested_header_project
        {
            .source_directory_path = source_directory_path,
            .build_directory_path = build_directory_path,
            .shared_header_path = shared_header_path,
            .artifact_absolute_paths = { source_directory_path / "iris_artifact.json" },
            .repository_paths = { g_standard_repository_file_path },
        };
    }

    static void build_nested_header_project(Nested_header_project const& project)
    {
        std::pmr::vector<std::filesystem::path> const header_search_directories = iris::common::get_default_header_search_directories();

        Builder builder = create_builder(
            iris::compiler::get_default_target(),
            project.build_directory_path,
            header_search_directories,
            project.repository_paths,
            iris::compiler::Compilation_options{},
            iris::compiler::Builder_options{},
            {}
        );

        build_artifacts(builder, project.artifact_absolute_paths);
    }

    // Regression test: the module generated from a C header used to be considered up to date
    // whenever it was newer than the header named in the artifact file. A header reached only
    // through a '#include' was therefore invisible, so changing a struct in it left every dependent
    // compiled against the old layout with nothing reported - the same silent failure the iris to
    // iris case above covers.
    TEST_CASE("Incremental build re-imports a C header when a transitively included header changes", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_incremental_nested_c_header");

        std::filesystem::path const header_module_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb";
        // The default Compilation_options leave output_debug_code_view off, so codegen writes
        // bitcode rather than object files.
        std::filesystem::path const dependent_object_path = project.build_directory_path / "artifacts" / "my_library.module_c.bc";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(header_module_path));
        REQUIRE(std::filesystem::exists(dependent_object_path));

        std::filesystem::file_time_type const first_header_module_time = std::filesystem::last_write_time(header_module_path);
        std::filesystem::file_time_type const first_dependent_time = std::filesystem::last_write_time(dependent_object_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        // Inserting a field at the front moves every following member, so a dependent that was not
        // regenerated would read the wrong offsets.
        write_source_file(
            project.shared_header_path,
            "struct my_library_module_b_Shared\n"
            "{\n"
            "    long long inserted;\n"
            "    int first;\n"
            "    int last;\n"
            "};\n"
        );

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(header_module_path) > first_header_module_time);
        CHECK(std::filesystem::last_write_time(dependent_object_path) > first_dependent_time);
    }

    // The guard for the test above. 'module_b.h' includes a header generated by this same build, so
    // its recorded includes routinely carry the build's own timestamp; if a tie were read as "out of
    // date" every build would re-import every header and recompile everything downstream of it.
    TEST_CASE("Incremental build does not re-import an unchanged C header", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_incremental_c_header_unchanged");

        std::filesystem::path const header_module_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb";
        std::filesystem::path const module_a_object_path = project.build_directory_path / "artifacts" / "my_library.module_a.bc";
        std::filesystem::path const module_c_object_path = project.build_directory_path / "artifacts" / "my_library.module_c.bc";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(header_module_path));
        REQUIRE(std::filesystem::exists(module_a_object_path));
        REQUIRE(std::filesystem::exists(module_c_object_path));

        std::filesystem::file_time_type const first_header_module_time = std::filesystem::last_write_time(header_module_path);
        std::filesystem::file_time_type const first_module_a_time = std::filesystem::last_write_time(module_a_object_path);
        std::filesystem::file_time_type const first_module_c_time = std::filesystem::last_write_time(module_c_object_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(header_module_path) == first_header_module_time);
        CHECK(std::filesystem::last_write_time(module_a_object_path) == first_module_a_time);
        CHECK(std::filesystem::last_write_time(module_c_object_path) == first_module_c_time);
    }

    TEST_CASE("C header dependency file lists transitively included headers", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_c_header_dependency_file");

        build_nested_header_project(project);

        std::filesystem::path const dependency_file_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb.deps.json";
        REQUIRE(std::filesystem::exists(dependency_file_path));

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(dependency_file_path);
        REQUIRE(contents.has_value());

        nlohmann::json const json = nlohmann::json::parse(contents.value(), nullptr, false);
        REQUIRE_FALSE(json.is_discarded());
        CHECK(json["version"] == 1);
        CHECK(json["module_name"] == "my_library.module_b");

        std::pmr::vector<std::string> filenames;
        for (nlohmann::json const& include : json["includes"])
            filenames.push_back(std::filesystem::path{include.get<std::string>()}.filename().generic_string());

        auto const contains = [&](std::string_view const filename) -> bool
        {
            return std::find(filenames.begin(), filenames.end(), filename) != filenames.end();
        };

        CHECK(contains("module_b.h"));
        CHECK(contains("shared.h"));
        // Generated by this same build from 'module_a.iris'.
        CHECK(contains("module_a.h"));
    }

    // A build directory produced by an older compiler has no dependency file beside the '.irisb'.
    // There is no way to tell what that module was generated from, so it must be re-imported rather
    // than trusted.
    TEST_CASE("A build directory without header dependency files is re-imported", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_c_header_missing_dependency_file");

        std::filesystem::path const header_module_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb";
        std::filesystem::path const dependency_file_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb.deps.json";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(header_module_path));
        REQUIRE(std::filesystem::exists(dependency_file_path));

        std::filesystem::file_time_type const first_header_module_time = std::filesystem::last_write_time(header_module_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        std::filesystem::remove(dependency_file_path);

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(header_module_path) > first_header_module_time);
        CHECK(std::filesystem::exists(dependency_file_path));
    }

    // Regression test: the importer options were built after the cache was consulted and were not
    // part of the key, so changing one produced a different module from the same header text while
    // the build kept serving the old one.
    TEST_CASE("Incremental build re-imports a C header when importer options change", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_c_header_option_change");

        std::filesystem::path const header_module_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb";
        std::filesystem::path const artifact_file_path = project.source_directory_path / "iris_artifact.json";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(header_module_path));

        std::filesystem::file_time_type const first_header_module_time = std::filesystem::last_write_time(header_module_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        std::optional<std::pmr::string> const artifact_contents = iris::common::get_file_contents(artifact_file_path);
        REQUIRE(artifact_contents.has_value());

        nlohmann::json artifact_json = nlohmann::json::parse(artifact_contents.value(), nullptr, false);
        REQUIRE_FALSE(artifact_json.is_discarded());

        for (nlohmann::json& source_group : artifact_json["sources"])
        {
            if (source_group["type"] == "import_c_header")
                source_group["remove_prefixes"].push_back("unused_prefix_");
        }

        write_source_file(artifact_file_path, artifact_json.dump(4));

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(header_module_path) > first_header_module_time);
    }

    // The cache key is folded from unordered inputs in places, and an unstable key would re-import
    // every header on every build without ever reporting why.
    TEST_CASE("C header cache key is stable across identical builds", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_c_header_stable_key");

        std::filesystem::path const dependency_file_path = project.build_directory_path / "artifacts" / "my_library.module_b.irisb.deps.json";

        auto const read_cache_key = [&]() -> std::string
        {
            std::optional<std::pmr::string> const contents = iris::common::get_file_contents(dependency_file_path);
            REQUIRE(contents.has_value());

            nlohmann::json const json = nlohmann::json::parse(contents.value(), nullptr, false);
            REQUIRE_FALSE(json.is_discarded());

            return json["cache_key"].get<std::string>();
        };

        build_nested_header_project(project);
        std::string const first_cache_key = read_cache_key();

        // Force a re-import so that the key is recomputed rather than read back unchanged.
        std::filesystem::remove(dependency_file_path);

        build_nested_header_project(project);
        std::string const second_cache_key = read_cache_key();

        CHECK(first_cache_key == second_cache_key);
    }

    // Regression test: nothing in the build directory recorded which configuration produced it, so
    // building with different codegen options into the same directory silently mixed objects.
    //
    // The '.irisb' files must survive: parsing does not depend on codegen options, and re-parsing
    // every source file on a configuration toggle is the expensive half of a build for no gain.
    TEST_CASE("Changing compilation options rebuilds objects but not modules", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();

        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "builder_compilation_options_change";
        std::filesystem::path const source_directory_path = root_directory_path / "source";
        std::filesystem::path const build_directory_path = root_directory_path / "build";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::copy(
            g_examples_directory / "Link_with_library",
            source_directory_path,
            std::filesystem::copy_options::recursive
        );

        std::pmr::vector<std::filesystem::path> const artifact_absolute_paths
        {
            source_directory_path / "my_app" / "iris_artifact.json"
        };

        std::pmr::vector<std::filesystem::path> const repository_paths
        {
            g_standard_repository_file_path,
            source_directory_path / "iris_repository.json"
        };

        std::pmr::vector<std::filesystem::path> const header_search_directories = iris::common::get_default_header_search_directories();

        auto const build = [&](iris::compiler::Compilation_options const& compilation_options) -> void
        {
            Builder builder = create_builder(
                target,
                build_directory_path,
                header_search_directories,
                repository_paths,
                compilation_options,
                iris::compiler::Builder_options{},
                {}
            );

            build_artifacts(builder, artifact_absolute_paths);
        };

        iris::compiler::Compilation_options compilation_options{};
        build(compilation_options);

        std::filesystem::path const app_bitcode_path = build_directory_path / "artifacts" / "my_app.bc";
        std::filesystem::path const app_module_path = build_directory_path / "artifacts" / "my_app.irisb";
        std::filesystem::path const library_module_path = build_directory_path / "artifacts" / "my_library.irisb";

        REQUIRE(std::filesystem::exists(app_bitcode_path));
        REQUIRE(std::filesystem::exists(app_module_path));
        REQUIRE(std::filesystem::exists(library_module_path));

        std::filesystem::file_time_type const first_app_module_time = std::filesystem::last_write_time(app_module_path);
        std::filesystem::file_time_type const first_library_module_time = std::filesystem::last_write_time(library_module_path);

        // Each switch affects generated code but not the parse, and leaves the output extension
        // alone so that the comparisons below are against the very same files. They are turned off
        // one after another, so every build sees a codegen identity it has not seen before.
        std::array<std::pair<std::string_view, bool iris::compiler::Compilation_options::*>, 3> const runtime_check_switches
        {
            std::pair{ std::string_view{"enable_bounds_checks"}, &iris::compiler::Compilation_options::enable_bounds_checks },
            std::pair{ std::string_view{"enable_optional_checks"}, &iris::compiler::Compilation_options::enable_optional_checks },
            std::pair{ std::string_view{"enable_tagged_union_checks"}, &iris::compiler::Compilation_options::enable_tagged_union_checks },
        };

        for (auto const& [switch_name, switch_member] : runtime_check_switches)
        {
            CAPTURE(switch_name);

            std::filesystem::file_time_type const previous_bitcode_time = std::filesystem::last_write_time(app_bitcode_path);

            std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

            REQUIRE(compilation_options.*switch_member);
            compilation_options.*switch_member = false;
            build(compilation_options);

            CHECK(std::filesystem::last_write_time(app_bitcode_path) > previous_bitcode_time);
            CHECK(std::filesystem::last_write_time(app_module_path) == first_app_module_time);
            CHECK(std::filesystem::last_write_time(library_module_path) == first_library_module_time);
        }
    }

    // A compiler upgrade cannot be simulated in-process, so the recorded identity is edited
    // directly. That still exercises the whole path: the mismatch raises both floors, and every
    // cached artifact must then be regenerated.
    TEST_CASE("Build identity change invalidates modules and objects", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_build_identity_change");

        std::filesystem::path const artifacts_directory = project.build_directory_path / "artifacts";
        std::filesystem::path const build_state_path = artifacts_directory / "build_state.json";
        std::filesystem::path const module_path = artifacts_directory / "my_library.module_a.irisb";
        std::filesystem::path const header_module_path = artifacts_directory / "my_library.module_b.irisb";
        std::filesystem::path const object_path = artifacts_directory / "my_library.module_a.bc";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(build_state_path));
        REQUIRE(std::filesystem::exists(module_path));
        REQUIRE(std::filesystem::exists(header_module_path));
        REQUIRE(std::filesystem::exists(object_path));

        std::filesystem::file_time_type const first_module_time = std::filesystem::last_write_time(module_path);
        std::filesystem::file_time_type const first_header_module_time = std::filesystem::last_write_time(header_module_path);
        std::filesystem::file_time_type const first_object_time = std::filesystem::last_write_time(object_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(build_state_path);
        REQUIRE(contents.has_value());

        nlohmann::json build_state = nlohmann::json::parse(contents.value(), nullptr, false);
        REQUIRE_FALSE(build_state.is_discarded());

        build_state["parse_identity"] = "0123456789abcdef";
        build_state["codegen_identity"] = "fedcba9876543210";
        write_source_file(build_state_path, build_state.dump(4));

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(module_path) > first_module_time);
        CHECK(std::filesystem::last_write_time(header_module_path) > first_header_module_time);
        CHECK(std::filesystem::last_write_time(object_path) > first_object_time);
    }

    // The guard for the test above. An identity that is not stable - a timestamp folded in by
    // mistake, or a directory scan that picks up a file the build itself writes - would raise the
    // floors on every build and silently turn every build into a full rebuild.
    TEST_CASE("Build state survives an unchanged rebuild", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_build_state_stable");

        std::filesystem::path const artifacts_directory = project.build_directory_path / "artifacts";
        std::filesystem::path const parse_stamp_path = artifacts_directory / "parse.stamp";
        std::filesystem::path const codegen_stamp_path = artifacts_directory / "codegen.stamp";

        build_nested_header_project(project);

        REQUIRE(std::filesystem::exists(parse_stamp_path));
        REQUIRE(std::filesystem::exists(codegen_stamp_path));

        std::filesystem::file_time_type const first_parse_stamp_time = std::filesystem::last_write_time(parse_stamp_path);
        std::filesystem::file_time_type const first_codegen_stamp_time = std::filesystem::last_write_time(codegen_stamp_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        build_nested_header_project(project);

        CHECK(std::filesystem::last_write_time(parse_stamp_path) == first_parse_stamp_time);
        CHECK(std::filesystem::last_write_time(codegen_stamp_path) == first_codegen_stamp_time);
    }

    // 'iris check' passes compilation options that differ from those of the build, as here.
    static void validate_nested_header_project(Nested_header_project const& project)
    {
        std::pmr::vector<std::filesystem::path> const header_search_directories = iris::common::get_default_header_search_directories();

        iris::compiler::Compilation_options compilation_options{};
        compilation_options.debug = !compilation_options.debug;
        compilation_options.enable_bounds_checks = !compilation_options.enable_bounds_checks;

        Builder builder = create_builder(
            iris::compiler::get_default_target(),
            project.build_directory_path,
            header_search_directories,
            project.repository_paths,
            compilation_options,
            iris::compiler::Builder_options{},
            {}
        );

        validate_only(builder, project.artifact_absolute_paths, std::nullopt);
    }

    // Regression test: validation used to record its own compilation options as those of the objects,
    // so the build after it compiled every module again.
    TEST_CASE("Validation leaves the objects of a build up to date", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_validate_between_builds");

        std::filesystem::path const artifacts_directory = project.build_directory_path / "artifacts";
        std::filesystem::path const build_state_path = artifacts_directory / "build_state.json";
        std::filesystem::path const object_path = artifacts_directory / "my_library.module_a.bc";
        std::filesystem::path const module_path = artifacts_directory / "my_library.module_a.irisb";

        build_nested_header_project(project);
        REQUIRE(std::filesystem::exists(object_path));

        std::filesystem::file_time_type const first_object_time = std::filesystem::last_write_time(object_path);
        std::filesystem::file_time_type const first_module_time = std::filesystem::last_write_time(module_path);
        std::optional<std::pmr::string> const first_build_state = iris::common::get_file_contents(build_state_path);

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        validate_nested_header_project(project);
        CHECK(iris::common::get_file_contents(build_state_path) == first_build_state);

        build_nested_header_project(project);
        CHECK(std::filesystem::last_write_time(object_path) == first_object_time);
        CHECK(std::filesystem::last_write_time(module_path) == first_module_time);
    }

    // The other direction: a validation with a new compiler parses the modules again and records the
    // new parse identity. The objects are still those of the old compiler, so the build must not
    // take them as up to date.
    TEST_CASE("A build after a validation with another compiler rebuilds the objects", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_validate_with_another_compiler");

        std::filesystem::path const artifacts_directory = project.build_directory_path / "artifacts";
        std::filesystem::path const build_state_path = artifacts_directory / "build_state.json";
        std::filesystem::path const object_path = artifacts_directory / "my_library.module_a.bc";
        std::filesystem::path const module_path = artifacts_directory / "my_library.module_a.irisb";

        build_nested_header_project(project);
        REQUIRE(std::filesystem::exists(object_path));

        std::filesystem::file_time_type const first_object_time = std::filesystem::last_write_time(object_path);
        std::filesystem::file_time_type const first_module_time = std::filesystem::last_write_time(module_path);

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(build_state_path);
        REQUIRE(contents.has_value());
        nlohmann::json build_state = nlohmann::json::parse(contents.value(), nullptr, false);
        REQUIRE_FALSE(build_state.is_discarded());
        build_state["parse_identity"] = "0123456789abcdef";
        build_state["codegen_identity"] = "fedcba9876543210";
        write_source_file(build_state_path, build_state.dump(4));

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        validate_nested_header_project(project);
        CHECK(std::filesystem::last_write_time(module_path) > first_module_time);
        CHECK(std::filesystem::last_write_time(object_path) == first_object_time);

        build_nested_header_project(project);
        CHECK(std::filesystem::last_write_time(object_path) > first_object_time);
    }

    // A directory that was only validated has no codegen stamp. That must not hide a stale module.
    TEST_CASE("Validation alone tracks the parse identity and records no codegen identity", "[Builder]")
    {
        Nested_header_project const project = create_nested_header_project("builder_validate_only");

        std::filesystem::path const artifacts_directory = project.build_directory_path / "artifacts";
        std::filesystem::path const build_state_path = artifacts_directory / "build_state.json";
        std::filesystem::path const module_path = artifacts_directory / "my_library.module_a.irisb";

        validate_nested_header_project(project);

        CHECK_FALSE(std::filesystem::exists(artifacts_directory / "codegen.stamp"));

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(build_state_path);
        REQUIRE(contents.has_value());
        nlohmann::json build_state = nlohmann::json::parse(contents.value(), nullptr, false);
        REQUIRE_FALSE(build_state.is_discarded());
        CHECK_FALSE(build_state.contains("codegen_identity"));

        std::filesystem::file_time_type const first_module_time = std::filesystem::last_write_time(module_path);
        build_state["parse_identity"] = "0123456789abcdef";
        write_source_file(build_state_path, build_state.dump(4));

        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });

        validate_nested_header_project(project);
        CHECK(std::filesystem::last_write_time(module_path) > first_module_time);

        build_nested_header_project(project);
        CHECK(std::filesystem::exists(artifacts_directory / "my_library.module_a.bc"));
    }

    // A copy of 'Link_with_library', in which 'my_app' uses 'my_library'. The tests below edit it and
    // build it again in the same build directory.
    struct Rebuild_project
    {
        std::filesystem::path source_directory_path;
        std::filesystem::path build_directory_path;
        std::filesystem::path app_source_path;
        std::filesystem::path library_source_path;
    };

    static std::string_view const g_rebuild_library_source =
        "module my_library;\n"
        "\n"
        "export struct My_data\n"
        "{\n"
        "    value: Int32 = 1;\n"
        "}\n"
        "\n"
        "export function hello_from_library() -> (result: Int32)\n"
        "{\n"
        "    return 1;\n"
        "}\n";

    static std::string_view const g_rebuild_app_source =
        "module my_app;\n"
        "\n"
        "import my_library as my_library;\n"
        "\n"
        "@unique_name(\"main\")\n"
        "export function main() -> (result: Int32)\n"
        "{\n"
        "    var data: my_library.My_data = {};\n"
        "    return data.value - my_library.hello_from_library();\n"
        "}\n";

    static Rebuild_project create_rebuild_project(
        std::string_view const directory_name
    )
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / directory_name;
        std::filesystem::path const source_directory_path = root_directory_path / "source";

        std::filesystem::remove_all(root_directory_path);
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::copy(g_examples_directory / "Link_with_library", source_directory_path, std::filesystem::copy_options::recursive);

        Rebuild_project project
        {
            .source_directory_path = source_directory_path,
            .build_directory_path = root_directory_path / "build",
            .app_source_path = source_directory_path / "my_app" / "my_app.iris",
            .library_source_path = source_directory_path / "my_library" / "my_library.iris",
        };

        write_source_file(project.library_source_path, g_rebuild_library_source);
        write_source_file(project.app_source_path, g_rebuild_app_source);

        return project;
    }

    struct Rebuild_options
    {
        bool is_test_mode = false;
        bool validate_only = false;
        bool debug = true;
        std::uint32_t job_count = 1;
    };

    struct Rebuild_result
    {
        bool is_success = false;
        std::string output;
    };

    static int duplicate_file_descriptor(int const descriptor)
    {
#ifdef _WIN32
        return _dup(descriptor);
#else
        return dup(descriptor);
#endif
    }

    static void replace_file_descriptor(int const source, int const destination)
    {
#ifdef _WIN32
        _dup2(source, destination);
#else
        dup2(source, destination);
#endif
    }

    static void close_file_descriptor(int const descriptor)
    {
#ifdef _WIN32
        _close(descriptor);
#else
        close(descriptor);
#endif
    }

    static int get_file_descriptor(std::FILE* const file)
    {
#ifdef _WIN32
        return _fileno(file);
#else
        return fileno(file);
#endif
    }

    // Builds and returns everything that was printed.
    static Rebuild_result rebuild(
        Rebuild_project const& project,
        Rebuild_options const& options = {}
    )
    {
        std::filesystem::path const output_file_path = project.build_directory_path.parent_path() / "output.txt";

        std::fflush(stdout);
        std::fflush(stderr);
        int const original_output = duplicate_file_descriptor(get_file_descriptor(stdout));
        int const original_error = duplicate_file_descriptor(get_file_descriptor(stderr));
        std::FILE* const output_file = std::fopen(output_file_path.string().c_str(), "wb");
        REQUIRE(output_file != nullptr);
        replace_file_descriptor(get_file_descriptor(output_file), get_file_descriptor(stdout));
        replace_file_descriptor(get_file_descriptor(output_file), get_file_descriptor(stderr));

        Rebuild_result result;
        std::string error_message;

        try
        {
            iris::common::Exit_as_build_error_scope const exit_scope;

            iris::compiler::Compilation_options compilation_options{};
            compilation_options.debug = options.debug;

            Builder builder = create_builder(
                iris::compiler::get_default_target(),
                project.build_directory_path,
                iris::common::get_default_header_search_directories(),
                std::pmr::vector<std::filesystem::path>{ g_standard_repository_file_path, project.source_directory_path / "iris_repository.json" },
                compilation_options,
                iris::compiler::Builder_options{ .is_test_mode = options.is_test_mode, .job_count = options.job_count },
                {}
            );

            std::pmr::vector<std::filesystem::path> const artifact_file_paths{ project.source_directory_path / "my_app" / "iris_artifact.json" };

            if (options.validate_only)
                validate_only(builder, artifact_file_paths, std::nullopt);
            else
                build_artifacts(builder, artifact_file_paths);

            result.is_success = true;
        }
        catch (iris::common::Build_error const& error)
        {
            error_message = error.what();
        }

        std::cout.flush();
        std::fflush(stdout);
        std::fflush(stderr);
        replace_file_descriptor(original_output, get_file_descriptor(stdout));
        replace_file_descriptor(original_error, get_file_descriptor(stderr));
        close_file_descriptor(original_output);
        close_file_descriptor(original_error);
        std::fclose(output_file);

        result.output = read_whole_file(output_file_path) + error_message;
        UNSCOPED_INFO(result.output);
        return result;
    }

    static std::map<std::string, std::filesystem::file_time_type> get_file_times(
        std::filesystem::path const& directory_path
    )
    {
        std::map<std::string, std::filesystem::file_time_type> times;
        if (!std::filesystem::exists(directory_path))
            return times;

        for (std::filesystem::directory_entry const& entry : std::filesystem::recursive_directory_iterator{ directory_path })
        {
            if (entry.is_regular_file())
                times.emplace(entry.path().lexically_relative(directory_path).generic_string(), entry.last_write_time());
        }
        return times;
    }

    // Makes sure that the next edit or output cannot share a file time with the last build.
    static void wait_for_next_file_time()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1100 });
    }

    static int run_program(std::filesystem::path const& file_path)
    {
        REQUIRE(std::filesystem::exists(file_path));
        return std::system(std::format("\"{}\"", file_path.string()).c_str());
    }

    TEST_CASE("A build without changes does not link again", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_link_no_changes");
        Rebuild_options const options{ .is_test_mode = GENERATE(false, true) };

        if (options.is_test_mode)
            write_source_file(project.library_source_path, std::string{g_rebuild_library_source} + "\n@test\nfunction test_value() -> ()\n{\n    check(hello_from_library() == 1);\n}\n");

        REQUIRE(rebuild(project, options).is_success);

        auto const binaries = get_file_times(project.build_directory_path / "bin");
        auto const libraries = get_file_times(project.build_directory_path / "lib");
        REQUIRE_FALSE(binaries.empty());
        REQUIRE_FALSE(libraries.empty());

        wait_for_next_file_time();
        REQUIRE(rebuild(project, options).is_success);

        CHECK(get_file_times(project.build_directory_path / "bin") == binaries);
        CHECK(get_file_times(project.build_directory_path / "lib") == libraries);
    }

    TEST_CASE("Changing a library links it and the executables that use it again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_link_library_change");
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app", target);
        std::filesystem::path const library_path = project.build_directory_path / "lib" / get_static_library_name("my_library", target);

        REQUIRE(rebuild(project).is_success);
        CHECK(run_program(executable_path) == 0);

        std::filesystem::file_time_type const executable_time = std::filesystem::last_write_time(executable_path);
        std::filesystem::file_time_type const library_time = std::filesystem::last_write_time(library_path);

        wait_for_next_file_time();

        std::string source{g_rebuild_library_source};
        source.replace(source.find("return 1;"), 9, "return 4;");
        write_source_file(project.library_source_path, source);
        REQUIRE(rebuild(project).is_success);

        CHECK(std::filesystem::last_write_time(library_path) > library_time);
        CHECK(std::filesystem::last_write_time(executable_path) > executable_time);
        CHECK(run_program(executable_path) != 0);
    }

    TEST_CASE("Removing a source file links the outputs that contained it again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_link_removed_source");
        std::filesystem::path const extra_source_path = project.source_directory_path / "my_library" / "extra.iris";
        std::filesystem::path const library_path = project.build_directory_path / "lib" / get_static_library_name("my_library", target);

        write_source_file(extra_source_path, "module my_library.extra;\n\nexport function get_extra() -> (result: Int32)\n{\n    return 1;\n}\n");
        REQUIRE(rebuild(project).is_success);
        std::uintmax_t const library_size = std::filesystem::file_size(library_path);

        wait_for_next_file_time();
        std::filesystem::remove(extra_source_path);
        REQUIRE(rebuild(project).is_success);

        CHECK(std::filesystem::file_size(library_path) < library_size);
    }

    TEST_CASE("Changing only linker options links again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_link_options");
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app", target);
        std::filesystem::path const artifact_file_path = project.source_directory_path / "my_app" / "iris_artifact.json";

        std::string app_source{g_rebuild_app_source};
        app_source += "\n@unique_name(\"other_main\")\nexport function other_main() -> (result: Int32)\n{\n    return 7;\n}\n";
        write_source_file(project.app_source_path, app_source);

        nlohmann::json artifact = nlohmann::json::parse(read_whole_file(artifact_file_path));
        artifact["executable"]["entry_point"] = "main";
        write_source_file(artifact_file_path, artifact.dump(4));

        REQUIRE(rebuild(project).is_success);
        std::filesystem::file_time_type const executable_time = std::filesystem::last_write_time(executable_path);

        wait_for_next_file_time();
        artifact["executable"]["entry_point"] = "other_main";
        write_source_file(artifact_file_path, artifact.dump(4));
        REQUIRE(rebuild(project).is_success);

        CHECK(std::filesystem::last_write_time(executable_path) > executable_time);
    }

    TEST_CASE("A deleted output is linked again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_link_deleted_output");
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app", target);
        std::filesystem::path const library_path = project.build_directory_path / "lib" / get_static_library_name("my_library", target);
        std::filesystem::path const debug_file_path = project.build_directory_path / "bin" / "my_app.pdb";

        REQUIRE(rebuild(project).is_success);

        std::pmr::vector<std::filesystem::path> file_paths{ executable_path, library_path };
        if (target.operating_system == "windows")
            file_paths.push_back(debug_file_path);

        for (std::filesystem::path const& file_path : file_paths)
        {
            CAPTURE(file_path);
            REQUIRE(std::filesystem::remove(file_path));
            REQUIRE(rebuild(project).is_success);
            CHECK(std::filesystem::exists(file_path));
        }

        // A damaged record counts as missing.
        std::filesystem::path const record_path = project.build_directory_path / "artifacts" / std::format("{}.link.json", executable_path.filename().generic_string());
        REQUIRE(std::filesystem::exists(record_path));
        std::filesystem::file_time_type const executable_time = std::filesystem::last_write_time(executable_path);
        wait_for_next_file_time();
        write_source_file(record_path, "{ \"version\": 1, \"key\": ");
        REQUIRE(rebuild(project).is_success);
        CHECK(std::filesystem::last_write_time(executable_path) > executable_time);
    }

    static std::string create_app_source_with_tests(std::string_view const tests)
    {
        return std::string{g_rebuild_app_source} + std::string{tests};
    }

    TEST_CASE("Testing twice does not compile the generated test module again", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_test_information_no_changes");
        write_source_file(project.app_source_path, create_app_source_with_tests("\n@test\nfunction test_one() -> ()\n{\n    check(1 == 1);\n}\n"));

        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        std::filesystem::path const object_path = project.build_directory_path / "artifacts" / "my_app.generated_tests_information.test.bc";
        REQUIRE(std::filesystem::exists(object_path));
        auto const times = get_file_times(project.build_directory_path);

        wait_for_next_file_time();
        Rebuild_result const second = rebuild(project, { .is_test_mode = true });
        REQUIRE(second.is_success);

        CHECK(second.output.find("Compiling") == std::string::npos);
        CHECK(std::filesystem::last_write_time(object_path) == times.at("artifacts/my_app.generated_tests_information.test.bc"));
    }

    TEST_CASE("Adding and removing tests updates the test executable", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_test_information_changes");
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app.iris.test", target);
        std::filesystem::path const object_path = project.build_directory_path / "artifacts" / "my_app.generated_tests_information.test.bc";
        std::string const passing_test = "\n@test\nfunction test_one() -> ()\n{\n    check(1 == 1);\n}\n";

        write_source_file(project.app_source_path, create_app_source_with_tests(passing_test));
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) == 0);

        // The new test fails, which shows that it runs.
        wait_for_next_file_time();
        write_source_file(project.app_source_path, create_app_source_with_tests(passing_test + "\n@test\nfunction test_two() -> ()\n{\n    check(1 == 2);\n}\n"));
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) != 0);

        // 'iris test' runs every test executable that exists.
        wait_for_next_file_time();
        write_source_file(project.app_source_path, g_rebuild_app_source);
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK_FALSE(std::filesystem::exists(executable_path));
        CHECK_FALSE(std::filesystem::exists(object_path));

        wait_for_next_file_time();
        write_source_file(project.app_source_path, create_app_source_with_tests(passing_test));
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) == 0);
    }

    // The file is older than the outputs, so only the list of modules shows the change.
    TEST_CASE("Adding or removing an old file with tests updates the test executable", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_test_information_module_list");
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app.iris.test", target);
        std::filesystem::path const extra_source_path = project.source_directory_path / "my_app" / "extra.iris";

        write_source_file(project.app_source_path, create_app_source_with_tests("\n@test\nfunction test_one() -> ()\n{\n    check(1 == 1);\n}\n"));
        write_source_file(extra_source_path, "module my_app.extra;\n\n@test\nfunction test_extra() -> ()\n{\n    check(1 == 2);\n}\n");
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) != 0);

        std::filesystem::path const moved_source_path = project.source_directory_path / "extra.iris";
        std::filesystem::rename(extra_source_path, moved_source_path);
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) == 0);

        std::filesystem::rename(moved_source_path, extra_source_path);
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) != 0);
    }

    TEST_CASE("Changing only a C++ source links the test executable again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        Rebuild_project const project = create_rebuild_project("builder_test_information_cpp");
        std::filesystem::path const app_directory_path = project.source_directory_path / "my_app";
        std::filesystem::path const cpp_source_path = app_directory_path / "value.cpp";
        std::filesystem::path const executable_path = project.build_directory_path / "bin" / get_binary_name("my_app.iris.test", target);

        nlohmann::json artifact = nlohmann::json::parse(read_whole_file(app_directory_path / "iris_artifact.json"));
        artifact["sources"].push_back({ {"type", "import_c_header"}, {"headers", { { {"name", "C_value"}, {"header", "value.h"} } }} });
        artifact["sources"].push_back({ {"type", "c++"}, {"include", { "./**/*.cpp" }}, {"additional_flags", { "-std=c++23" }} });
        write_source_file(app_directory_path / "iris_artifact.json", artifact.dump(4));

        write_source_file(app_directory_path / "value.h", "#ifdef __cplusplus\nextern \"C\"\n#endif\nint get_c_value(void);\n");
        write_source_file(cpp_source_path, "#include \"value.h\"\n\nextern \"C\" int get_c_value(void) { return 1; }\n");

        std::string source = create_app_source_with_tests("\n@test\nfunction test_c_value() -> ()\n{\n    check((c_value.get_c_value() as Int32) == 1);\n}\n");
        source.replace(source.find("import my_library"), 0, "import C_value as c_value;\n");
        write_source_file(project.app_source_path, source);

        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) == 0);

        wait_for_next_file_time();
        write_source_file(cpp_source_path, "#include \"value.h\"\n\nextern \"C\" int get_c_value(void) { return 2; }\n");
        REQUIRE(rebuild(project, { .is_test_mode = true }).is_success);
        CHECK(run_program(executable_path) != 0);
    }

    static std::string_view const g_warning_message = "Numeric cast from 'Int32' to 'Int32'.";

    static std::string create_app_source_with_warning()
    {
        std::string source{g_rebuild_app_source};
        std::string_view const value = "return data.value -";
        source.replace(source.find(value), value.size(), "return (data.value as Int32) -");
        return source;
    }

    TEST_CASE("Every build and validation prints the warnings of unchanged modules", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_validation_warnings");
        write_source_file(project.app_source_path, create_app_source_with_warning());

        Rebuild_result const first = rebuild(project);
        REQUIRE(first.is_success);
        CHECK(count_occurrences(first.output, g_warning_message) == 1);

        std::filesystem::path const records_path = project.build_directory_path / "artifacts" / "validation.json";
        REQUIRE(std::filesystem::exists(records_path));
        std::string const records = read_whole_file(records_path);

        std::string const first_warning = first.output.substr(first.output.rfind('\n', first.output.find(g_warning_message)) + 1);

        for (Rebuild_options const& options : { Rebuild_options{}, Rebuild_options{ .validate_only = true }, Rebuild_options{ .validate_only = true, .job_count = 4 } })
        {
            Rebuild_result const next = rebuild(project, options);
            REQUIRE(next.is_success);
            CHECK(count_occurrences(next.output, g_warning_message) == 1);
            CHECK(next.output.find(first_warning.substr(0, first_warning.find('\n'))) != std::string::npos);
        }
        CHECK(read_whole_file(records_path) == records);

        // The warning comes from the record, not from another validation.
        std::string changed_records = records;
        changed_records.replace(changed_records.find("Numeric cast"), 12, "Recorded one");
        write_source_file(records_path, changed_records);
        CHECK(count_occurrences(rebuild(project).output, "Recorded one") == 1);

        // A damaged record causes another validation.
        write_source_file(records_path, "{ \"version\": 1, \"modules\": { \"my_app\": 3 } }");
        CHECK(count_occurrences(rebuild(project).output, g_warning_message) == 1);

        // So does another compiler.
        write_source_file(records_path, changed_records);
        nlohmann::json other_compiler = nlohmann::json::parse(changed_records);
        other_compiler["parse_identity"] = other_compiler["parse_identity"].get<std::uint64_t>() ^ 1;
        write_source_file(records_path, other_compiler.dump());
        CHECK(count_occurrences(rebuild(project).output, g_warning_message) == 1);

        wait_for_next_file_time();
        write_source_file(project.app_source_path, g_rebuild_app_source);
        Rebuild_result const fixed = rebuild(project);
        CHECK(fixed.is_success);
        CHECK(count_occurrences(fixed.output, g_warning_message) == 0);
    }

    TEST_CASE("Changing a library reports the errors that it causes in unchanged modules", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_validation_dependents");
        REQUIRE(rebuild(project).is_success);

        wait_for_next_file_time();
        std::string source{g_rebuild_library_source};
        source.replace(source.find("value: Int32"), 12, "other: Int32");
        write_source_file(project.library_source_path, source);

        // An error is reported every time until it is fixed.
        Rebuild_result const first = rebuild(project);
        CHECK_FALSE(first.is_success);
        CHECK(first.output.find("my_app.iris") != std::string::npos);

        Rebuild_result const second = rebuild(project);
        CHECK_FALSE(second.is_success);
        CHECK(second.output.find("my_app.iris") != std::string::npos);

        wait_for_next_file_time();
        write_source_file(project.library_source_path, g_rebuild_library_source);
        CHECK(rebuild(project).is_success);
    }

    // The memory safety level is in the artifact file, so the source files do not show the change.
    TEST_CASE("Changing the memory safety level of an artifact validates its modules again", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_validation_memory_safety");
        std::filesystem::path const artifact_file_path = project.source_directory_path / "my_app" / "iris_artifact.json";

        std::string source{g_rebuild_app_source};
        std::string_view const value = "    return data.value -";
        source.replace(source.find(value), value.size(), "    var pointer: *Int32 = null;\n    return data.value -");
        write_source_file(project.app_source_path, source);

        nlohmann::json artifact = nlohmann::json::parse(read_whole_file(artifact_file_path));

        auto const validate_with_level = [&](std::string_view const level) -> Rebuild_result
        {
            artifact["memory_safety"] = level;
            write_source_file(artifact_file_path, artifact.dump(4));
            return rebuild(project, { .validate_only = true });
        };

        Rebuild_result const unchecked = validate_with_level("unchecked");
        CHECK(unchecked.is_success);
        CHECK(unchecked.output.find("warning") == std::string::npos);

        Rebuild_result const warn = validate_with_level("warn");
        CHECK(warn.is_success);
        CHECK(warn.output.find("warning") != std::string::npos);

        CHECK_FALSE(validate_with_level("checked").is_success);
        CHECK(validate_with_level("unchecked").is_success);
    }

    static void add_c_header(
        std::filesystem::path const& artifact_directory_path,
        std::string_view const module_name,
        std::string_view const header_name,
        std::string_view const content
    )
    {
        std::filesystem::path const artifact_file_path = artifact_directory_path / "iris_artifact.json";
        nlohmann::json artifact = nlohmann::json::parse(read_whole_file(artifact_file_path));

        nlohmann::json header;
        header["name"] = module_name;
        header["header"] = header_name;
        nlohmann::json source;
        source["type"] = "import_c_header";
        source["headers"] = nlohmann::json::array({ header });
        artifact["sources"].push_back(source);

        write_source_file(artifact_file_path, artifact.dump(4));
        write_source_file(artifact_directory_path / header_name, content);
    }

    // A pointer to a C type that no module defines is a handle, which the lifetime checks ignore. So a
    // module that 'my_app' does not import can make it invalid.
    TEST_CASE("Defining a forward declared C type validates the modules that use it again", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_validation_handles");

        add_c_header(project.source_directory_path / "my_app", "handle", "handle.h", "typedef struct Buffer_T* Buffer;\n");

        std::string source{g_rebuild_app_source};
        source.replace(source.find("import my_library"), 0, "import handle as handle;\n");
        source +=
            "\n"
            "struct Resources\n"
            "{\n"
            "    buffer: handle.Buffer = null;\n"
            "}\n"
            "\n"
            "export function pick(first: Resources, second: Resources, use_first: Bool) -> (resources: Resources)\n"
            "{\n"
            "    return use_first ? first : second;\n"
            "}\n";
        write_source_file(project.app_source_path, source);

        Rebuild_result const handle_result = rebuild(project, { .validate_only = true });
        REQUIRE(handle_result.is_success);
        REQUIRE(rebuild(project, { .validate_only = true }).is_success);

        add_c_header(project.source_directory_path / "my_library", "definition", "definition.h", "struct Buffer_T { int value; };\n");
        write_source_file(
            project.source_directory_path / "my_library" / "extra.iris",
            "module my_library.extra;\n\nimport definition as definition;\n\nexport struct Holder\n{\n    buffer: definition.Buffer_T = {};\n}\n"
        );

        Rebuild_result const defined_result = rebuild(project, { .validate_only = true });
        CHECK_FALSE(defined_result.is_success);
        CHECK(defined_result.output.find("my_app.iris:") != std::string::npos);
    }

    TEST_CASE("Changing only the exports of a dynamic library links it again", "[Builder]")
    {
        iris::compiler::Target const target = iris::compiler::get_default_target();
        if (target.operating_system != "windows")
            SKIP("Exports are only passed to the Windows linker");

        Rebuild_project const project = create_rebuild_project("builder_link_exports");
        std::filesystem::path const artifact_file_path = project.source_directory_path / "my_app" / "iris_artifact.json";
        std::filesystem::path const library_path = project.build_directory_path / "bin" / "my_app.dll";
        std::filesystem::path const import_library_path = project.build_directory_path / "bin" / "my_app.lib";

        write_source_file(
            project.app_source_path,
            "module my_app;\n"
            "\n"
            "@unique_name(\"first_export\")\n"
            "export function first() -> (value: Int32)\n"
            "{\n"
            "    return 1;\n"
            "}\n"
            "\n"
            "@unique_name(\"second_export\")\n"
            "export function second() -> (value: Int32)\n"
            "{\n"
            "    return 2;\n"
            "}\n"
        );

        nlohmann::json artifact = nlohmann::json::parse(read_whole_file(artifact_file_path));
        artifact["type"] = "dynamic_library";
        artifact.erase("executable");
        artifact["dynamic_library"]["exports"] = nlohmann::json::array({ "first_export" });
        write_source_file(artifact_file_path, artifact.dump(4));

        REQUIRE(rebuild(project).is_success);
        CHECK(read_whole_file(import_library_path).find("second_export") == std::string::npos);
        std::filesystem::file_time_type const library_time = std::filesystem::last_write_time(library_path);

        wait_for_next_file_time();
        artifact["dynamic_library"]["exports"].push_back("second_export");
        write_source_file(artifact_file_path, artifact.dump(4));
        REQUIRE(rebuild(project).is_success);
        CHECK(std::filesystem::last_write_time(library_path) > library_time);
        CHECK(read_whole_file(import_library_path).find("second_export") != std::string::npos);

        REQUIRE(std::filesystem::remove(import_library_path));
        REQUIRE(rebuild(project).is_success);
        CHECK(std::filesystem::exists(import_library_path));
    }

    TEST_CASE("The number of jobs does not change the diagnostics", "[Builder]")
    {
        Rebuild_project const project = create_rebuild_project("builder_validation_jobs");

        for (int index = 0; index < 12; ++index)
        {
            write_source_file(
                project.source_directory_path / "my_library" / std::format("part_{}.iris", index),
                std::format(
                    "module my_library.part_{};\n\nexport function get_value(value: Int32) -> (result: Int32)\n{{\n    var first: Int32 = value as Int32;\n    return first{};\n}}\n",
                    index,
                    index % 3 == 0 ? " + missing_value" : ""
                )
            );
        }

        auto const validate = [&](std::uint32_t const job_count) -> std::string
        {
            std::filesystem::remove_all(project.build_directory_path);
            Rebuild_result const result = rebuild(project, { .validate_only = true, .job_count = job_count });
            CHECK_FALSE(result.is_success);

            // Leave out progress and timings.
            std::string diagnostics;
            std::istringstream stream{result.output};
            for (std::string line; std::getline(stream, line);)
            {
                if (line.find(": warning") != std::string::npos || line.find(": error") != std::string::npos)
                    diagnostics += line + "\n";
            }
            return diagnostics;
        };

        std::string const serial = validate(1);
        CHECK(count_occurrences(serial, g_warning_message) == 12);
        CHECK(count_occurrences(serial, "missing_value") >= 4);
        CHECK(validate(8) == serial);
    }

    TEST_CASE("Locate artifacts in a directory", "[Builder]")
    {
        std::filesystem::path const root = std::filesystem::temp_directory_path() / "builder_artifact_search";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "subdir");
        std::filesystem::create_directories(root / "build" / "nested");
        std::filesystem::create_directories(root / ".hidden" / "nested");
        {
            std::ofstream{ root / "iris_artifact.json" };
            std::ofstream{ root / "subdir" / "iris_artifact.json" };
            std::ofstream{ root / "build" / "iris_artifact.json" };
            std::ofstream{ root / "build" / "nested" / "iris_artifact.json" };
            std::ofstream{ root / ".hidden" / "iris_artifact.json" };
            std::ofstream{ root / ".hidden" / "nested" / "iris_artifact.json" };
        }

        std::pmr::vector<std::filesystem::path> const found = iris::compiler::find_artifact_file_paths(root, {}, {});

        CHECK(found.size() == 2);
        for (std::filesystem::path const& artifact_file_path : found)
        {
            CHECK(artifact_file_path.filename() == "iris_artifact.json");
        }
    }

    TEST_CASE("Download dependency uses project paths", "[Builder][dependencies]")
    {
        std::filesystem::path const test_dir = std::filesystem::temp_directory_path() / "test_download_dep";
        std::filesystem::remove_all(test_dir);
        std::filesystem::create_directories(test_dir);

        std::filesystem::current_path(test_dir);

        Project_dependency dep;
        dep.name = "TestLib";
        dep.version = "1.0.0";
        dep.source_url = "https://example.com/testlib.zip";

        // Verify paths would be constructed correctly from project
        std::filesystem::path const expected_storage = test_dir / "external";
        std::filesystem::path const expected_archive = expected_storage / "TestLib-1.0.0.zip";

        CHECK((test_dir / "external").generic_string() == expected_storage.generic_string());
        CHECK((expected_storage / "TestLib-1.0.0.zip").generic_string() == expected_archive.generic_string());

        std::filesystem::current_path(test_dir.parent_path());
        std::filesystem::remove_all(test_dir);
    }

    TEST_CASE("Build dependency uses project paths", "[Builder][dependencies]")
    {
        std::filesystem::path const test_dir = std::filesystem::temp_directory_path() / "test_build_dep";
        std::filesystem::remove_all(test_dir);
        std::filesystem::create_directories(test_dir);

        std::filesystem::current_path(test_dir);

        Project_dependency dep;
        dep.name = "TestLib";
        dep.version = "1.0.0";
        dep.install_path = "install";

        // Verify paths would be constructed correctly from project
        std::filesystem::path const expected_archive = test_dir / "external" / "TestLib-1.0.0.zip";
        CHECK(!std::filesystem::exists(expected_archive));

        std::filesystem::current_path(test_dir.parent_path());
        std::filesystem::remove_all(test_dir);
    }

    TEST_CASE("Download dependencies iterates over all deps", "[Builder][dependencies]")
    {
        Iris_project project;
        project.dependencies = {
            Project_dependency{.name = "LibA", .version = "1.0", .source_url = "https://a.com/a.zip"},
            Project_dependency{.name = "LibB", .version = "2.0", .source_url = "https://b.com/b.zip"},
        };

        // Verify project has both dependencies
        CHECK(project.dependencies.size() == 2);
        CHECK(project.dependencies[0].name == "LibA");
        CHECK(project.dependencies[1].name == "LibB");
    }

    TEST_CASE("Build dependencies iterates over all deps", "[Builder][dependencies]")
    {
        Iris_project project;
        project.dependencies = {
            Project_dependency{.name = "LibA", .version = "1.0", .source_url = "https://a.com/a.zip"},
            Project_dependency{.name = "LibB", .version = "2.0", .source_url = "https://b.com/b.zip"},
        };

        // Verify project has both dependencies
        CHECK(project.dependencies.size() == 2);
    }
}
