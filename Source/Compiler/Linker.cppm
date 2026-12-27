export module iris.compiler.linker;

import std;

namespace iris::compiler
{
    export enum class Link_type
    {
        Executable,
        Shared_library,
        Static_library
    };

    export struct Linker_options
    {
        std::optional<std::string_view> entry_point = std::nullopt;
        bool debug = false;
        Link_type link_type = Link_type::Static_library;
        std::span<std::pmr::string const> exported_symbols = {};
    };

    // The file that 'link' or 'create_static_library' writes when given 'output', which has no extension.
    export std::filesystem::path get_link_output_file_path(
        std::filesystem::path const& output,
        Link_type link_type
    );

    // The files that the linker reads besides the object files. A library that is found neither by its
    // path nor in the default directories is returned as it was given.
    export std::pmr::vector<std::filesystem::path> get_additional_link_input_files(
        std::span<std::pmr::string const> libraries,
        Linker_options const& options
    );

    export bool link(
        std::span<std::filesystem::path const> object_file_paths,
        std::span<std::pmr::string const> libraries,
        std::filesystem::path const& output,
        Linker_options const& options
    );

    export bool create_static_library(
        std::span<std::filesystem::path const> const object_file_paths,
        std::span<std::pmr::string const> const libraries,
        std::filesystem::path const& output,
        Linker_options const& options
    );
}
