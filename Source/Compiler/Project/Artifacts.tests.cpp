import iris.compiler.artifact;
import iris.core;
import iris.core.declarations;

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace iris::compiler
{
    static std::filesystem::path create_clean_temporary_directory(std::string_view const name)
    {
        std::filesystem::path const path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        return path;
    }

    TEST_CASE("Artifact parser reads external_libraries", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_external_libraries");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_library",
  "version": "0.1.0",
  "type": "library",
  "library": {
    "external_libraries": {
      "windows-dynamic-debug": ["foo_d.lib"],
      "windows-dynamic-release": ["foo.lib"]
    }
  }
})";
        file.close();

        Artifact const artifact = get_artifact(artifact_path);
        REQUIRE(artifact.info.has_value());
        REQUIRE(std::holds_alternative<Library_info>(*artifact.info));

        Library_info const& library_info = std::get<Library_info>(*artifact.info);
        CHECK(library_info.external_libraries.contains("windows-dynamic-debug"));
        CHECK(library_info.external_libraries.contains("windows-dynamic-release"));

        auto const debug_range = library_info.external_libraries.equal_range("windows-dynamic-debug");
        REQUIRE(debug_range.first != debug_range.second);
        CHECK(debug_range.first->second == "foo_d.lib");
    }

    TEST_CASE("Artifact parser ignores external_library legacy key", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_external_library_legacy");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_library",
  "version": "0.1.0",
  "type": "library",
  "library": {
    "external_library": {
      "windows-dynamic-debug": ["foo_d.lib"]
    }
  }
})";
        file.close();

        Artifact const artifact = get_artifact(artifact_path);
        REQUIRE(artifact.info.has_value());
        REQUIRE(std::holds_alternative<Library_info>(*artifact.info));

        Library_info const& library_info = std::get<Library_info>(*artifact.info);
        CHECK(library_info.external_libraries.empty());
    }

    TEST_CASE("Artifact writer emits external_libraries and round-trips", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_round_trip");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::pmr::unordered_multimap<std::pmr::string, std::pmr::string> external_libraries;
        external_libraries.insert(std::make_pair(std::pmr::string{"windows-dynamic-debug"}, std::pmr::string{"foo_d.lib"}));

        Artifact const artifact
        {
            .file_path = artifact_path,
            .name = "my_library",
            .version = Version{.major = 0, .minor = 1, .patch = 0},
            .type = Artifact_type::Library,
            .dependencies = {},
            .sources = {},
            .public_include_directories = {},
            .info = Library_info{.external_libraries = std::move(external_libraries)},
        };

        write_artifact_to_file(artifact, artifact_path);

        Artifact const parsed = get_artifact(artifact_path);
        REQUIRE(parsed.info.has_value());
        REQUIRE(std::holds_alternative<Library_info>(*parsed.info));

        Library_info const& library_info = std::get<Library_info>(*parsed.info);
        CHECK(library_info.external_libraries.contains("windows-dynamic-debug"));
    }

    TEST_CASE("Artifact parser parses dynamic library artifacts", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_dynamic_library");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_plugin",
  "version": "0.1.0",
  "type": "dynamic_library",
  "sources": [
    {
      "type": "iris",
      "include": ["./**/*.iris"]
    }
  ],
  "dynamic_library": {
    "exports": ["plugin_create", "plugin_destroy"]
  }
})";
        file.close();

        Artifact const artifact = get_artifact(artifact_path);
        CHECK(artifact.type == Artifact_type::Dynamic_library);
        REQUIRE(artifact.info.has_value());
        REQUIRE(std::holds_alternative<Dynamic_library_info>(*artifact.info));

        Dynamic_library_info const& dynamic_library_info = std::get<Dynamic_library_info>(*artifact.info);
        REQUIRE(dynamic_library_info.exports.size() == 2);
        CHECK(dynamic_library_info.exports[0] == "plugin_create");
        CHECK(dynamic_library_info.exports[1] == "plugin_destroy");
    }

    TEST_CASE("Artifact writer round-trips dynamic library exports", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_dynamic_library_round_trip");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        Artifact const artifact
        {
            .file_path = artifact_path,
            .name = "my_plugin",
            .version = Version{.major = 0, .minor = 1, .patch = 0},
            .type = Artifact_type::Dynamic_library,
            .dependencies = {},
            .sources = {},
            .public_include_directories = {},
            .info = Dynamic_library_info{.exports = {std::pmr::string{"plugin_create"}}},
        };

        write_artifact_to_file(artifact, artifact_path);

        Artifact const parsed = get_artifact(artifact_path);
        CHECK(parsed.type == Artifact_type::Dynamic_library);
        REQUIRE(parsed.info.has_value());
        REQUIRE(std::holds_alternative<Dynamic_library_info>(*parsed.info));
        REQUIRE(std::get<Dynamic_library_info>(*parsed.info).exports.size() == 1);
        CHECK(std::get<Dynamic_library_info>(*parsed.info).exports[0] == "plugin_create");
    }

    TEST_CASE("Artifact parser still parses executable artifacts", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_executable");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_app",
  "version": "0.1.0",
  "type": "executable",
  "sources": [
    {
      "type": "iris",
      "include": ["./**/*.iris"]
    }
  ],
  "executable": {
    "source": "main.iris"
  }
})";
        file.close();

        Artifact const artifact = get_artifact(artifact_path);
        CHECK(artifact.type == Artifact_type::Executable);
        REQUIRE(artifact.info.has_value());
        REQUIRE(std::holds_alternative<Executable_info>(*artifact.info));
        CHECK(std::get<Executable_info>(*artifact.info).source == std::filesystem::path{"main.iris"});
    }

    TEST_CASE("Artifact parser substitutes environment variables in supported fields", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_environment_variables_substitution");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_library",
  "version": "0.1.0",
  "type": "library",
  "public_include_directories": ["${PROJECT_ROOT}/include"],
  "sources": [
    {
      "type": "import_c_header",
      "headers": [
        {
          "name": "vulkan",
          "header": "${VULKAN_SDK}/Include/vulkan/vulkan_core.h",
          "lifetimes": { "vkGetFirst": [0, 2] }
        }
      ],
      "search_paths": ["${VULKAN_SDK}/Include"],
      "additional_flags": ["-I${VULKAN_SDK}/Include"]
    },
    {
      "type": "export_c_header",
      "output_directory": "${PROJECT_ROOT}/generated"
    }
  ],
  "library": {
    "external_libraries": {
      "windows-dynamic-${CONFIG}": ["${VULKAN_SDK}/Lib/vulkan-1.lib"]
    }
  },
  "copy": [
    {
      "source": "${VULKAN_SDK}/Bin/vulkan-1.dll",
      "destination": "${PROJECT_ROOT}/bin/vulkan-1.dll"
    }
  ]
})";
        file.close();

        std::pmr::unordered_map<std::pmr::string, std::pmr::string> const environment_variables
        {
            {"PROJECT_ROOT", "C:/src/project"},
            {"VULKAN_SDK", "C:/SDK/Vulkan"},
            {"CONFIG", "debug"},
        };

        Artifact const artifact = get_artifact(artifact_path, environment_variables);

        REQUIRE(artifact.public_include_directories.size() == 1);
        CHECK(artifact.public_include_directories[0] == std::filesystem::path{"C:/src/project/include"});

        REQUIRE(artifact.sources.size() == 2);

        REQUIRE(std::holds_alternative<Import_c_header_source_group>(*artifact.sources[0].data));
        Import_c_header_source_group const& import_group = std::get<Import_c_header_source_group>(*artifact.sources[0].data);
        REQUIRE(import_group.c_headers.size() == 1);
        CHECK(import_group.c_headers[0].header == "C:/SDK/Vulkan/Include/vulkan/vulkan_core.h");
        REQUIRE(import_group.c_headers[0].lifetimes.size() == 1);
        CHECK(import_group.c_headers[0].lifetimes[0].function_name == "vkGetFirst");
        CHECK(import_group.c_headers[0].lifetimes[0].parameter_indices == std::pmr::vector<std::size_t>{0, 2});
        REQUIRE(import_group.search_paths.size() == 1);
        CHECK(import_group.search_paths[0] == std::filesystem::path{"C:/SDK/Vulkan/Include"});
        REQUIRE(artifact.sources[0].additional_flags.size() == 1);
        CHECK(artifact.sources[0].additional_flags[0] == "-IC:/SDK/Vulkan/Include");

        REQUIRE(std::holds_alternative<Export_c_header_source_group>(*artifact.sources[1].data));
        Export_c_header_source_group const& export_group = std::get<Export_c_header_source_group>(*artifact.sources[1].data);
        REQUIRE(export_group.output_directory.has_value());
        CHECK(export_group.output_directory.value() == std::filesystem::path{"C:/src/project/generated"});

        REQUIRE(artifact.info.has_value());
        REQUIRE(std::holds_alternative<Library_info>(*artifact.info));
        Library_info const& library_info = std::get<Library_info>(*artifact.info);
        CHECK(library_info.external_libraries.contains("windows-dynamic-debug"));
        auto const range = library_info.external_libraries.equal_range("windows-dynamic-debug");
        REQUIRE(range.first != range.second);
        CHECK(range.first->second == "C:/SDK/Vulkan/Lib/vulkan-1.lib");

        REQUIRE(artifact.copy_entries.size() == 1);
        CHECK(artifact.copy_entries[0].source == std::filesystem::path{"C:/SDK/Vulkan/Bin/vulkan-1.dll"});
        CHECK(artifact.copy_entries[0].destination == std::filesystem::path{"C:/src/project/bin/vulkan-1.dll"});
    }

    TEST_CASE("Artifact parser does not substitute include patterns", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_environment_variables_include_not_substituted");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_library",
  "version": "0.1.0",
  "type": "library",
  "sources": [
    {
      "type": "iris",
      "include": ["${PROJECT_ROOT}/**/*.iris"]
    }
  ]
})";
        file.close();

        std::pmr::unordered_map<std::pmr::string, std::pmr::string> const environment_variables
        {
            {"PROJECT_ROOT", "C:/src/project"},
        };

        Artifact const artifact = get_artifact(artifact_path, environment_variables);
        REQUIRE(artifact.sources.size() == 1);
        REQUIRE(artifact.sources[0].include.size() == 1);
        CHECK(artifact.sources[0].include[0] == "${PROJECT_ROOT}/**/*.iris");
    }

    TEST_CASE("Artifact parser rejects missing environment variable", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_environment_variables_missing");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_app",
  "version": "0.1.0",
  "type": "executable",
  "executable": {
    "source": "${PROJECT_ROOT}/main.iris"
  }
})";
        file.close();

        std::pmr::unordered_map<std::pmr::string, std::pmr::string> const environment_variables{};
        CHECK_THROWS(get_artifact(artifact_path, environment_variables));
    }

    TEST_CASE("Artifact writer outputs expanded values after parsing substitutions", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_environment_variables_write_expanded");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_app",
  "version": "0.1.0",
  "type": "executable",
  "public_include_directories": ["${PROJECT_ROOT}/include"],
  "executable": {
    "source": "${PROJECT_ROOT}/main.iris"
  }
})";
        file.close();

        std::pmr::unordered_map<std::pmr::string, std::pmr::string> const environment_variables
        {
            {"PROJECT_ROOT", "C:/src/project"},
        };

        Artifact const artifact = get_artifact(artifact_path, environment_variables);
        write_artifact_to_file(artifact, artifact_path);

        std::ifstream output_file{ artifact_path };
        std::string output_data{std::istreambuf_iterator<char>{output_file}, std::istreambuf_iterator<char>{}};
        CHECK(output_data.find("${") == std::string::npos);
        CHECK(output_data.find("C:/src/project/main.iris") != std::string::npos);
    }

    TEST_CASE("Artifact parser reads copy when and exclude, and the writer round-trips them", "[Artifact]")
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory("iris_artifact_tests_copy_when_exclude");
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_app",
  "version": "0.1.0",
  "type": "executable",
  "copy": [
    { "source": "a", "destination": "a" },
    { "source": "b", "destination": "b", "when": "build" },
    { "source": "c", "destination": "c", "when": "install", "exclude": ["**/cache/**", "*.tmp"] }
  ],
  "executable": { "source": "main.iris" }
})";
        file.close();

        Artifact const artifact = get_artifact(artifact_path);
        REQUIRE(artifact.copy_entries.size() == 3);
        CHECK(artifact.copy_entries[0].when == Copy_when::Always);
        CHECK(artifact.copy_entries[0].exclude.empty());
        CHECK(artifact.copy_entries[1].when == Copy_when::Build);
        CHECK(artifact.copy_entries[2].when == Copy_when::Install);
        REQUIRE(artifact.copy_entries[2].exclude.size() == 2);
        CHECK(artifact.copy_entries[2].exclude[0] == "**/cache/**");

        std::filesystem::path const written_path = temporary_directory / "written.json";
        write_artifact_to_file(artifact, written_path);
        Artifact const read_back = get_artifact(written_path);
        REQUIRE(read_back.copy_entries.size() == 3);
        CHECK(read_back.copy_entries[1].when == Copy_when::Build);
        CHECK(read_back.copy_entries[2].when == Copy_when::Install);
        CHECK(read_back.copy_entries[2].exclude.size() == 2);
    }

    TEST_CASE("Copy exclude patterns match relative paths", "[Artifact]")
    {
        CHECK(matches_copy_pattern("*.tmp", "file.tmp"));
        CHECK_FALSE(matches_copy_pattern("*.tmp", "folder/file.tmp"));
        CHECK(matches_copy_pattern("**/*.tmp", "file.tmp"));
        CHECK(matches_copy_pattern("**/*.tmp", "folder/deeper/file.tmp"));
        CHECK(matches_copy_pattern("generated/**", "generated/terrain/world.usdc"));
        CHECK_FALSE(matches_copy_pattern("generated/**", "usd/generated.usdc"));
        CHECK(matches_copy_pattern("**/*.world/cache/**", "usd/terrain/a.world/cache/tile_0.bin"));
        CHECK_FALSE(matches_copy_pattern("**/*.world/cache/**", "usd/terrain/a.world/tiles/tile_0.bin"));
        CHECK(matches_copy_pattern("tile_?.bin", "tile_7.bin"));
        CHECK_FALSE(matches_copy_pattern("tile_?.bin", "tile_17.bin"));
    }

    static std::filesystem::path write_installer_artifact(std::string_view const directory_name, std::string_view const installer_json)
    {
        std::filesystem::path const temporary_directory = create_clean_temporary_directory(directory_name);
        std::filesystem::path const artifact_path = temporary_directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << R"({
  "name": "my_app",
  "version": "1.2.3",
  "type": "executable",
  "executable": { "source": "main.iris" })";
        if (!installer_json.empty())
            file << ",\n  \"installer\": " << installer_json;
        file << "\n}";
        file.close();

        return artifact_path;
    }

    TEST_CASE("Artifact parser reads the installer section and applies defaults", "[Artifact]")
    {
        std::filesystem::path const artifact_path = write_installer_artifact(
            "iris_artifact_tests_installer_defaults",
            R"({ "manufacturer": "Acme", "upgrade_code": "6b3c1e2a-9f4d-4c1b-8e7a-2d5f0a9b3c41" })"
        );

        Artifact const artifact = get_artifact(artifact_path);
        REQUIRE(artifact.installer.has_value());
        CHECK(artifact.installer->product_name == "my_app");
        CHECK(artifact.installer->manufacturer == "Acme");
        CHECK(artifact.installer->upgrade_code == "{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}");
        CHECK_FALSE(artifact.installer->add_to_path);
        CHECK(artifact.installer->start_menu_shortcut);
    }

    TEST_CASE("Artifact without an installer section has none", "[Artifact]")
    {
        std::filesystem::path const artifact_path = write_installer_artifact("iris_artifact_tests_installer_absent", "");
        CHECK_FALSE(get_artifact(artifact_path).installer.has_value());
    }

    TEST_CASE("Artifact parser rejects an invalid installer section", "[Artifact]")
    {
        CHECK_THROWS(get_artifact(write_installer_artifact(
            "iris_artifact_tests_installer_no_manufacturer",
            R"({ "upgrade_code": "{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}" })"
        )));
        CHECK_THROWS(get_artifact(write_installer_artifact(
            "iris_artifact_tests_installer_no_upgrade_code",
            R"({ "manufacturer": "Acme" })"
        )));
        CHECK_THROWS(get_artifact(write_installer_artifact(
            "iris_artifact_tests_installer_bad_guid",
            R"({ "manufacturer": "Acme", "upgrade_code": "{6B3C1E2A-9F4D-4C1B-8E7A}" })"
        )));
    }

    TEST_CASE("Artifact writer round-trips the installer section", "[Artifact]")
    {
        std::filesystem::path const artifact_path = write_installer_artifact(
            "iris_artifact_tests_installer_round_trip",
            R"({ "product_name": "My App", "manufacturer": "Acme", "upgrade_code": "{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}", "add_to_path": true, "start_menu_shortcut": false })"
        );

        Artifact const artifact = get_artifact(artifact_path);
        std::filesystem::path const written_path = artifact_path.parent_path() / "written.json";
        write_artifact_to_file(artifact, written_path);

        Artifact const read_back = get_artifact(written_path);
        REQUIRE(read_back.installer.has_value());
        CHECK(read_back.installer->product_name == "My App");
        CHECK(read_back.installer->manufacturer == "Acme");
        CHECK(read_back.installer->upgrade_code == "{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}");
        CHECK(read_back.installer->add_to_path);
        CHECK_FALSE(read_back.installer->start_menu_shortcut);
    }

    TEST_CASE("normalize_guid accepts braced and bare GUIDs", "[Artifact]")
    {
        CHECK(normalize_guid("{6b3c1e2a-9f4d-4c1b-8e7a-2d5f0a9b3c41}") == std::pmr::string{"{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}"});
        CHECK(normalize_guid("6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41") == std::pmr::string{"{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C41}"});
        CHECK_FALSE(normalize_guid("6B3C1E2A9F4D4C1B8E7A2D5F0A9B3C41").has_value());
        CHECK_FALSE(normalize_guid("{6B3C1E2A-9F4D-4C1B-8E7A-2D5F0A9B3C4G}").has_value());
    }

    static std::filesystem::path write_memory_safety_artifact(
        std::filesystem::path const& directory,
        std::string_view const name,
        std::string_view const memory_safety_json
    )
    {
        std::filesystem::create_directories(directory);
        std::filesystem::path const artifact_path = directory / "iris_artifact.json";

        std::ofstream file{ artifact_path };
        file << "{\n  \"name\": \"" << name << "\",\n  \"version\": \"0.1.0\",\n  \"type\": \"library\",\n";
        file << "  \"sources\": [ { \"type\": \"iris\", \"include\": [\"*.iris\"] } ]";
        if (!memory_safety_json.empty())
            file << ",\n  \"memory_safety\": " << memory_safety_json;
        file << "\n}";
        file.close();

        return artifact_path;
    }

    TEST_CASE("Artifact parser reads memory_safety and defaults to checked", "[Artifact][Memory_safety]")
    {
        std::filesystem::path const directory = create_clean_temporary_directory("iris_artifact_tests_memory_safety");

        CHECK(get_artifact(write_memory_safety_artifact(directory / "default", "a", "")).memory_safety == Memory_safety_level::Checked);
        CHECK(get_artifact(write_memory_safety_artifact(directory / "checked", "a", "\"checked\"")).memory_safety == Memory_safety_level::Checked);
        CHECK(get_artifact(write_memory_safety_artifact(directory / "warn", "a", "\"warn\"")).memory_safety == Memory_safety_level::Warn);
        CHECK(get_artifact(write_memory_safety_artifact(directory / "unchecked", "a", "\"unchecked\"")).memory_safety == Memory_safety_level::Unchecked);
        CHECK_THROWS(get_artifact(write_memory_safety_artifact(directory / "invalid", "a", "\"bogus\"")));
    }

    TEST_CASE("Artifact writer round-trips memory_safety", "[Artifact][Memory_safety]")
    {
        std::filesystem::path const directory = create_clean_temporary_directory("iris_artifact_tests_memory_safety_round_trip");

        for (std::string_view const level : { "\"checked\"", "\"warn\"", "\"unchecked\"" })
        {
            Artifact const artifact = get_artifact(write_memory_safety_artifact(directory, "a", level));
            std::filesystem::path const written_path = directory / "written.json";
            write_artifact_to_file(artifact, written_path);

            CHECK(get_artifact(written_path).memory_safety == artifact.memory_safety);
        }
    }

    TEST_CASE("Modules get the memory safety level of their artifact", "[Artifact][Memory_safety]")
    {
        std::filesystem::path const directory = create_clean_temporary_directory("iris_artifact_tests_memory_safety_modules");

        // 'shared.iris' is listed by both the 'unchecked' and the 'warn' artifact.
        std::filesystem::path const unchecked_directory = directory / "unchecked";
        std::filesystem::path const warn_directory = directory / "unchecked" / "warn";
        std::filesystem::create_directories(warn_directory);
        std::ofstream{ unchecked_directory / "low_level.iris" } << "module Low_level;\n";
        std::ofstream{ warn_directory / "shared.iris" } << "module Shared;\n";

        std::filesystem::path const unchecked_artifact_path = unchecked_directory / "iris_artifact.json";
        {
            std::ofstream file{ unchecked_artifact_path };
            file << R"({ "name": "low", "version": "0.1.0", "type": "library", "sources": [ { "type": "iris", "include": ["*.iris", "warn/*.iris"] } ], "memory_safety": "unchecked" })";
        }

        std::vector<Artifact> const artifacts
        {
            get_artifact(unchecked_artifact_path),
            get_artifact(write_memory_safety_artifact(warn_directory, "warn", "\"warn\"")),
        };

        iris::Module low_level_module = {};
        low_level_module.name = "Low_level";
        low_level_module.source_file_path = unchecked_directory / "low_level.iris";

        iris::Module shared_module = {};
        shared_module.name = "Shared";
        shared_module.source_file_path = warn_directory / "shared.iris";

        iris::Module unknown_module = {};
        unknown_module.name = "Unknown";
        unknown_module.source_file_path = directory / "unknown.iris";

        std::vector<iris::Module> const modules{ low_level_module, shared_module, unknown_module };

        Declaration_database declaration_database = create_declaration_database();
        fill_default_memory_safety_levels(artifacts, modules, declaration_database, {});

        CHECK(declaration_database.default_memory_safety_levels.at("Low_level") == Memory_safety_level::Unchecked);
        CHECK(declaration_database.default_memory_safety_levels.at("Shared") == Memory_safety_level::Warn);
        CHECK_FALSE(declaration_database.default_memory_safety_levels.contains("Unknown"));
    }
}
