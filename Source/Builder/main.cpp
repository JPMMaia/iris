#include <argparse/argparse.hpp>

#include <signal.h>

import std;
import std.compat;

import iris.c_header_converter;
import iris.common;
import iris.common.filesystem_common;
import iris.compiler;
import iris.compiler.artifact;
import iris.compiler.builder;
import iris.compiler.project;
import iris.compiler.diagnostic;
import iris.compiler.expressions;
import iris.compiler.linker;
import iris.compiler.presets;
import iris.compiler.repository;
import iris.compiler.target;
import iris.core;
import iris.parser.parser;

struct Cli_error : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

std::pmr::vector<std::filesystem::path> convert_to_path(std::span<std::string const> const values)
{
    std::pmr::vector<std::filesystem::path> output;
    output.reserve(values.size());

    for (std::string const& value : values)
    {
        output.push_back(value);
    }

    return output;
}

std::pmr::vector<std::pmr::string> convert_to_vector(std::span<std::string const> const values)
{
    std::pmr::vector<std::pmr::string> output;
    output.reserve(values.size());

    for (std::string const& value : values)
    {
        output.push_back(std::pmr::string{value});
    }

    return output;
}

argparse::Argument& add_artifact_file_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--artifact-file")
        .help("Path to the artifact file")
        .default_value("iris_artifact.json");
}

argparse::Argument& add_build_directory_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--build-directory")
        .help("Directory where build artifacts will be written to")
        .default_value("build");
}

argparse::Argument& add_header_search_path_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--header-search-path")
        .help("Search directories for C header files.")
        .default_value<std::vector<std::string>>({})
        .append();
}

argparse::Argument& add_header_public_prefix_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--header-public-prefix")
        .help("Set public prefix for the imported C header file. Declarations that begin with the specified prefix will be made public, and the rest will be made private.")
        .default_value<std::vector<std::string>>({})
        .append();
}

argparse::Argument& add_header_remove_prefix_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--header-remove-prefix")
        .help("Set public prefix for the imported C header file. If a declaration name begins with specified prefix, the prefix will be removed from the name. The unique name stays unchaged.")
        .default_value<std::vector<std::string>>({})
        .append();
}

argparse::Argument& add_optional_pointers_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--optional-pointers")
        .help("Import pointer members of C structs and unions as 'Optional::<*T>' instead of the default plain '*T'. Members named in a raw_pointer_members= IRIS_META field stay '*T' even when this is set.")
        .flag();
}

argparse::Argument& add_module_search_path_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--module-search-path")
        .help("Search directories for module files.")
        .default_value<std::vector<std::string>>({})
        .append();
}

argparse::Argument& add_repository_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--repository")
        .help("Specify a repository")
        .default_value<std::vector<std::string>>({})
        .append();
}

argparse::Argument& add_no_debug_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--no-debug")
        .help("Do not add debug information")
        .flag();
}

argparse::Argument& add_optimize_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--optimize")
        .help("Optimize the generated code (LLVM O2, and -O2 for C and C++ sources)")
        .flag();
}

void add_target_cpu_arguments(argparse::ArgumentParser& command)
{
    command.add_argument("--target-cpu")
        .help("CPU to generate code for, using LLVM names such as x86-64-v3 or znver4. 'native' uses the CPU of this machine. Decides the native width of Simd types. Defaults to the presets' target_cpu.")
        .default_value("default");

    command.add_argument("--target-features")
        .help("Comma separated CPU features to enable or disable, such as +avx2,+fma. Defaults to the presets' target_features.")
        .default_value("");
}

struct Target_cpu_arguments
{
    std::optional<std::string> cpu;
    std::optional<std::string> features;
};

// The command line's --target-cpu and --target-features, else the presets' target_cpu and target_features.
Target_cpu_arguments get_target_cpu_arguments(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::string cpu = subprogram.get<std::string>("--target-cpu");
    std::string features = subprogram.get<std::string>("--target-features");

    Target_cpu_arguments output
    {
        .cpu = (!cpu.empty() && cpu != "default") ? std::optional<std::string>{std::move(cpu)} : std::nullopt,
        .features = !features.empty() ? std::optional<std::string>{std::move(features)} : std::nullopt,
    };

    if (presets.has_value())
    {
        if (!output.cpu.has_value() && presets->target_cpu.has_value() && !presets->target_cpu->empty())
            output.cpu = presets->target_cpu;
        if (!output.features.has_value() && presets->target_features.has_value() && !presets->target_features->empty())
            output.features = presets->target_features;
    }

    return output;
}

std::optional<bool> get_decimal_overflow_checks(argparse::ArgumentParser const& command)
{
    if (command.get<bool>("--no-decimal-overflow-checks"))
        return false;

    if (command.get<bool>("--decimal-overflow-checks"))
        return true;

    return std::nullopt;
}

argparse::Argument& add_output_llvm_ir_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--output-llvm-ir")
        .help("Output LLVM-IR to a file with .ll extension")
        .flag();
}

argparse::Argument& add_jobs_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("-j", "--jobs")
        .help("Number of parallel build jobs. 0 means one per hardware thread.")
        .default_value(0u)
        .scan<'u', unsigned int>();
}

std::uint32_t get_jobs_argument(argparse::ArgumentParser const& subprogram)
{
    return subprogram.get<unsigned int>("--jobs");
}

void add_function_contract_options_argument(argparse::ArgumentParser& command)
{
    command.add_argument("--function-contracts")
        .help("Specify function contracts behaviour. Possible values are 'disabled', and 'log_error_and_abort'.")
        .default_value("log_error_and_abort");
}

