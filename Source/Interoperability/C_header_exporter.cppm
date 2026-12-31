export module iris.c_header_exporter;

import std;

import iris.core;
import iris.core.declarations;

namespace iris::c
{
    // A declaration that cannot be written in C.
    export struct Export_error : std::runtime_error
    {
        Export_error(std::string const& message, std::optional<iris::Source_range_location> source_location)
            : std::runtime_error{message}, source_location{std::move(source_location)}
        {
        }

        std::optional<iris::Source_range_location> source_location;
    };

    export struct Exported_c_header
    {
        std::pmr::string content;
    };

    export Exported_c_header export_module_as_c_header(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& dependencies_c_file_paths,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export struct Exported_cpp_header
    {
        std::pmr::string content;
    };

    export Exported_cpp_header export_module_as_cpp_header(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database,
        std::filesystem::path const& c_header_file_path,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );
}
