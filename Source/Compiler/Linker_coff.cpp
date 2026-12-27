module;

#include <lld/Common/Driver.h>

#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

module iris.compiler.linker;

import iris.common;
import iris.common.filesystem;
import iris.common.filesystem_common;

LLD_HAS_DRIVER(coff);

namespace iris::compiler
{
    static std::pmr::vector<std::filesystem::path> get_visualizer_file_paths()
    {
        std::filesystem::path const visualizers_path = iris::common::get_visualizers_file_path();

        return
        {
            visualizers_path / "iris_decimal.natvis",
            visualizers_path / "iris_fixed_capacity_array.natvis",
            visualizers_path / "iris_soa_array.natvis",
            visualizers_path / "iris_soa_array_view.natvis",
            visualizers_path / "iris_string_view.natvis",
        };
    }

    static std::filesystem::path get_builtins_library_file_path()
    {
        return iris::common::get_builtins_library_directory() / "iris_builtins.lib";
    }

    static std::filesystem::path add_library_extension(
        std::string_view const library
    )
    {
        std::filesystem::path library_path = library;
        if (!library.ends_with(".lib"))
            library_path += ".lib";

        return library_path;
    }

    std::filesystem::path get_link_output_file_path(
        std::filesystem::path const& output,
        Link_type const link_type
    )
    {
        std::string_view const extension =
            link_type == Link_type::Executable ? ".exe" :
            link_type == Link_type::Shared_library ? ".dll" :
            ".lib";

        std::filesystem::path output_file_path = output;
        output_file_path += extension;
        return output_file_path;
    }

    std::pmr::vector<std::filesystem::path> get_additional_link_input_files(
        std::span<std::pmr::string const> const libraries,
        Linker_options const& options
    )
    {
        // A static library only contains the object files.
        if (options.link_type == Link_type::Static_library)
            return {};

        std::pmr::vector<std::filesystem::path> files;

        if (options.debug)
            files = get_visualizer_file_paths();

        if (std::filesystem::path const builtins_library_path = get_builtins_library_file_path(); std::filesystem::exists(builtins_library_path))
            files.push_back(builtins_library_path);

        std::pmr::vector<std::filesystem::path> const default_library_directories = iris::common::get_default_library_directories();

        for (std::string_view const library : libraries)
        {
            std::filesystem::path library_path = add_library_extension(library);

            if (!library_path.is_absolute())
            {
                for (std::filesystem::path const& library_directory : default_library_directories)
                {
                    if (std::filesystem::exists(library_directory / library_path))
                    {
                        library_path = library_directory / library_path;
                        break;
                    }
                }
            }

            files.push_back(std::move(library_path));
        }

        return files;
    }

    bool link(
        std::span<std::filesystem::path const> const object_file_paths,
        std::span<std::pmr::string const> const libraries,
        std::filesystem::path const& output,
        Linker_options const& options
    )
    {
        std::pmr::vector<std::string> arguments_storage;
        arguments_storage.reserve(2 + object_file_paths.size());

        arguments_storage.push_back("");
        arguments_storage.push_back("-flavor");
        arguments_storage.push_back("link");

        if (options.link_type == Link_type::Executable)
        {
            arguments_storage.push_back(std::format("/out:{}.exe", output.generic_string()));
            arguments_storage.push_back("/subsystem:console");
        }
        else if (options.link_type == Link_type::Shared_library)
        {
            arguments_storage.push_back(std::format("/out:{}.dll", output.generic_string()));
            arguments_storage.push_back("/dll");

            // The DLL has no main, so the CRT entry point is the DLL one. Naming it explicitly
            // keeps lld from searching for mainCRTStartup and failing.
            arguments_storage.push_back("/entry:_DllMainCRTStartup");

            for (std::pmr::string const& exported_symbol : options.exported_symbols)
            {
                arguments_storage.push_back(std::format("/export:{}", exported_symbol));
            }
        }

        if (options.debug)
        {
            arguments_storage.push_back("/debug:full");

            // Natvis
            for (std::filesystem::path const& visualizer_file_path : get_visualizer_file_paths())
                arguments_storage.push_back(std::format("/NATVIS:{}", visualizer_file_path.generic_string()));
        }

        std::pmr::vector<std::filesystem::path> const default_library_directories = iris::common::get_default_library_directories();
        for (std::filesystem::path const& library_directory : default_library_directories)
            arguments_storage.push_back(std::format("/libpath:{}", library_directory.generic_string()));

        // Provides mainCRTStartup
        arguments_storage.push_back(options.debug ? "/defaultlib:msvcrtd.lib" : "/defaultlib:msvcrt.lib");

        // Provides __divti3/__udivti3 and the other 128-bit integer helpers that Int64-backed
        // decimal arithmetic lowers to. MSVC's CRT does not supply them. Passed as an absolute
        // path because the library is shipped in share/iris/lib, which is not on the /libpath: list.
        {
            std::filesystem::path const builtins_library_path = get_builtins_library_file_path();

            if (std::filesystem::exists(builtins_library_path))
            {
                arguments_storage.push_back(builtins_library_path.generic_string());
            }
            else
            {
                llvm::errs() << "Warning: could not find '" << builtins_library_path.generic_string() << "'. Arithmetic on Decimal7-Decimal18 will fail to link with undefined symbol '__divti3'.\n";
            }
        }

        for (std::string_view const library : libraries)
        {
            std::filesystem::path const library_path = add_library_extension(library);

            if (library_path.is_absolute())
            {
                arguments_storage.push_back(library_path.generic_string());
            }
            else
            {
                arguments_storage.push_back(std::format("/defaultlib:{}", library_path.generic_string()));
            }
        }

        for (std::filesystem::path const& object_file_path : object_file_paths)
        {
            arguments_storage.push_back(object_file_path.generic_string());
        }


        std::pmr::vector<char const*> arguments;
        arguments.reserve(arguments_storage.size());

        for (std::string const& argument : arguments_storage)
        {
            arguments.push_back(argument.c_str());
        }

        std::fprintf(stdout, "Linking '%s' with arguments: ", output.generic_string().c_str());
        for (char const* const argument : arguments)
        {
            std::fprintf(stdout, "%s ", argument);
        }
        std::fprintf(stdout, "\n");
        std::fflush(stdout);

        lld::Result const result = lld::lldMain(arguments, llvm::outs(), llvm::errs(), { {lld::WinLink, &lld::coff::link} });

        return result.retCode == 0;
    }

    bool create_static_library(
        std::span<std::filesystem::path const> const object_file_paths,
        std::span<std::pmr::string const> const libraries,
        std::filesystem::path const& output,
        Linker_options const& options
    )
    {
        std::pmr::vector<llvm::NewArchiveMember> members;
        members.resize(object_file_paths.size());

        for (std::size_t index = 0; index < object_file_paths.size(); ++index)
        {
            llvm::Expected<llvm::NewArchiveMember> member = llvm::NewArchiveMember::getFile(object_file_paths[index].generic_string(), true);
            if (llvm::Error error = member.takeError())
                iris::common::print_message_and_exit(std::format("Error while creating member \"{}\" for static library: {}", object_file_paths[index].generic_string(), llvm::toString(std::move(error))));

            members[index] = std::move(member.get());
        }

        llvm::Error error = llvm::writeArchive(
            std::format("{}.lib", output.generic_string()),
            members,
            llvm::SymtabWritingMode::NormalSymtab,
            llvm::object::Archive::K_COFF,
            true,
            false
        );

        if (llvm::Error error = std::move(error))
            return false;

        return true;
    }
}
