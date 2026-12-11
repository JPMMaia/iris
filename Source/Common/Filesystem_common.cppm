export module iris.common.filesystem_common;

import std;

namespace iris::common
{
    export std::optional<std::filesystem::path> search_file(
        std::string_view const filename,
        std::span<std::filesystem::path const> const search_paths
    );

    export std::pmr::vector<std::filesystem::path> search_files(
        std::filesystem::path const& root_directory,
        std::string_view const filename,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    export std::filesystem::path get_builtin_include_directory();

    export std::filesystem::path get_builtin_module_file_path();

    export std::filesystem::path get_json_module_file_path();

    export std::filesystem::path get_tests_main_file_path();

    export std::filesystem::path get_standard_repository_file_path();

    export std::filesystem::path get_visualizers_file_path();

    export std::filesystem::path get_builtins_library_directory();

    // The prebuilt test runner (share/iris/source/tests_main.cpp), built by
    // Scripts/tests_main_library.cmake. Only exists on Windows.
    export std::filesystem::path get_tests_main_library_path(bool is_debug);

    export std::optional<std::pmr::string> download_file(
        std::string_view const url,
        std::filesystem::path const& destination_path
    );

    export int execute_command(
        std::filesystem::path const& working_directory,
        std::string_view const command
    );

    export bool is_git_url(std::string_view url);

    export std::optional<std::filesystem::path> download_git_repo(
        std::string_view const url,
        std::string_view const git_ref,
        bool recurse_submodules
    );
}
