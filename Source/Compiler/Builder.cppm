export module iris.compiler.builder;

import std;

import iris.core;
import iris.core.declarations;
import iris.compiler.lambda_database;
import iris.compiler;
import iris.compiler.artifact;
import iris.compiler.project;
import iris.compiler.parallel;
import iris.compiler.profiler;
import iris.compiler.presets;
import iris.compiler.repository;
import iris.compiler.target;

namespace iris::compiler
{
    export struct Builder_options
    {
        bool output_llvm_ir = false;
        bool is_test_mode = false;
        bool track_compiler_binary_identity = true;
        Environment_variables environment_variables = {};
        // 0 means one job per hardware thread.
        std::uint32_t job_count = 1;
    };

    export struct Build_identity
    {
        std::uint64_t parse_identity = 0;
        std::uint64_t codegen_identity = 0;
        std::filesystem::file_time_type parse_floor = std::filesystem::file_time_type::min();
        std::filesystem::file_time_type codegen_floor = std::filesystem::file_time_type::min();
    };

    export struct Builder
    {
        iris::compiler::Target target;
        std::filesystem::path build_directory_path;
        std::pmr::vector<std::filesystem::path> header_search_paths;
        std::pmr::vector<iris::compiler::Repository> repositories;
        iris::compiler::Compilation_options compilation_options;
        Profiler profiler;
        bool use_profiler = true;
        bool output_module_json = false;
        bool output_llvm_ir = false;
        bool is_test_mode = false;
        Environment_variables environment_variables = {};
        std::optional<std::filesystem::path> dependencies_project_path;
        std::pmr::vector<Project_dependency> dependencies;
        bool track_compiler_binary_identity = true;
        Build_identity build_identity = {};
        std::uint32_t job_count = 1;
    };

    export Builder create_builder(
        iris::compiler::Target const& target,
        std::filesystem::path const& build_directory_path,
        std::span<std::filesystem::path const> header_search_paths,
        std::span<std::filesystem::path const> repository_paths,
        iris::compiler::Compilation_options const& compilation_options,
        Builder_options const& builder_options,
        std::pmr::polymorphic_allocator<> output_allocator
    );

    // Options for running build work with parallel_for: the builder's job count and profiler.
    export Parallel_options get_parallel_options(
        Builder& builder
    );

    export void build_artifact(
        Builder& builder,
        std::filesystem::path const& artifact_file_path
    );

    export void build_artifacts(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths
    );

    export struct Install_options
    {
        std::filesystem::path prefix;
        bool include_debug_files = false;
        bool clean = false;
        std::optional<std::filesystem::path> archive_path;
        // Windows Installer package built from the prefix, using the 'installer' section of the
        // one requested artifact that has one.
        std::optional<std::filesystem::path> msi_path;
    };

    // Builds the artifacts, then lays out an install in `prefix` like the build directory: the
    // executables and dynamic libraries of the artifacts and everything they depend on, their
    // external DLLs, and the copy entries that apply at install time.
    export void install_artifacts(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        Install_options const& options
    );

    export std::pmr::vector<Artifact> get_sorted_artifacts(
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Repository const> repositories,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<Artifact> get_sorted_artifacts(
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Repository const> repositories,
        bool const is_test_mode,
        Environment_variables const& environment_variables,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<std::filesystem::path> get_artifacts_source_files(
        std::span<Artifact const> const artifacts,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export struct Modules_and_declaration_database
    {
        std::pmr::vector<iris::Module> header_modules;
        std::pmr::vector<iris::Module const*> sorted_modules;
        Declaration_database declaration_database;
    };

    export Modules_and_declaration_database import_and_export_c_headers(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        std::span<iris::Module> const core_modules,
        bool const force_allow_errors,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // Skips the modules that passed in an earlier build and whose inputs did not change since, but
    // prints their warnings again.
    export void validate_modules_and_exit_if_needed(
        Builder& builder,
        std::span<iris::Module const> const core_modules,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export void validate_only(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::optional<std::string_view> const module_name
    );

    export bool compile_cpp_and_write_to_bitcode_files(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        LLVM_data& llvm_data,
        Compilation_options const& compilation_options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::Module> parse_source_files_and_cache(
        Builder& builder,
        std::span<std::filesystem::path const> const source_file_paths,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> create_module_name_to_file_path_map(
        Builder const& builder,
        std::span<iris::Module const* const> const header_modules,
        std::span<iris::Module const> const core_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    void compile_and_write_to_bitcode_files(
        Builder& builder,
        std::span<iris::Module const> const core_modules,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& module_name_to_file_path_map,
        std::span<iris::Module const* const> const all_sorted_modules,
        Declaration_database const& declaration_database,
        Lambda_database const& lambda_database,
        Compilation_options const& compilation_options,
        bool const is_test_mode
    );

    struct Test_artifact_modules
    {
        // The generated modules that need to be compiled.
        std::pmr::vector<iris::Module> modules;
        // Includes the artifacts whose generated module is up to date.
        std::pmr::vector<Artifact const*> artifacts_with_tests;
        // Written after the modules are compiled.
        std::pmr::vector<std::pair<std::filesystem::path, std::uint64_t>> records_to_write;
    };

    void write_test_information_records(
        Test_artifact_modules const& test_artifacts
    );

    Test_artifact_modules create_test_artifact_modules(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Artifact const> const artifacts,
        std::span<iris::Module const> const core_modules,
        Compilation_options const& compilation_options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    void link_artifacts(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        std::span<Artifact const* const> const artifacts_to_link,
        bool const debug,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    void copy_dlls(
        Builder const& builder,
        std::span<Artifact const> const artifacts,
        std::filesystem::path const& output_directory
    );

    bool is_file_newer_than(
        std::filesystem::path const& first,
        std::filesystem::path const& second
    );

    export void print_struct_layout(
        std::filesystem::path const input_file_path,
        std::string_view const struct_name,
        std::optional<std::string_view> const target_triple
    );

    export void write_compile_commands_json_to_file(
        Builder const& builder,
        std::filesystem::path const& artifact_file_path,
        iris::compiler::Compilation_options const& compilation_options,
        std::filesystem::path const output_file_path
    );

    std::pmr::vector<iris::compiler::Artifact const*> get_artifact_pointers(
        std::span<iris::compiler::Artifact const> const artifacts,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    void preprocess_and_compile_modules(
        Builder& builder,
        LLVM_data& llvm_data,
        std::span<iris::Module const* const> const header_modules,
        std::span<iris::Module const> const core_modules,
        Compilation_options const& compilation_options,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<std::filesystem::path> find_artifact_file_paths(
        std::filesystem::path const& path,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export void download_dependency(
        Iris_project const& project,
        Project_dependency const& dependency
    );

    export void download_dependencies(
        Iris_project const& project,
        std::optional<std::span<Project_dependency const>> const targets = std::nullopt
    );

    export void build_dependency(
        Iris_project const& project,
        Project_dependency const& dependency
    );

    export void build_dependencies(
        Iris_project const& project,
        std::optional<std::span<Project_dependency const>> const targets = std::nullopt
    );
}