// The switches for the checks the generated code makes at runtime. Each one can be turned off on
// its own, and --no-runtime-checks turns them all off.
void add_runtime_check_arguments(argparse::ArgumentParser& command)
{
    command.add_argument("--no-bounds-checks")
        .help("Disable bounds checks")
        .flag();

    command.add_argument("--decimal-overflow-checks")
        .help("Enable decimal overflow checks (the default in debug builds)")
        .flag();

    command.add_argument("--no-decimal-overflow-checks")
        .help("Disable decimal overflow checks")
        .flag();

    add_function_contract_options_argument(command);

    command.add_argument("--no-optional-checks")
        .help("Disable the check that aborts when .value is read from an empty Optional")
        .flag();

    command.add_argument("--no-handle-checks")
        .help("Disable the generation check on pool handle access")
        .flag();

    command.add_argument("--no-runtime-checks")
        .help("Disable every runtime check: bounds, decimal overflow, function contracts, optional and handle checks. Overrides the other switches and the presets.")
        .flag();
}

iris::compiler::Contract_options get_function_contract_options_argument(argparse::ArgumentParser const& subprogram)
{
    std::string const value = subprogram.get<std::string>("--function-contracts");
    if (value == "disabled")
        return iris::compiler::Contract_options::Disabled;

    return iris::compiler::Contract_options::Log_error_and_abort;
}

static constexpr std::string_view g_default_build_directory = "build";
static constexpr std::string_view g_default_function_contracts = "log_error_and_abort";

std::optional<iris::compiler::Presets> get_local_presets()
{
    std::filesystem::path const presets_file_path = std::filesystem::current_path() / "iris_presets.json";
    return iris::compiler::try_get_presets(presets_file_path);
}

iris::compiler::Environment_variables get_effective_environment_variables(
    std::optional<iris::compiler::Presets> const& presets
)
{
    if (presets.has_value())
        return presets->environment_variables;

    return {};
}

std::pmr::vector<std::filesystem::path> deduplicate_paths(
    std::span<std::filesystem::path const> const paths
)
{
    std::pmr::vector<std::filesystem::path> merged_paths;
    std::pmr::set<std::pmr::string> seen_paths;

    auto append_unique = [&](std::span<std::filesystem::path const> const source)
    {
        for (std::filesystem::path const& path : source)
        {
            std::filesystem::path const normalized = path.lexically_normal();
            std::pmr::string key = std::pmr::string{ normalized.generic_string() };
            if (seen_paths.contains(key))
                continue;

            seen_paths.insert(std::move(key));
            merged_paths.push_back(normalized);
        }
    };

    append_unique(paths);

    return merged_paths;
}

std::pmr::vector<std::filesystem::path> merge_paths_with_dedup(
    std::span<std::filesystem::path const> const presets_paths,
    std::span<std::filesystem::path const> const command_paths
)
{
    std::pmr::vector<std::filesystem::path> merged_paths;
    std::pmr::set<std::pmr::string> seen_paths;

    auto append_unique = [&](std::span<std::filesystem::path const> const source)
    {
        for (std::filesystem::path const& path : source)
        {
            std::filesystem::path const normalized = path.lexically_normal();
            std::pmr::string key = std::pmr::string{ normalized.generic_string() };
            if (seen_paths.contains(key))
                continue;

            seen_paths.insert(std::move(key));
            merged_paths.push_back(normalized);
        }
    };

    append_unique(presets_paths);
    append_unique(command_paths);

    return merged_paths;
}

std::filesystem::path get_effective_build_directory_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::filesystem::path const build_directory = subprogram.get<std::string>("--build-directory");
    if (
        std::string_view{ build_directory.generic_string() } == g_default_build_directory &&
        presets.has_value() &&
        presets->build_directory_path.has_value()
    )
    {
        return presets->build_directory_path.value();
    }

    return build_directory;
}

// Installs build with different options than development builds, so unless a build directory is
// given they use their own next to the usual one and leave its cache alone.
std::filesystem::path get_effective_install_build_directory_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::filesystem::path const build_directory = get_effective_build_directory_argument(subprogram, presets);
    if (subprogram.is_used("--build-directory"))
        return build_directory;

    std::filesystem::path install_build_directory = build_directory.lexically_normal();
    if (!install_build_directory.has_filename())
        install_build_directory = install_build_directory.parent_path();
    install_build_directory += "-install";
    return install_build_directory;
}

std::pmr::vector<std::filesystem::path> get_effective_header_search_paths_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::pmr::vector<std::filesystem::path> const command_paths = convert_to_path(subprogram.get<std::vector<std::string>>("--header-search-path"));
    if (!presets.has_value())
        return command_paths;

    return merge_paths_with_dedup(presets->header_search_paths, command_paths);
}

std::pmr::vector<std::filesystem::path> get_effective_repository_paths_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::pmr::vector<std::filesystem::path> repository_paths = convert_to_path(subprogram.get<std::vector<std::string>>("--repository"));
    repository_paths.push_back(iris::common::get_standard_repository_file_path());

    if (presets.has_value())
        repository_paths.insert(repository_paths.end(), presets->repository_paths.begin(), presets->repository_paths.end());

    return deduplicate_paths(repository_paths);
}

iris::compiler::Contract_options get_effective_function_contract_options_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    std::string const command_value = subprogram.get<std::string>("--function-contracts");
    if (command_value != g_default_function_contracts)
        return get_function_contract_options_argument(subprogram);

    if (presets.has_value() && presets->function_contract_options.has_value())
        return presets->function_contract_options.value();

    return get_function_contract_options_argument(subprogram);
}

struct Runtime_check_arguments
{
    bool bounds_checks = true;
    // Unset means the build's default: on in debug builds.
    std::optional<bool> decimal_overflow_checks;
    iris::compiler::Contract_options contract_options = iris::compiler::Contract_options::Log_error_and_abort;
    bool optional_checks = true;
    bool handle_checks = true;
};

Runtime_check_arguments get_runtime_check_arguments(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    if (subprogram.get<bool>("--no-runtime-checks"))
    {
        return Runtime_check_arguments
        {
            .bounds_checks = false,
            .decimal_overflow_checks = false,
            .contract_options = iris::compiler::Contract_options::Disabled,
            .optional_checks = false,
            .handle_checks = false,
        };
    }

    return Runtime_check_arguments
    {
        .bounds_checks = !subprogram.get<bool>("--no-bounds-checks"),
        .decimal_overflow_checks = get_decimal_overflow_checks(subprogram),
        .contract_options = get_effective_function_contract_options_argument(subprogram, presets),
        .optional_checks = !subprogram.get<bool>("--no-optional-checks"),
        .handle_checks = !subprogram.get<bool>("--no-handle-checks"),
    };
}

bool get_effective_output_llvm_ir_argument(
    argparse::ArgumentParser const& subprogram,
    std::optional<iris::compiler::Presets> const& presets
)
{
    bool const command_value = subprogram.get<bool>("--output-llvm-ir");
    if (command_value)
        return true;

    if (presets.has_value() && presets->output_llvm_ir.has_value())
        return presets->output_llvm_ir.value();

    return false;
}

argparse::Argument& add_target_triple_argument(argparse::ArgumentParser& command)
{
    return command.add_argument("--target")
        .help("Target triple that identifies the platform.")
        .default_value("default");
}

std::optional<std::string_view> get_target_triple(argparse::ArgumentParser const& subprogram)
{
    std::string const target_triple = subprogram.get<std::string>("--target");
    return (!target_triple.empty() && target_triple != "default") ? std::optional<std::string_view>{target_triple} : std::nullopt;
}

void print_arguments(int const argc, char const* const* argv)
{
    for (int index = 0; index < argc; ++index)
    {
        std::fputc('"', stdout);
        std::fputs(argv[index], stdout);
        std::fputc('"', stdout);
        std::fputc(' ', stdout);
    }
    
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

iris::compiler::Compilation_options create_compilation_options(
    iris::compiler::Target const& target,
    bool const no_debug,
    bool const optimize,
    Runtime_check_arguments const& runtime_checks,
    Target_cpu_arguments const& target_cpu_arguments
)
{
    bool const output_debug_code_view = !no_debug && target.operating_system == "windows";

    iris::compiler::Compilation_options const compilation_options =
    {
        .target_triple = std::nullopt, // TODO
        .target_cpu = target_cpu_arguments.cpu,
        .target_features = target_cpu_arguments.features,
        .is_optimized = optimize,
        .debug = !no_debug,
        .output_debug_code_view = output_debug_code_view,
        .contract_options = runtime_checks.contract_options,
        .enable_bounds_checks = runtime_checks.bounds_checks,
        .enable_decimal_overflow_checks = runtime_checks.decimal_overflow_checks.value_or(!no_debug),
        .enable_optional_checks = runtime_checks.optional_checks,
        .enable_handle_checks = runtime_checks.handle_checks,
    };

    return compilation_options;
}

std::pmr::vector<std::filesystem::path> find_discovered_artifact_paths()
{
    return iris::compiler::find_artifact_file_paths(std::filesystem::current_path(), {}, {});
}

std::pmr::vector<std::filesystem::path> select_artifact_paths(
    std::optional<std::string> const& artifact_name,
    iris::compiler::Environment_variables const& environment_variables
)
{
    std::pmr::vector<std::filesystem::path> const discovered_paths = find_discovered_artifact_paths();
    if (discovered_paths.empty())
        throw Cli_error("Could not find any iris_artifact.json files in the current directory tree.");

    if (!artifact_name.has_value())
        return discovered_paths;

    std::pmr::vector<std::filesystem::path> selected_paths;
    std::pmr::vector<std::pmr::string> discovered_names;
    for (std::filesystem::path const& artifact_path : discovered_paths)
    {
        iris::compiler::Artifact const artifact = iris::compiler::get_artifact(artifact_path, environment_variables);
        discovered_names.push_back(std::pmr::string{artifact.name});
        if (std::string_view{artifact.name} == std::string_view{artifact_name.value()})
            selected_paths.push_back(artifact_path);
    }

    if (selected_paths.empty())
    {
        std::stringstream stream;
        stream << std::format("Could not find artifact named '{}'.", artifact_name.value()) << '\n';
        stream << "Available artifacts:" << '\n';
        for (std::pmr::string const& discovered_name : discovered_names)
            stream << std::format("- {}", discovered_name) << '\n';

        throw Cli_error(stream.str());
    }

    if (selected_paths.size() > 1)
    {
        std::stringstream stream;
        stream << std::format("Found more than one artifact named '{}':", artifact_name.value()) << '\n';
        for (std::filesystem::path const& selected_path : selected_paths)
            stream << std::format("- {}", selected_path.generic_string()) << '\n';

        throw Cli_error(stream.str());
    }

    return selected_paths;
}

std::filesystem::path get_artifact_output_path(
    iris::compiler::Artifact const& artifact,
    std::filesystem::path const& build_directory_path,
    iris::compiler::Target const& target
)
{
    if (!iris::compiler::contains_any_compilable_source(artifact))
        return {};

    if (artifact.type == iris::compiler::Artifact_type::Library)
    {
        std::filesystem::path output_path = build_directory_path / "lib" / artifact.name;
        output_path += (target.operating_system == "windows") ? ".lib" : ".a";
        return output_path;
    }

    if (artifact.type == iris::compiler::Artifact_type::Dynamic_library)
    {
        std::filesystem::path output_path = build_directory_path / "bin" / artifact.name;
        output_path += (target.operating_system == "windows") ? ".dll" : ".so";
        return output_path;
    }

    if (artifact.info.has_value() && std::holds_alternative<iris::compiler::Executable_info>(*artifact.info))
    {
        std::filesystem::path output_path = build_directory_path / "bin" / artifact.name;
        if (target.operating_system == "windows")
            output_path += ".exe";
        return output_path;
    }

    return {};
}

std::filesystem::path get_test_output_path(
    iris::compiler::Artifact const& artifact,
    std::filesystem::path const& build_directory_path,
    iris::compiler::Target const& target
)
{
    std::filesystem::path output_path = build_directory_path / "bin" / (artifact.name + ".iris.test");
    if (target.operating_system == "windows")
        output_path += ".exe";

    return output_path;
}

enum class Test_run_outcome
{
    Passed,
    Tests_failed,
    Run_incomplete,
    Crashed,
    Could_not_launch,
};

Test_run_outcome classify_test_exit_status(int const status)
{
    if (status == 0)
        return Test_run_outcome::Passed;

    if (status == 1)
        return Test_run_outcome::Tests_failed;

    if (status == 2)
        return Test_run_outcome::Run_incomplete;

#if defined(_WIN32)
    // reproc returns the raw GetExitCodeProcess value except for STATUS_CONTROL_C_EXIT, which it
    // remaps to 143. An interrupted run is incomplete rather than failed.
    if (status == 143)
        return Test_run_outcome::Run_incomplete;

    // Exception codes are severity 'error', facility 0: 0xC0000005, 0xC00000FD, 0xC0000409, ... The
    // upper bound matters, because reproc's own errors are negated Win32 codes (-2, -87, -258,
    // -10035) which are also negative; as unsigned they all sit well above 0xD0000000.
    unsigned int const unsigned_status = static_cast<unsigned int>(status);
    if (unsigned_status >= 0xC0000000u && unsigned_status < 0xD0000000u)
        return Test_run_outcome::Crashed;
#else
    if (status > 128 && status <= 128 + 64)
        return Test_run_outcome::Crashed;
#endif

    if (status < 0)
        return Test_run_outcome::Could_not_launch;

    return Test_run_outcome::Tests_failed;
}

struct Test_run_summary
{
    int failed_count = 0;
    int incomplete_count = 0;
};

Test_run_summary run_test_executables(
    std::span<std::filesystem::path const> const artifact_paths,
    std::filesystem::path const& build_directory_path,
    iris::compiler::Target const& target,
    iris::compiler::Environment_variables const& environment_variables,
    std::string_view const forwarded_arguments
)
{
    std::pmr::set<std::pmr::string> seen_artifact_names;
    Test_run_summary summary;
    int executed_count = 0;

    for (std::filesystem::path const& artifact_path : artifact_paths)
    {
        iris::compiler::Artifact const artifact = iris::compiler::get_artifact(artifact_path, environment_variables);

        if (seen_artifact_names.contains(artifact.name))
            continue;

        seen_artifact_names.insert(artifact.name);

        std::filesystem::path const test_output_path = get_test_output_path(artifact, build_directory_path, target);
        if (!std::filesystem::exists(test_output_path))
            continue;

        ++executed_count;

        std::filesystem::path const absolute_test_path = std::filesystem::absolute(test_output_path);
        std::string const command = std::format("\"{}\"{}", absolute_test_path.generic_string(), forwarded_arguments);
        std::printf("Running tests '%s'\n", absolute_test_path.generic_string().c_str());
        std::fflush(stdout);

        int const status = iris::common::execute_command(std::filesystem::current_path(), command);

        switch (classify_test_exit_status(status))
        {
        case Test_run_outcome::Passed:
            break;

        case Test_run_outcome::Tests_failed:
            ++summary.failed_count;
            break;

        case Test_run_outcome::Run_incomplete:
            ++summary.incomplete_count;
            break;

        case Test_run_outcome::Crashed:
            std::fflush(stdout);
            std::cerr << std::format(
                "Test executable '{}' crashed (exit status 0x{:08X}) - the run is incomplete, so an unknown number of tests did not execute.\n",
                absolute_test_path.generic_string(),
                static_cast<unsigned int>(status)
            );
            ++summary.incomplete_count;
            break;

        case Test_run_outcome::Could_not_launch:
            std::fflush(stdout);
            std::cerr << std::format(
                "Could not launch test executable '{}' (error {}).\n",
                absolute_test_path.generic_string(),
                status
            );
            ++summary.incomplete_count;
            break;
        }
    }

    if (executed_count == 0)
    {
        std::puts("No test executables were generated for the selected artifacts.");
    }

    return summary;
}

static void report_compile_error(iris::compiler::Compile_error const& error)
{
    std::pmr::polymorphic_allocator<> allocator{};

    iris::compiler::Diagnostic const diagnostic = iris::compiler::create_error_diagnostic(
        error.file_path,
        error.source_position.has_value() ?
            std::optional<iris::Source_range>{ iris::Source_range{ .start = *error.source_position, .end = *error.source_position } } :
            std::nullopt,
        error.what()
    );

    std::pmr::string const text = iris::compiler::diagnostic_to_string(diagnostic, allocator, allocator);

    std::fflush(stdout);
    std::fprintf(stderr, "%s\n", text.c_str());

    std::pmr::string const context = iris::compiler::format_compilation_context(allocator);
    if (!context.empty())
        std::fprintf(stderr, "%s", context.c_str());

    if (!error.source_position.has_value())
    {
        std::fprintf(
            stderr,
            "  reported without a source position, from %s:%u in %s\n",
            error.throw_site.file_name(),
            error.throw_site.line(),
            error.throw_site.function_name()
        );
    }

    std::fflush(stderr);
}

static void report_internal_compiler_error(std::string_view const message)
{
    std::pmr::polymorphic_allocator<> allocator{};

    std::fflush(stdout);
    std::fprintf(stderr, "internal compiler error: %.*s\n", static_cast<int>(message.size()), message.data());

    std::pmr::string const context = iris::compiler::format_compilation_context(allocator);
    if (!context.empty())
        std::fprintf(stderr, "%s", context.c_str());

    std::fprintf(stderr, "This is a bug in the iris compiler. Please report it.\n");
    std::fflush(stderr);

    iris::common::print_stacktrace();
}

static int run_subcommand(argparse::ArgumentParser& program, int const argc, char const* const* argv)
{
    if (program.is_subcommand_used("build"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("build");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const build_directory_path = get_effective_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const repository_paths = get_effective_repository_paths_argument(subprogram, presets);
        bool const no_debug = subprogram.get<bool>("--no-debug");
        bool const optimize = subprogram.get<bool>("--optimize");
        Target_cpu_arguments const target_cpu_arguments = get_target_cpu_arguments(subprogram, presets);
        Runtime_check_arguments const runtime_checks = get_runtime_check_arguments(subprogram, presets);

        iris::compiler::Target const target = iris::compiler::get_default_target();
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, no_debug, optimize, runtime_checks, target_cpu_arguments);

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = get_effective_output_llvm_ir_argument(subprogram, presets),
            .environment_variables = environment_variables,
            .job_count = get_jobs_argument(subprogram),
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        std::optional<std::string> const artifact_name = subprogram.present<std::string>("artifact_name");
        std::pmr::vector<std::filesystem::path> const artifact_paths = select_artifact_paths(artifact_name, environment_variables);
        iris::compiler::build_artifacts(builder, artifact_paths);
    }
    else if (program.is_subcommand_used("install"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("install");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const build_directory_path = get_effective_install_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const repository_paths = get_effective_repository_paths_argument(subprogram, presets);
        bool const debug = subprogram.get<bool>("--debug");
        bool const optimize = subprogram.get<bool>("--optimize");
        Target_cpu_arguments const target_cpu_arguments = get_target_cpu_arguments(subprogram, presets);
        Runtime_check_arguments const runtime_checks = get_runtime_check_arguments(subprogram, presets);

        iris::compiler::Target const target = iris::compiler::get_default_target();
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, !debug, optimize, runtime_checks, target_cpu_arguments);

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = false,
            .environment_variables = environment_variables,
            .job_count = get_jobs_argument(subprogram),
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        std::pmr::vector<std::filesystem::path> artifact_paths;
        for (std::string const& artifact_name : subprogram.get<std::vector<std::string>>("artifact_names"))
        {
            std::pmr::vector<std::filesystem::path> const selected = select_artifact_paths(artifact_name, environment_variables);
            artifact_paths.insert(artifact_paths.end(), selected.begin(), selected.end());
        }

        std::optional<std::string> const archive = subprogram.present<std::string>("--archive");
        std::optional<std::string> const msi = subprogram.present<std::string>("--msi");

        iris::compiler::Install_options const install_options
        {
            .prefix = std::filesystem::absolute(subprogram.get<std::string>("--prefix")),
            .include_debug_files = debug,
            .clean = subprogram.get<bool>("--clean"),
            .archive_path = archive.has_value() ? std::optional<std::filesystem::path>{ std::filesystem::absolute(archive.value()) } : std::nullopt,
            .msi_path = msi.has_value() ? std::optional<std::filesystem::path>{ std::filesystem::absolute(msi.value()) } : std::nullopt,
        };

        iris::compiler::install_artifacts(builder, artifact_paths, install_options);
    }
    else if (program.is_subcommand_used("build-tests"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("build-tests");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const build_directory_path = get_effective_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> repository_paths = get_effective_repository_paths_argument(subprogram, presets);
        bool const no_debug = subprogram.get<bool>("--no-debug");
        bool const optimize = subprogram.get<bool>("--optimize");
        Target_cpu_arguments const target_cpu_arguments = get_target_cpu_arguments(subprogram, presets);
        Runtime_check_arguments const runtime_checks = get_runtime_check_arguments(subprogram, presets);

        iris::compiler::Target const target = iris::compiler::get_default_target();
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, no_debug, optimize, runtime_checks, target_cpu_arguments);

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = get_effective_output_llvm_ir_argument(subprogram, presets),
            .is_test_mode = true,
            .environment_variables = environment_variables,
            .job_count = get_jobs_argument(subprogram),
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        std::optional<std::string> const artifact_name = subprogram.present<std::string>("artifact_name");
        std::pmr::vector<std::filesystem::path> const artifact_paths = select_artifact_paths(artifact_name, environment_variables);
        iris::compiler::build_artifacts(builder, artifact_paths);
    }
    else if (program.is_subcommand_used("test"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("test");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const build_directory_path = get_effective_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> repository_paths = get_effective_repository_paths_argument(subprogram, presets);
        bool const no_debug = subprogram.get<bool>("--no-debug");
        bool const optimize = subprogram.get<bool>("--optimize");
        Target_cpu_arguments const target_cpu_arguments = get_target_cpu_arguments(subprogram, presets);
        Runtime_check_arguments const runtime_checks = get_runtime_check_arguments(subprogram, presets);

        iris::compiler::Target const target = iris::compiler::get_default_target();
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, no_debug, optimize, runtime_checks, target_cpu_arguments);

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = get_effective_output_llvm_ir_argument(subprogram, presets),
            .is_test_mode = true,
            .environment_variables = environment_variables,
            .job_count = get_jobs_argument(subprogram),
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        std::optional<std::string> const artifact_name = subprogram.present<std::string>("artifact_name");
        std::pmr::vector<std::filesystem::path> const artifact_paths = select_artifact_paths(artifact_name, environment_variables);
        iris::compiler::build_artifacts(builder, artifact_paths);

        std::string forwarded_arguments;
        if (subprogram.get<bool>("--list-tests"))
            forwarded_arguments += " --list-tests";
        if (subprogram.get<bool>("--stop-on-crash"))
            forwarded_arguments += " --stop-on-crash";
        for (std::string const& test_name : subprogram.get<std::vector<std::string>>("--test-name"))
            forwarded_arguments += std::format(" \"--test-name={}\"", test_name);

        Test_run_summary const summary = run_test_executables(artifact_paths, build_directory_path, target, environment_variables, forwarded_arguments);

        if (summary.incomplete_count != 0)
        {
            std::cerr << std::format("{} test executable(s) did not run to completion. Test results are incomplete.\n", summary.incomplete_count);
            return 1;
        }

        if (subprogram.get<bool>("--list-tests"))
            return 0;

        if (summary.failed_count != 0)
        {
            std::cerr << std::format("{} test executable(s) reported failing tests.\n", summary.failed_count);
            return 1;
        }
    }
    else if (program.is_subcommand_used("list"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("list");

        std::filesystem::path const build_directory_path = subprogram.get<std::string>("--build-directory");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);
        std::pmr::vector<std::filesystem::path> const artifact_paths = find_discovered_artifact_paths();
        if (artifact_paths.empty())
        {
            std::puts("No artifacts found.");
            return 0;
        }

        iris::compiler::Target const target = iris::compiler::get_default_target();

        for (std::filesystem::path const& artifact_path : artifact_paths)
        {
            iris::compiler::Artifact const artifact = iris::compiler::get_artifact(artifact_path, environment_variables);
            std::filesystem::path const output_path = get_artifact_output_path(artifact, build_directory_path, target);

            std::printf("%s -> %s\n", artifact.name.c_str(), output_path.empty() ? "<no build output>" : output_path.generic_string().c_str());
        }
    }
    else if (program.is_subcommand_used("import-c-header"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("import-c-header");

        std::string const module_name = subprogram.get<std::string>("module_name");
        std::filesystem::path const input_file_path = subprogram.get<std::string>("header");
        std::filesystem::path const output_file_path = subprogram.get<std::string>("output");
        std::optional<std::string_view> const target_triple = get_target_triple(subprogram);
        std::pmr::vector<std::filesystem::path> const header_search_paths = convert_to_path(subprogram.get<std::vector<std::string>>("--header-search-path"));
        std::pmr::vector<std::pmr::string> const public_prefixes = convert_to_vector(subprogram.get<std::vector<std::string>>("--header-public-prefix"));
        std::pmr::vector<std::pmr::string> const remove_prefixes = convert_to_vector(subprogram.get<std::vector<std::string>>("--header-remove-prefix"));

        bool const optional_pointers = subprogram.get<bool>("--optional-pointers");

        iris::c::Options const options
        {
            .target_triple = target_triple,
            .include_directories = header_search_paths,
            .public_prefixes = public_prefixes,
            .remove_prefixes = remove_prefixes,
            .wrap_pointers_as_optional = optional_pointers,
        };

        std::optional<iris::Module> const header_module = iris::c::import_header_and_write_to_file(module_name, input_file_path, output_file_path, options);
        if (!header_module.has_value())
            return -1;
    }
    else if (program.is_subcommand_used("print-struct-layout"))
    {
        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("print-struct-layout");

        std::filesystem::path const input_file_path = subprogram.get<std::string>("file");
        std::string const struct_name = subprogram.get<std::string>("struct_name");
        std::optional<std::string_view> const target_triple = get_target_triple(subprogram);

        iris::compiler::print_struct_layout(
            input_file_path,
            struct_name,
            target_triple
        );
    }
    else if (program.is_subcommand_used("generate-compile-commands"))
    {
        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("generate-compile-commands");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const artifact_file_path = subprogram.get<std::string>("--artifact-file");
        std::filesystem::path const output_file_path = subprogram.get<std::string>("--output-file");
        std::filesystem::path const build_directory_path = get_effective_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const repository_paths = get_effective_repository_paths_argument(subprogram, presets);

        iris::compiler::Target const target = iris::compiler::get_default_target();
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, false, false, Runtime_check_arguments{}, Target_cpu_arguments{});

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = false,
            .environment_variables = environment_variables,
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        iris::compiler::write_compile_commands_json_to_file(
            builder,
            artifact_file_path,
            compilation_options,
            output_file_path
        );
    }
    else if (program.is_subcommand_used("download-dependencies"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("download-dependencies");
        std::filesystem::path const project_path = subprogram.get<std::string>("--project");

        iris::compiler::Iris_project const project = iris::compiler::get_iris_project(project_path);

        std::vector<std::string> const targets = subprogram.get<std::vector<std::string>>("--target");
        if (!targets.empty())
        {
            std::vector<iris::compiler::Project_dependency> filtered_deps;
            for (std::string_view const target_name : targets)
            {
                auto const it = std::find_if(project.dependencies.begin(), project.dependencies.end(),
                    [&target_name](iris::compiler::Project_dependency const& dep) { return dep.name == target_name; });
                if (it != project.dependencies.end())
                    filtered_deps.push_back(*it);
            }
            iris::compiler::download_dependencies(project, std::span<iris::compiler::Project_dependency const>{filtered_deps});
        }
        else
        {
            iris::compiler::download_dependencies(project);
        }
    }
    else if (program.is_subcommand_used("build-dependencies"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("build-dependencies");
        std::filesystem::path const project_path = subprogram.get<std::string>("--project");

        iris::compiler::Iris_project const project = iris::compiler::get_iris_project(project_path);

        std::vector<std::string> const targets = subprogram.get<std::vector<std::string>>("--target");
        if (!targets.empty())
        {
            std::vector<iris::compiler::Project_dependency> filtered_deps;
            for (std::string_view const target_name : targets)
            {
                auto const it = std::find_if(project.dependencies.begin(), project.dependencies.end(),
                    [&target_name](iris::compiler::Project_dependency const& dep) { return dep.name == target_name; });
                if (it != project.dependencies.end())
                    filtered_deps.push_back(*it);
            }
            iris::compiler::build_dependencies(project, std::span<iris::compiler::Project_dependency const>{filtered_deps});
        }
        else
        {
            iris::compiler::build_dependencies(project);
        }
    }
    else if (program.is_subcommand_used("check"))
    {
        print_arguments(argc, argv);

        argparse::ArgumentParser const& subprogram = program.at<argparse::ArgumentParser>("check");
        std::optional<iris::compiler::Presets> const presets = get_local_presets();
        iris::compiler::Environment_variables const environment_variables = get_effective_environment_variables(presets);

        std::filesystem::path const build_directory_path = get_effective_build_directory_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const header_search_paths = get_effective_header_search_paths_argument(subprogram, presets);
        std::pmr::vector<std::filesystem::path> const repository_paths = get_effective_repository_paths_argument(subprogram, presets);
        std::optional<std::string> const module_name = subprogram.present<std::string>("module");

        iris::compiler::Target const target = iris::compiler::get_default_target();
        // Validation-only mode does not compile, so compilation options are irrelevant here.
        iris::compiler::Compilation_options const compilation_options = create_compilation_options(target, true, false, Runtime_check_arguments{}, Target_cpu_arguments{});

        iris::compiler::Builder_options const builder_options =
        {
            .output_llvm_ir = true,
            .environment_variables = environment_variables,
            .job_count = get_jobs_argument(subprogram),
        };

        iris::compiler::Builder builder = iris::compiler::create_builder(
            target,
            build_directory_path,
            header_search_paths,
            repository_paths,
            compilation_options,
            builder_options,
            {}
        );

        std::optional<std::string> const artifact_name = subprogram.present<std::string>("artifact_name");
        std::pmr::vector<std::filesystem::path> const artifact_paths = select_artifact_paths(artifact_name, environment_variables);
        iris::compiler::validate_only(builder, artifact_paths, module_name);
    }

    return 0;
}

int main(int const argc, char const* const* argv)
{
    iris::common::install_abort_handlers();

    // Without this, output buffered in stdout is lost on an abort and a crash reads as silence.
    // _IOLBF is not honoured by the Windows CRT and its assertion rejects a zero size, so the
    // portable way to get the same guarantee is to not buffer at all.
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    argparse::ArgumentParser program("iris");

    // iris build [artifact_name] [--build-directory=<build_directory>] [--header-search-path=<header_search_path>]... [--repository=<repository_path>]...
    argparse::ArgumentParser build_command("build");
    build_command.add_description("Build one or more artifacts. If no artifact name is provided all artifacts are discovered recursively.");
    build_command.add_argument("artifact_name")
        .help("Optional artifact name")
        .nargs(argparse::nargs_pattern::optional);
    add_build_directory_argument(build_command);
    add_header_search_path_argument(build_command);
    add_repository_argument(build_command);
    add_no_debug_argument(build_command);
    add_runtime_check_arguments(build_command);
    add_optimize_argument(build_command);
    add_target_cpu_arguments(build_command);
    add_output_llvm_ir_argument(build_command);
    add_jobs_argument(build_command);
    program.add_subparser(build_command);

    // iris check [artifact_name] [--module=<module_name>] [--build-directory=<build_directory>] [--header-search-path=<header_search_path>]... [--repository=<repository_path>]... [-j/--jobs=<job_count>]
    argparse::ArgumentParser check_command("check");
    check_command.add_description("Validate memory-safety and other validation issues in artifacts without compiling.");
    check_command.add_argument("artifact_name")
        .help("Optional artifact name")
        .nargs(argparse::nargs_pattern::optional);
    check_command.add_argument("--module")
        .help("Optional module name to limit validation to a single module")
        .nargs(argparse::nargs_pattern::optional);
    add_build_directory_argument(check_command);
    add_header_search_path_argument(check_command);
    add_repository_argument(check_command);
    add_jobs_argument(check_command);
    program.add_subparser(check_command);
    
    // iris build-tests [artifact_name] [--build-directory=<build_directory>] [--header-search-path=<header-search-path>]... [--repository=<repository_path>]...
    argparse::ArgumentParser build_tests_command("build-tests");
    build_tests_command.add_description("Build one or more artifacts in test mode. If no artifact name is provided all artifacts are discovered recursively.");
    build_tests_command.add_argument("artifact_name")
        .help("Optional artifact name")
        .nargs(argparse::nargs_pattern::optional);
    add_build_directory_argument(build_tests_command);
    add_header_search_path_argument(build_tests_command);
    add_repository_argument(build_tests_command);
    add_no_debug_argument(build_tests_command);
    add_runtime_check_arguments(build_tests_command);
    add_optimize_argument(build_tests_command);
    add_target_cpu_arguments(build_tests_command);
    add_output_llvm_ir_argument(build_tests_command);
    add_jobs_argument(build_tests_command);
    program.add_subparser(build_tests_command);

    // iris test [artifact_name] [--build-directory=<build_directory>] [--header-search-path=<header-search-path>]... [--repository=<repository_path>]...
    argparse::ArgumentParser test_command("test");
    test_command.add_description("Build tests and execute test binaries. If no artifact name is provided all artifacts are discovered recursively.");
    test_command.add_argument("artifact_name")
        .help("Optional artifact name")
        .nargs(argparse::nargs_pattern::optional);
    add_build_directory_argument(test_command);
    add_header_search_path_argument(test_command);
    add_repository_argument(test_command);
    add_no_debug_argument(test_command);
    add_runtime_check_arguments(test_command);
    add_optimize_argument(test_command);
    add_target_cpu_arguments(test_command);
    add_output_llvm_ir_argument(test_command);
    add_jobs_argument(test_command);
    test_command.add_argument("--test-name")
        .help("Run only the test with this name (repeatable). Names are '<module>.<test>'.")
        .default_value<std::vector<std::string>>({})
        .append();
    test_command.add_argument("--list-tests")
        .help("List the tests each test executable contains instead of running them")
        .flag();
    test_command.add_argument("--stop-on-crash")
        .help("Stop a test executable's run when a test crashes instead of continuing with the next one")
        .flag();
    program.add_subparser(test_command);

    // iris install <artifact_name>... --prefix=<directory> [--archive=<file>] [--msi=<file>] [--clean] [--debug]
    argparse::ArgumentParser install_command("install");
    install_command.add_description("Build artifacts and install them, everything they depend on and their install-time copy entries into a prefix laid out like the build directory.");
    install_command.add_argument("artifact_names")
        .help("Artifacts to install")
        .nargs(argparse::nargs_pattern::at_least_one);
    install_command.add_argument("--prefix")
        .help("Directory to install into")
        .required();
    install_command.add_argument("--archive")
        .help("Also pack the installed directory into this .zip or .7z file");
    install_command.add_argument("--msi")
        .help("Also build a Windows Installer package (.msi) from the installed directory, using the 'installer' section of the artifact being installed");
    install_command.add_argument("--clean")
        .help("Delete the prefix before installing so files from earlier installs do not linger")
        .flag();
    install_command.add_argument("--debug")
        .help("Build with debug information and install the debug files")
        .flag();
    add_build_directory_argument(install_command);
    add_header_search_path_argument(install_command);
    add_repository_argument(install_command);
    add_runtime_check_arguments(install_command);
    add_optimize_argument(install_command);
    add_target_cpu_arguments(install_command);
    add_jobs_argument(install_command);
    program.add_subparser(install_command);

    // iris list [--build-directory=<build_directory>]
    argparse::ArgumentParser list_command("list");
    list_command.add_description("List all discovered artifacts and the output path where each will be built.");
    add_build_directory_argument(list_command);
    program.add_subparser(list_command);

    // iris import-c-header <module_name> <header> <output>
    argparse::ArgumentParser import_c_header_command("import-c-header");
    import_c_header_command.add_description("Parse a C header file, convert it into an iris module and write the result to a file.");
    import_c_header_command.add_argument("module_name")
        .help("Module name of the output iris module");
    import_c_header_command.add_argument("header")
        .help("C Header file path to import");
    import_c_header_command.add_argument("output")
        .help("Write iris module to this location");
    add_target_triple_argument(import_c_header_command);
    add_header_search_path_argument(import_c_header_command);
    add_header_public_prefix_argument(import_c_header_command);
    add_header_remove_prefix_argument(import_c_header_command);
    add_optional_pointers_argument(import_c_header_command);
    program.add_subparser(import_c_header_command);

    // iris print-struct-layout <file> <struct_name> [--target=<target_triple>]
    argparse::ArgumentParser print_struct_layout_command("print-struct-layout");
    print_struct_layout_command.add_description("Print a JSON describing the layout of the specified struct.");
    print_struct_layout_command.add_argument("file")
        .help("Path to the core module file that contains the struct");
    print_struct_layout_command.add_argument("struct_name")
        .help("Name of the struct");
    add_target_triple_argument(print_struct_layout_command);
    program.add_subparser(print_struct_layout_command);

    // iris generate-compile-commands [--artifact-file=<artifact_file>] [--output-file=<output_file>] [--build-directory=<build_directory>] [--header-search-path=<header_search_path>]... [--repository=<repository_path>]...
    argparse::ArgumentParser generate_compile_commands_command("generate-compile-commands");
    generate_compile_commands_command.add_description("Generate compile_commands.json for C++ files.");
    add_artifact_file_argument(generate_compile_commands_command);
    generate_compile_commands_command.add_argument("--output-file")
        .help("Path to the compile_commands.json file")
        .default_value("build/compile_commands.json");
    add_build_directory_argument(generate_compile_commands_command);
    add_header_search_path_argument(generate_compile_commands_command);
    add_repository_argument(generate_compile_commands_command);
    add_target_triple_argument(generate_compile_commands_command);
    program.add_subparser(generate_compile_commands_command);

    // iris download-dependencies [--project=<project_file>] [--target=<dep_name>]
    argparse::ArgumentParser download_deps_command("download-dependencies");
    download_deps_command.add_description("Download dependency source archives.");
    download_deps_command.add_argument("--project")
        .help("Path to iris_project.json")
        .default_value("iris_project.json");
    download_deps_command.add_argument("--target")
        .help("Download only this dependency (repeatable)")
        .default_value<std::vector<std::string>>({})
        .append();
    program.add_subparser(download_deps_command);

    // iris build-dependencies [--project=<project_file>] [--target=<dep_name>]
    argparse::ArgumentParser build_deps_command("build-dependencies");
    build_deps_command.add_description("Build dependencies.");
    build_deps_command.add_argument("--project")
        .help("Path to iris_project.json")
        .default_value("iris_project.json");
    build_deps_command.add_argument("--target")
        .help("Build only this dependency (repeatable)")
        .default_value<std::vector<std::string>>({})
        .append();
    program.add_subparser(build_deps_command);

    try
    {
        program.parse_args(argc, argv);
    }
    catch (std::exception const& error)
    {
        std::cerr << error.what() << std::endl;
        std::cerr << program;
        std::exit(1);
    }

    try
    {
        return run_subcommand(program, argc, argv);
    }
    catch (iris::common::Build_error const& error)
    {
        // Matches what print_message_and_exit prints and returns when it is not inside a build task.
        std::fflush(stdout);
        std::fprintf(stderr, "%s\n", error.what());
        std::fflush(stderr);
        return -1;
    }
    catch (Cli_error const& error)
    {
        std::fflush(stdout);
        std::fprintf(stderr, "error: %s\n", error.what());
        std::fflush(stderr);
        return 1;
    }
    catch (iris::compiler::Compile_error const& error)
    {
        report_compile_error(error);
        return 1;
    }
    catch (std::exception const& error)
    {
        report_internal_compiler_error(error.what());
        return 1;
    }
    catch (...)
    {
        report_internal_compiler_error("unknown exception type");
        return 1;
    }
}
