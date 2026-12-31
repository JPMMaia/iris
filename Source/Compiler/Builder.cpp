module;

#include <assert.h>
#include <nlohmann/json.hpp>
#include <stdio.h>

module iris.compiler.builder;

import std;
import llvm;

import iris.binary_serializer;
import iris.core;
import iris.core.hash;
import iris.core.lifetimes;
import iris.core.struct_layout;
import iris.common;
import iris.common.archive;
import iris.common.msi;
import iris.common.filesystem;
import iris.common.filesystem_common;
import iris.compiler.lambda_database;
import iris.compiler;
import iris.compiler.analysis;
import iris.compiler.artifact;
import iris.compiler.clang_code_generation;
import iris.compiler.clang_compiler;
import iris.compiler.clang_data;
import iris.compiler.compile_commands_generator;
import iris.compiler.diagnostic;
import iris.compiler.linker;
import iris.compiler.parallel;
import iris.compiler.profiler;
import iris.compiler.project;
import iris.compiler.repository;
import iris.compiler.target;
import iris.compiler.test_framework;
import iris.compiler.types;
import iris.compiler.validation;
import iris.c_header_converter;
import iris.c_header_exporter;
import iris.json_serializer;
import iris.parser.convertor;
import iris.parser.parse_tree;
import iris.parser.parser;

namespace iris::compiler
{
    enum class Copy_phase
    {
        Build,
        Install
    };

    static void copy_files_from_artifacts(
        std::span<Artifact const> const artifacts,
        std::filesystem::path const& destination_root,
        Copy_phase const phase
    );

    static std::filesystem::path get_hl_build_directory(
        std::filesystem::path const& build_directory_path
    )
    {
        return build_directory_path / "artifacts";
    }

    static std::filesystem::path get_bitcode_build_directory(
        std::filesystem::path const& build_directory_path
    )
    {
        return build_directory_path / "artifacts";
    }

    static void create_directory_if_it_does_not_exist(std::filesystem::path const& path)
    {
        if (!std::filesystem::exists(path))
        {
            std::filesystem::create_directories(path);
        }
    }

#ifndef IRIS_BUILD_ID
    #define IRIS_BUILD_ID "unknown"
#endif

    struct Cache_key_builder
    {
        std::pmr::string canonical;
    };

    static void add_key_token(Cache_key_builder& builder, std::string_view const token)
    {
        builder.canonical += std::format("{:08x}:", token.size());
        builder.canonical += token;
        builder.canonical += '\x1f';
    }

    static void add_key_token(Cache_key_builder& builder, std::uint64_t const value)
    {
        add_key_token(builder, std::format("{:016x}", value));
    }

    static void add_key_token(Cache_key_builder& builder, bool const value)
    {
        add_key_token(builder, value ? std::string_view{"1"} : std::string_view{"0"});
    }

    static void add_key_path_token(Cache_key_builder& builder, std::filesystem::path const& path)
    {
        std::error_code error_code;
        std::filesystem::path const absolute_path = std::filesystem::absolute(path, error_code);
        std::filesystem::path const normalized = error_code ? path.lexically_normal() : absolute_path.lexically_normal();
        add_key_token(builder, normalized.generic_string());
    }

    static std::uint64_t finish_cache_key(Cache_key_builder const& builder)
    {
        return iris::hash_string(builder.canonical);
    }

    static std::int64_t get_time_ticks(std::filesystem::file_time_type const time)
    {
        return static_cast<std::int64_t>(time.time_since_epoch().count());
    }

    // Returns false when the file cannot be read, and then the key must not be used.
    static bool add_key_file_token(Cache_key_builder& builder, std::filesystem::path const& file_path)
    {
        std::error_code error_code;

        std::uintmax_t const size = std::filesystem::file_size(file_path, error_code);
        if (error_code)
            return false;

        std::filesystem::file_time_type const time = std::filesystem::last_write_time(file_path, error_code);
        if (error_code)
            return false;

        add_key_path_token(builder, file_path);
        add_key_token(builder, static_cast<std::uint64_t>(size));
        add_key_token(builder, static_cast<std::uint64_t>(get_time_ticks(time)));
        return true;
    }

    // Reads an object that the builder wrote. Returns an empty object if it is missing, damaged or of
    // another version, so that the caller does its work again.
    static nlohmann::json read_versioned_json(std::filesystem::path const& file_path)
    {
        std::error_code error_code;
        if (!std::filesystem::exists(file_path, error_code) || error_code)
            return nlohmann::json::object();

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(file_path);
        if (!contents.has_value())
            return nlohmann::json::object();

        nlohmann::json json = nlohmann::json::parse(contents.value(), nullptr, false);
        if (json.is_discarded() || !json.is_object() || !json.contains("version") || json["version"] != 1)
            return nlohmann::json::object();

        return json;
    }

    static void write_versioned_json(std::filesystem::path const& file_path, nlohmann::json json)
    {
        json["version"] = 1;

        std::string const json_string = json.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        std::ofstream output_stream{file_path, std::ios::binary | std::ios::trunc};
        output_stream.write(json_string.data(), json_string.size());
    }

    static void add_compiler_binary_identity(Cache_key_builder& key_builder)
    {
        auto const add_file = [&](std::filesystem::path const& file_path) -> void
        {
            std::error_code error_code;

            std::uintmax_t const size = std::filesystem::file_size(file_path, error_code);
            if (error_code)
                return;

            std::filesystem::file_time_type const time = std::filesystem::last_write_time(file_path, error_code);
            if (error_code)
                return;

            add_key_token(key_builder, file_path.filename().generic_string());
            add_key_token(key_builder, static_cast<std::uint64_t>(size));
            add_key_token(key_builder, static_cast<std::uint64_t>(time.time_since_epoch().count()));
        };

        add_file(iris::common::get_executable_path());

        std::filesystem::path const executable_directory = iris::common::get_executable_directory();

        std::error_code error_code;
        std::filesystem::directory_iterator iterator{executable_directory, error_code};
        if (error_code)
            return;

        std::pmr::vector<std::filesystem::path> shared_libraries;

        for (std::filesystem::directory_entry const& entry : iterator)
        {
            std::filesystem::path const& entry_path = entry.path();
            std::string const extension = entry_path.extension().generic_string();
            if (extension != ".dll" && extension != ".so" && extension != ".dylib")
                continue;

            std::string const filename = entry_path.filename().generic_string();
            if (!filename.starts_with("Iris_") && !filename.starts_with("libIris_"))
                continue;

            shared_libraries.push_back(entry_path);
        }

        // 'directory_iterator' has no defined order; sort so that the key is stable across builds.
        std::sort(shared_libraries.begin(), shared_libraries.end());

        for (std::filesystem::path const& shared_library : shared_libraries)
            add_file(shared_library);
    }

    static std::string_view contract_options_to_string(Contract_options const contract_options)
    {
        switch (contract_options)
        {
            case Contract_options::Disabled: return "disabled";
            case Contract_options::Log_error_and_abort: return "log_error_and_abort";
        }

        return "unknown";
    }

    static void touch_stamp_file(std::filesystem::path const& stamp_file_path)
    {
        std::ofstream output_stream{stamp_file_path, std::ios::binary | std::ios::trunc};
    }

    enum class Build_state_scope
    {
        Parse_and_codegen,

        // Validation produces no code, so what is recorded about the objects of the last build stays.
        Parse_only,
    };

    static Build_identity update_build_state(
        Builder const& builder,
        std::filesystem::path const& hl_build_directory,
        Build_state_scope const scope
    )
    {
        Cache_key_builder parse_key_builder;
        add_key_token(parse_key_builder, std::string_view{"iris_parse_identity/v1"});
        add_key_token(parse_key_builder, std::string_view{IRIS_BUILD_ID});
        if (builder.track_compiler_binary_identity)
            add_compiler_binary_identity(parse_key_builder);

        std::uint64_t const parse_identity = finish_cache_key(parse_key_builder);

        Compilation_options const& compilation_options = builder.compilation_options;

        Cache_key_builder codegen_key_builder;
        add_key_token(codegen_key_builder, std::string_view{"iris_codegen_identity/v1"});
        add_key_token(codegen_key_builder, parse_identity);
        add_key_token(codegen_key_builder, std::string_view{builder.target.operating_system});
        add_key_token(codegen_key_builder, compilation_options.target_triple.value_or("<default>"));
        add_key_token(codegen_key_builder, compilation_options.target_cpu.value_or("<default>"));
        add_key_token(codegen_key_builder, compilation_options.target_features.value_or("<default>"));
        add_key_token(codegen_key_builder, compilation_options.is_optimized);
        add_key_token(codegen_key_builder, compilation_options.debug);
        add_key_token(codegen_key_builder, compilation_options.output_debug_code_view);
        add_key_token(codegen_key_builder, contract_options_to_string(compilation_options.contract_options));
        add_key_token(codegen_key_builder, compilation_options.enable_bounds_checks);
        add_key_token(codegen_key_builder, compilation_options.enable_decimal_overflow_checks);
        add_key_token(codegen_key_builder, compilation_options.enable_optional_checks);
        add_key_token(codegen_key_builder, compilation_options.enable_tagged_union_checks);
        add_key_token(codegen_key_builder, compilation_options.is_test_mode);

        std::uint64_t const codegen_identity = finish_cache_key(codegen_key_builder);

        std::filesystem::path const build_state_file_path = hl_build_directory / "build_state.json";
        std::filesystem::path const parse_stamp_file_path = hl_build_directory / "parse.stamp";
        std::filesystem::path const codegen_stamp_file_path = hl_build_directory / "codegen.stamp";

        std::optional<std::uint64_t> previous_parse_identity;
        std::optional<std::uint64_t> previous_codegen_identity;
        nlohmann::json build_state = nlohmann::json::object();

        if (std::filesystem::exists(build_state_file_path))
        {
            std::optional<std::pmr::string> const contents = iris::common::get_file_contents(build_state_file_path);
            if (contents.has_value())
            {
                nlohmann::json json = nlohmann::json::parse(contents.value(), nullptr, false);
                if (!json.is_discarded() && json.is_object() && json.value("version", 0) == 1)
                {
                    if (json.contains("parse_identity"))
                        previous_parse_identity = std::stoull(json["parse_identity"].get<std::string>(), nullptr, 16);
                    if (json.contains("codegen_identity"))
                        previous_codegen_identity = std::stoull(json["codegen_identity"].get<std::string>(), nullptr, 16);

                    build_state = std::move(json);
                }
            }
        }

        bool const parse_changed = previous_parse_identity != parse_identity || !std::filesystem::exists(parse_stamp_file_path);
        bool const codegen_changed =
            scope == Build_state_scope::Parse_and_codegen &&
            (previous_codegen_identity != codegen_identity || !std::filesystem::exists(codegen_stamp_file_path));

        if (parse_changed)
            touch_stamp_file(parse_stamp_file_path);

        if (codegen_changed)
            touch_stamp_file(codegen_stamp_file_path);

        if (parse_changed || codegen_changed)
        {
            build_state["version"] = 1;
            build_state["parse_identity"] = std::format("{:016x}", parse_identity);
            build_state["build_id"] = IRIS_BUILD_ID;
        }

        // The codegen identity includes the parse identity, so a build that follows a validation with
        // another compiler still finds that its objects are out of date.
        if (codegen_changed)
        {
            build_state["codegen_identity"] = std::format("{:016x}", codegen_identity);
            build_state["operating_system"] = builder.target.operating_system;
            build_state["target_triple"] = compilation_options.target_triple.has_value() ? std::string{compilation_options.target_triple.value()} : std::string{"<default>"};
            build_state["compilation_options"] = {
                {"target_cpu", std::string{compilation_options.target_cpu.value_or("<default>")}},
                {"target_features", std::string{compilation_options.target_features.value_or("<default>")}},
                {"is_optimized", compilation_options.is_optimized},
                {"debug", compilation_options.debug},
                {"output_debug_code_view", compilation_options.output_debug_code_view},
                {"contract_options", contract_options_to_string(compilation_options.contract_options)},
                {"enable_bounds_checks", compilation_options.enable_bounds_checks},
                {"enable_decimal_overflow_checks", compilation_options.enable_decimal_overflow_checks},
                {"enable_optional_checks", compilation_options.enable_optional_checks},
                {"enable_tagged_union_checks", compilation_options.enable_tagged_union_checks},
                {"is_test_mode", compilation_options.is_test_mode},
            };
        }

        if (parse_changed || codegen_changed)
        {
            std::string const json_string = build_state.dump(4);
            std::ofstream output_stream{build_state_file_path, std::ios::binary | std::ios::trunc};
            output_stream.write(json_string.data(), json_string.size());
        }

        // A directory that was only validated has no codegen stamp, which must not affect the parse floor.
        auto const get_floor = [](std::filesystem::path const& stamp_file_path) -> std::filesystem::file_time_type
        {
            std::error_code error_code;
            std::filesystem::file_time_type const time = std::filesystem::last_write_time(stamp_file_path, error_code);
            return error_code ? std::filesystem::file_time_type::min() : time;
        };

        return Build_identity
        {
            .parse_identity = parse_identity,
            .codegen_identity = codegen_identity,
            .parse_floor = get_floor(parse_stamp_file_path),
            .codegen_floor = get_floor(codegen_stamp_file_path),
        };
    }

    static bool is_at_or_after_floor(
        std::filesystem::path const& file_path,
        std::filesystem::file_time_type const floor
    )
    {
        std::error_code error_code;
        std::filesystem::file_time_type const time = std::filesystem::last_write_time(file_path, error_code);
        if (error_code)
            return false;

        return time >= floor;
    }

    static constexpr std::filesystem::file_time_type get_always_out_of_date_time()
    {
        return std::filesystem::file_time_type::max();
    }

    struct Header_cache_metadata
    {
        std::uint64_t cache_key = 0;
        std::pmr::vector<std::filesystem::path> includes;
    };

    static std::filesystem::path get_header_dependency_file_path(
        std::filesystem::path const& hl_build_directory,
        std::string_view const module_name
    )
    {
        return hl_build_directory / std::format("{}.irisb.deps.json", module_name);
    }

    static std::optional<Header_cache_metadata> read_header_cache_metadata(
        std::filesystem::path const& dependency_file_path
    )
    {
        if (!std::filesystem::exists(dependency_file_path))
            return std::nullopt;

        std::optional<std::pmr::string> const contents = iris::common::get_file_contents(dependency_file_path);
        if (!contents.has_value())
            return std::nullopt;

        nlohmann::json const json = nlohmann::json::parse(contents.value(), nullptr, false);
        if (json.is_discarded() || !json.is_object() || json.value("version", 0) != 1)
            return std::nullopt;

        if (!json.contains("cache_key") || !json.contains("includes") || !json["includes"].is_array())
            return std::nullopt;

        Header_cache_metadata metadata;
        metadata.cache_key = std::stoull(json["cache_key"].get<std::string>(), nullptr, 16);

        for (nlohmann::json const& include : json["includes"])
            metadata.includes.push_back(std::filesystem::path{include.get<std::string>()});

        return metadata;
    }

    static void write_header_cache_metadata(
        std::filesystem::path const& dependency_file_path,
        std::string_view const module_name,
        std::filesystem::path const& header_path,
        Header_cache_metadata const& metadata,
        std::optional<std::string_view> const cache_key_debug
    )
    {
        nlohmann::json json;
        json["version"] = 1;
        json["module_name"] = std::string{module_name};
        json["header_path"] = header_path.generic_string();
        json["cache_key"] = std::format("{:016x}", metadata.cache_key);

        nlohmann::json includes = nlohmann::json::array();
        for (std::filesystem::path const& include : metadata.includes)
            includes.push_back(include.generic_string());
        json["includes"] = std::move(includes);

        if (cache_key_debug.has_value())
            json["cache_key_debug"] = std::string{cache_key_debug.value()};

        std::string const json_string = json.dump(4);
        std::ofstream output_stream{dependency_file_path, std::ios::binary | std::ios::trunc};
        output_stream.write(json_string.data(), json_string.size());
    }

    static bool are_header_includes_up_to_date(
        std::filesystem::path const& output_header_module_path,
        Header_cache_metadata const& metadata
    )
    {
        std::error_code error_code;

        std::filesystem::file_time_type const output_time = std::filesystem::last_write_time(output_header_module_path, error_code);
        if (error_code)
            return false;

        for (std::filesystem::path const& include : metadata.includes)
        {
            std::filesystem::file_time_type const include_time = std::filesystem::last_write_time(include, error_code);
            if (error_code)
                return false;

            if (include_time > output_time)
                return false;
        }

        return true;
    }

    static std::filesystem::file_time_type get_newest_header_include_time(
        std::filesystem::path const& hl_build_directory,
        std::string_view const module_name
    )
    {
        std::filesystem::path const dependency_file_path = get_header_dependency_file_path(hl_build_directory, module_name);

        std::optional<Header_cache_metadata> const metadata = read_header_cache_metadata(dependency_file_path);
        if (!metadata.has_value())
            return std::filesystem::file_time_type::min();

        std::filesystem::file_time_type newest_time = std::filesystem::file_time_type::min();

        std::error_code error_code;

        for (std::filesystem::path const& include : metadata->includes)
        {
            std::filesystem::file_time_type const include_time = std::filesystem::last_write_time(include, error_code);
            if (error_code)
                return get_always_out_of_date_time();

            newest_time = std::max(newest_time, include_time);
        }

        return newest_time;
    }

    // Tracks, per module, the most recent modification time among the module's own '.irisb' file and
    // the '.irisb' files of every module it transitively imports.
    //
    // Generated output depends on the declarations of the imported modules (struct layouts, for
    // instance), so comparing an output file against the module's own '.irisb' alone is not enough:
    // when an imported module changes its layout, every module downstream of it must be regenerated
    // as well. Without this, an incremental build silently keeps outputs that encode the old layout.
    struct Module_input_times
    {
        std::filesystem::path hl_build_directory;
        std::pmr::unordered_map<std::pmr::string, iris::Module const*> modules_by_name;
        std::pmr::unordered_map<std::pmr::string, std::filesystem::file_time_type> cache;
        // Outputs older than this were produced by a different toolchain or configuration.
        std::filesystem::file_time_type floor = std::filesystem::file_time_type::min();
    };

    static Module_input_times create_module_input_times(
        std::filesystem::path const& hl_build_directory,
        std::span<iris::Module const* const> const modules,
        std::filesystem::file_time_type const floor,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::unordered_map<std::pmr::string, iris::Module const*> modules_by_name{output_allocator};
        modules_by_name.reserve(modules.size());

        for (iris::Module const* const core_module : modules)
            modules_by_name.insert_or_assign(std::pmr::string{core_module->name}, core_module);

        return Module_input_times
        {
            .hl_build_directory = hl_build_directory,
            .modules_by_name = std::move(modules_by_name),
            .cache = std::pmr::unordered_map<std::pmr::string, std::filesystem::file_time_type>{output_allocator},
            .floor = floor,
        };
    }

    static Module_input_times create_module_input_times(
        std::filesystem::path const& hl_build_directory,
        std::span<iris::Module const> const modules,
        std::filesystem::file_time_type const floor,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<iris::Module const*> module_pointers{output_allocator};
        module_pointers.reserve(modules.size());

        for (iris::Module const& core_module : modules)
            module_pointers.push_back(&core_module);

        return create_module_input_times(hl_build_directory, module_pointers, floor, output_allocator);
    }

    // Returns the newest modification time among the '.irisb' of 'module_name' and the '.irisb' of
    // all its transitive dependencies. Results are memoized so that each module is visited once.
    //
    // A module whose '.irisb' is missing yields 'get_always_out_of_date_time()', which propagates
    // to every module that imports it. A module that is not tracked but whose '.irisb' exists (a C
    // header module, typically) contributes its own '.irisb' time without recursing. The value is
    // inserted into the cache before recursing, so a dependency cycle resolves to "always out of
    // date" instead of recursing forever.
    static std::filesystem::file_time_type get_newest_input_time(
        Module_input_times& input_times,
        std::pmr::string const& module_name
    )
    {
        auto const cached = input_times.cache.find(module_name);
        if (cached != input_times.cache.end())
            return cached->second;

        input_times.cache.insert_or_assign(module_name, get_always_out_of_date_time());

        std::filesystem::path const module_file_path = input_times.hl_build_directory / std::format("{}.irisb", module_name);
        if (!std::filesystem::exists(module_file_path))
            return get_always_out_of_date_time();

        std::filesystem::file_time_type newest_input_time = std::filesystem::last_write_time(module_file_path);

        newest_input_time = std::max(
            newest_input_time,
            get_newest_header_include_time(input_times.hl_build_directory, module_name)
        );

        if (newest_input_time == get_always_out_of_date_time())
        {
            input_times.cache.insert_or_assign(module_name, newest_input_time);
            return newest_input_time;
        }

        auto const module_location = input_times.modules_by_name.find(module_name);
        if (module_location == input_times.modules_by_name.end())
        {
            input_times.cache.insert_or_assign(module_name, newest_input_time);
            return newest_input_time;
        }

        for (Import_module_with_alias const& alias_import : module_location->second->dependencies.alias_imports)
        {
            newest_input_time = std::max(
                newest_input_time,
                get_newest_input_time(input_times, alias_import.module_name)
            );

            if (newest_input_time == get_always_out_of_date_time())
                break;
        }

        input_times.cache.insert_or_assign(module_name, newest_input_time);

        return newest_input_time;
    }

    static bool is_output_up_to_date(
        Module_input_times& input_times,
        std::pmr::string const& module_name,
        std::filesystem::path const& output_file_path
    )
    {
        if (!std::filesystem::exists(output_file_path))
            return false;

        std::error_code error_code;
        std::uintmax_t const output_file_size = std::filesystem::file_size(output_file_path, error_code);
        if (error_code || output_file_size == 0)
            return false;

        if (!is_at_or_after_floor(output_file_path, input_times.floor))
            return false;

        return std::filesystem::last_write_time(output_file_path) > get_newest_input_time(input_times, module_name);
    }

    // Identifies, per module, everything that its validation depends on: the module, the modules that it
    // imports directly or indirectly, their memory safety levels, and which of their forward declared
    // types are defined. The last one looks at every module, because a pointer to a type that no module
    // defines is a handle for the lifetime checks.
    struct Validation_fingerprints
    {
        std::filesystem::path hl_build_directory;
        Declaration_database const& declaration_database;
        // The names under which each struct and union is declared, by unique name.
        std::pmr::unordered_map<std::string_view, std::set<std::string_view>> names_by_unique_name;
        std::pmr::unordered_map<std::string_view, std::optional<std::uint64_t>> cache;
    };

    static Validation_fingerprints create_validation_fingerprints(
        std::filesystem::path const& hl_build_directory,
        Declaration_database const& declaration_database
    )
    {
        Validation_fingerprints fingerprints
        {
            .hl_build_directory = hl_build_directory,
            .declaration_database = declaration_database,
        };

        auto const add_names = [&](auto const& type_declarations) -> void
        {
            for (auto const& type_declaration : type_declarations)
            {
                if (type_declaration.unique_name.has_value())
                    fingerprints.names_by_unique_name[*type_declaration.unique_name].insert(type_declaration.name);
            }
        };

        for (auto const& [module_name, core_module] : declaration_database.modules)
        {
            for (Module_declarations const* const declarations : { &core_module->export_declarations, &core_module->internal_declarations })
            {
                add_names(declarations->struct_declarations);
                add_names(declarations->union_declarations);
                add_names(declarations->tagged_union_declarations);
            }
        }

        return fingerprints;
    }

    // Returns no value when the module cannot be identified, and then its validation is never skipped.
    // The value is inserted into the cache before recursing, so that a dependency cycle ends.
    static std::optional<std::uint64_t> get_validation_fingerprint(
        Validation_fingerprints& fingerprints,
        std::string_view const module_name
    )
    {
        iris::Module const* const core_module = find_module(fingerprints.declaration_database, module_name);
        if (core_module == nullptr)
            return std::nullopt;

        auto const [cached, inserted] = fingerprints.cache.try_emplace(core_module->name, std::nullopt);
        if (!inserted)
            return cached->second;

        Cache_key_builder key_builder;
        add_key_token(key_builder, std::string_view{"iris_validation/v1"});
        add_key_token(key_builder, std::string_view{core_module->name});
        add_key_token(key_builder, core_module->source_file_path.has_value() ? core_module->source_file_path->generic_string() : std::string{});

        if (!add_key_file_token(key_builder, fingerprints.hl_build_directory / std::format("{}.irisb", core_module->name)))
            return std::nullopt;

        std::filesystem::file_time_type const newest_include_time = get_newest_header_include_time(fingerprints.hl_build_directory, core_module->name);
        if (newest_include_time == get_always_out_of_date_time())
            return std::nullopt;
        add_key_token(key_builder, static_cast<std::uint64_t>(get_time_ticks(newest_include_time)));

        auto const level = fingerprints.declaration_database.default_memory_safety_levels.find(core_module->name);
        bool const has_level = level != fingerprints.declaration_database.default_memory_safety_levels.end();
        add_key_token(key_builder, has_level ? static_cast<std::uint64_t>(level->second) + 1 : std::uint64_t{0});

        for (Module_declarations const* const declarations : { &core_module->export_declarations, &core_module->internal_declarations })
        {
            for (Forward_declaration const& declaration : declarations->forward_declarations)
            {
                auto const names = fingerprints.names_by_unique_name.find(declaration.unique_name.has_value() ? *declaration.unique_name : declaration.name);
                if (names == fingerprints.names_by_unique_name.end())
                    continue;

                add_key_token(key_builder, std::string_view{declaration.name});
                for (std::string_view const name : names->second)
                    add_key_token(key_builder, name);
            }
        }

        for (Import_module_with_alias const& alias_import : core_module->dependencies.alias_imports)
        {
            std::optional<std::uint64_t> const import_fingerprint = get_validation_fingerprint(fingerprints, alias_import.module_name);
            if (!import_fingerprint.has_value())
                return std::nullopt;

            add_key_token(key_builder, std::string_view{alias_import.alias});
            add_key_token(key_builder, import_fingerprint.value());
        }

        std::uint64_t const fingerprint = finish_cache_key(key_builder);
        fingerprints.cache.insert_or_assign(core_module->name, fingerprint);
        return fingerprint;
    }

    // The outcome of a validation that found no errors.
    struct Validation_record
    {
        std::uint64_t fingerprint = 0;
        std::pmr::vector<iris::compiler::Diagnostic> warnings;
    };

    // Modules import more modules in test mode, so each mode has its own file. Otherwise switching
    // between them would validate everything again.
    static std::filesystem::path get_validation_records_file_path(
        Builder const& builder
    )
    {
        return get_hl_build_directory(builder.build_directory_path) / (builder.is_test_mode ? "validation.test.json" : "validation.json");
    }

    static nlohmann::json diagnostic_to_json(iris::compiler::Diagnostic const& diagnostic)
    {
        nlohmann::json json;
        if (diagnostic.file_path.has_value())
            json["file"] = diagnostic.file_path->generic_string();
        json["range"] = { diagnostic.range.start.line, diagnostic.range.start.column, diagnostic.range.end.line, diagnostic.range.end.column };
        json["source"] = static_cast<int>(diagnostic.source);
        json["severity"] = static_cast<int>(diagnostic.severity);
        if (diagnostic.code.has_value())
            json["code"] = static_cast<int>(diagnostic.code.value());
        json["message"] = std::string{diagnostic.message};
        json["data"] = std::string{diagnostic.data};
        return json;
    }

    static iris::compiler::Diagnostic json_to_diagnostic(nlohmann::json const& json)
    {
        iris::compiler::Diagnostic diagnostic;
        if (json.contains("file"))
            diagnostic.file_path = std::filesystem::path{json.at("file").get<std::string>()};
        nlohmann::json const& range = json.at("range");
        diagnostic.range = create_source_range(
            range.at(0).get<std::uint32_t>(),
            range.at(1).get<std::uint32_t>(),
            range.at(2).get<std::uint32_t>(),
            range.at(3).get<std::uint32_t>()
        );
        diagnostic.source = static_cast<iris::compiler::Diagnostic_source>(json.at("source").get<int>());
        diagnostic.severity = static_cast<iris::compiler::Diagnostic_severity>(json.at("severity").get<int>());
        if (json.contains("code"))
            diagnostic.code = static_cast<iris::compiler::Diagnostic_code>(json.at("code").get<int>());
        diagnostic.message = json.at("message").get<std::string>();
        diagnostic.data = json.at("data").get<std::string>();
        return diagnostic;
    }

    static std::map<std::string, Validation_record> read_validation_records(
        std::filesystem::path const& file_path,
        std::uint64_t const parse_identity
    )
    {
        nlohmann::json const json = read_versioned_json(file_path);

        try
        {
            if (!json.contains("parse_identity") || json.at("parse_identity").get<std::uint64_t>() != parse_identity)
                return {};

            std::map<std::string, Validation_record> records;

            for (auto const& [module_name, module_json] : json.at("modules").items())
            {
                Validation_record& record = records[module_name];
                record.fingerprint = module_json.at("fingerprint").get<std::uint64_t>();
                for (nlohmann::json const& warning : module_json.at("warnings"))
                    record.warnings.push_back(json_to_diagnostic(warning));
            }

            return records;
        }
        catch (nlohmann::json::exception const&)
        {
            // Every module is validated again.
            return {};
        }
    }

    static void write_validation_records(
        std::filesystem::path const& file_path,
        std::uint64_t const parse_identity,
        std::map<std::string, Validation_record> const& records
    )
    {
        nlohmann::json modules = nlohmann::json::object();
        for (auto const& [module_name, record] : records)
        {
            nlohmann::json warnings = nlohmann::json::array();
            for (iris::compiler::Diagnostic const& warning : record.warnings)
                warnings.push_back(diagnostic_to_json(warning));

            modules[module_name] = { {"fingerprint", record.fingerprint}, {"warnings", std::move(warnings)} };
        }

        nlohmann::json json;
        json["parse_identity"] = parse_identity;
        json["modules"] = std::move(modules);
        write_versioned_json(file_path, std::move(json));
    }

    static std::pmr::vector<iris::Module const*> filter_empty(
        std::span<iris::Module const> const header_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<iris::Module const*> filtered{output_allocator};
        filtered.reserve(header_modules.size());

        for (iris::Module const& header_module : header_modules)
        {
            if (!header_module.name.empty())
                filtered.push_back(&header_module);
        }

        return filtered;
    }

    Profiler* get_profiler(Builder& builder)
    {
        return builder.use_profiler ? &builder.profiler : nullptr;
    }

    Parallel_options get_parallel_options(
        Builder& builder
    )
    {
        return Parallel_options
        {
            .job_count = builder.job_count,
            .profiler = get_profiler(builder),
        };
    }

    Builder create_builder(
        iris::compiler::Target const& target,
        std::filesystem::path const& build_directory_path,
        std::span<std::filesystem::path const> header_search_paths,
        std::span<std::filesystem::path const> repository_paths,
        iris::compiler::Compilation_options const& compilation_options,
        Builder_options const& builder_options,
        std::pmr::polymorphic_allocator<> output_allocator
    )
    {
        std::pmr::vector<std::filesystem::path> all_header_search_paths{output_allocator};
        all_header_search_paths.reserve(header_search_paths.size() + 1);
        all_header_search_paths.push_back(build_directory_path / "include");
        all_header_search_paths.insert(all_header_search_paths.end(), header_search_paths.begin(), header_search_paths.end());

        std::pmr::vector<std::filesystem::path> all_repository_paths(output_allocator);
        all_repository_paths.reserve(repository_paths.size() + 1);
        all_repository_paths.insert(all_repository_paths.end(), repository_paths.begin(), repository_paths.end());

        if (builder_options.is_test_mode)
        {
            std::filesystem::path const standard_repository_file_path = iris::common::get_standard_repository_file_path();
            auto const location = std::find(all_repository_paths.begin(), all_repository_paths.end(), standard_repository_file_path);
            if (location == all_repository_paths.end())
                all_repository_paths.push_back(standard_repository_file_path);
        }

        return
        {
            .target = target,
            .build_directory_path = build_directory_path,
            .header_search_paths = std::move(all_header_search_paths),
            .repositories = get_repositories(all_repository_paths),
            .compilation_options = compilation_options,
            .profiler = {},
            .use_profiler = true,
            .output_module_json = false,
            .output_llvm_ir = builder_options.output_llvm_ir,
            .is_test_mode = builder_options.is_test_mode,
            .environment_variables = builder_options.environment_variables,
            .track_compiler_binary_identity = builder_options.track_compiler_binary_identity,
            .job_count = resolve_job_count(builder_options.job_count),
        };
    }

    void build_artifact(
        Builder& builder,
        std::filesystem::path const& artifact_file_path
    )
    {
        build_artifacts(builder, { &artifact_file_path, 1 });
    }

    void build_artifacts(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths
    )
    {
        start_timer(get_profiler(builder), "build_artifact");

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        std::filesystem::path const hl_build_directory = get_hl_build_directory(
            builder.build_directory_path
        );
        create_directory_if_it_does_not_exist(hl_build_directory);


        start_timer(get_profiler(builder), "update_build_state");
        builder.build_identity = update_build_state(builder, hl_build_directory, Build_state_scope::Parse_and_codegen);
        end_timer(get_profiler(builder), "update_build_state");

        std::pmr::vector<Artifact> const artifacts = get_sorted_artifacts(
            artifact_file_paths,
            builder.repositories,
            builder.is_test_mode,
            builder.environment_variables,
            output_allocator,
            temporaries_allocator
        );

        std::pmr::vector<std::filesystem::path> const source_file_paths = get_artifacts_source_files(
            artifacts,
            builder.is_test_mode,
            output_allocator,
            temporaries_allocator
        );

        std::pmr::vector<iris::Module> core_modules = parse_source_files_and_cache(
            builder,
            source_file_paths,
            output_allocator,
            temporaries_allocator
        );
        if (builder.is_test_mode)
            core_modules.reserve(core_modules.size() + artifact_file_paths.size());
        std::span<iris::Module const> const non_test_modules = core_modules;

        Test_artifact_modules test_artifacts;
        if (builder.is_test_mode)
        {
            iris::compiler::Compilation_options test_compilation_options = builder.compilation_options;
            test_compilation_options.is_test_mode = true;

            test_artifacts = create_test_artifact_modules(
                builder,
                artifact_file_paths,
                artifacts,
                core_modules,
                test_compilation_options,
                temporaries_allocator
            );
            assert(core_modules.size() + test_artifacts.modules.size() <= core_modules.capacity());
            core_modules.insert(core_modules.end(), test_artifacts.modules.begin(), test_artifacts.modules.end());
        }

        Modules_and_declaration_database modules_and_declaration_database = import_and_export_c_headers(
            builder,
            artifacts,
            core_modules,
            false,
            output_allocator,
            temporaries_allocator
        );
        std::pmr::vector<iris::Module const*> const header_modules = filter_empty(modules_and_declaration_database.header_modules, output_allocator);

        validate_modules_and_exit_if_needed(builder, core_modules, modules_and_declaration_database.declaration_database, temporaries_allocator);

        Compilation_options const& compilation_options = builder.compilation_options;

        LLVM_data llvm_data = initialize_llvm(
            compilation_options
        );

        if (!compile_cpp_and_write_to_bitcode_files(builder, artifacts, llvm_data, compilation_options, temporaries_allocator))
            iris::common::print_message_and_exit(std::format("Failed to compile c++."));

        preprocess_and_compile_modules(
            builder,
            llvm_data,
            header_modules,
            non_test_modules,
            compilation_options,
            false,
            temporaries_allocator
        );

        if (builder.is_test_mode)
        {
            iris::compiler::Compilation_options test_compilation_options = compilation_options;
            test_compilation_options.is_test_mode = true;

            preprocess_and_compile_modules(
                builder,
                llvm_data,
                header_modules,
                core_modules,
                test_compilation_options,
                true,
                temporaries_allocator
            );

            write_test_information_records(test_artifacts);
        }

        std::pmr::vector<iris::compiler::Artifact const*> const artifacts_to_link = get_artifact_pointers(artifacts, temporaries_allocator);
        link_artifacts(
            builder,
            artifacts,
            artifacts_to_link,
            compilation_options.debug,
            false,
            temporaries_allocator
        );

        if (builder.is_test_mode)
        {
            link_artifacts(
                builder,
                artifacts,
                test_artifacts.artifacts_with_tests,
                compilation_options.debug,
                true,
                temporaries_allocator
            );
        }

        if (builder.target.operating_system == "windows")
        {
            copy_dlls(
                builder,
                artifacts,
                builder.build_directory_path / "bin"
            );
        }

        copy_files_from_artifacts(artifacts, builder.build_directory_path, Copy_phase::Build);

        end_timer(get_profiler(builder), "build_artifact");

        print_profiler_timings(get_profiler(builder));
    }

    void validate_only(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::optional<std::string_view> const module_name
    )
    {
        start_timer(get_profiler(builder), "validate_only");

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        std::filesystem::path const hl_build_directory = get_hl_build_directory(
            builder.build_directory_path
        );
        create_directory_if_it_does_not_exist(hl_build_directory);

        builder.build_identity = update_build_state(builder, hl_build_directory, Build_state_scope::Parse_only);

        std::pmr::vector<Artifact> const artifacts = get_sorted_artifacts(
            artifact_file_paths,
            builder.repositories,
            builder.is_test_mode,
            builder.environment_variables,
            output_allocator,
            temporaries_allocator
        );

        std::pmr::vector<std::filesystem::path> const source_file_paths = get_artifacts_source_files(
            artifacts,
            builder.is_test_mode,
            output_allocator,
            temporaries_allocator
        );

        std::pmr::vector<iris::Module> core_modules = parse_source_files_and_cache(
            builder,
            source_file_paths,
            output_allocator,
            temporaries_allocator
        );

        Modules_and_declaration_database modules_and_declaration_database = import_and_export_c_headers(
            builder,
            artifacts,
            core_modules,
            false,
            output_allocator,
            temporaries_allocator
        );

        // The declaration database holds pointers into core_modules, so modules must never be moved.
        std::span<iris::Module const> modules_to_validate = core_modules;
        if (module_name.has_value())
        {
            auto const location = std::find_if(
                core_modules.begin(),
                core_modules.end(),
                [&](iris::Module const& core_module) -> bool { return core_module.name == module_name.value(); }
            );
            if (location == core_modules.end())
                iris::common::print_message_and_exit(std::format("Module '{}' not found.", module_name.value()));

            modules_to_validate = std::span<iris::Module const>{&*location, 1};
        }

        validate_modules_and_exit_if_needed(
            builder,
            modules_to_validate,
            modules_and_declaration_database.declaration_database,
            temporaries_allocator
        );

        end_timer(get_profiler(builder), "validate_only");

        print_profiler_timings(get_profiler(builder));
    }

    void add_artifact_dependencies(
        std::pmr::vector<Artifact>& dependencies,
        Artifact const& artifact,
        std::span<Repository const> repositories,
        Environment_variables const& environment_variables,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        for (iris::compiler::Dependency const& dependency : artifact.dependencies)
        {
            auto const location = std::find_if(
                dependencies.begin(),
                dependencies.end(),
                [&](Artifact const& artifact) -> bool { return artifact.name == dependency.artifact_name; }
            );
            if (location != dependencies.end())
                continue;

            std::optional<std::filesystem::path> const dependency_location = iris::compiler::get_artifact_location(repositories, dependency.artifact_name);
            if (!dependency_location.has_value())
            {
                std::fprintf(stderr, "Error: Could not find dependency '%s'.\n", dependency.artifact_name.c_str());
                continue;
            }

            std::filesystem::path const dependency_configuration_file_path = dependency_location.value();

            Artifact dependency_artifact = iris::compiler::get_artifact(dependency_configuration_file_path, environment_variables);
            
            add_artifact_dependencies(
                dependencies,
                dependency_artifact,
                repositories,
                environment_variables,
                output_allocator,
                temporaries_allocator
            );

            dependencies.push_back(std::move(dependency_artifact));
        }
    }

    std::pmr::vector<Artifact> get_sorted_artifacts(
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Repository const> repositories,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        Environment_variables const environment_variables;
        return get_sorted_artifacts(
            artifact_file_paths,
            repositories,
            is_test_mode,
            environment_variables,
            output_allocator,
            temporaries_allocator
        );
    }

    std::pmr::vector<Artifact> get_sorted_artifacts(
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Repository const> repositories,
        bool const is_test_mode,
        Environment_variables const& environment_variables,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<Artifact> artifacts{temporaries_allocator};

        auto add_required_artifact = [&](std::string_view artifact_name) -> void
        {
            auto const location = std::find_if(
                artifacts.begin(),
                artifacts.end(),
                [&](Artifact const& artifact) -> bool { return artifact.name == artifact_name; }
            );
            if (location != artifacts.end())
                return;

            std::optional<std::filesystem::path> const artifact_file_path = iris::compiler::get_artifact_location(repositories, artifact_name);
            if (!artifact_file_path.has_value())
            {
                std::printf("Error: Could not find dependency '%s'.\n", artifact_name.data());
                return;
            }

            Artifact const artifact = get_artifact(artifact_file_path.value(), environment_variables);

            add_artifact_dependencies(
                artifacts,
                artifact,
                repositories,
                environment_variables,
                output_allocator,
                temporaries_allocator
            );

            artifacts.push_back(artifact);
        };
        
        if (is_test_mode)
        {
            add_required_artifact("C_standard_library");
            add_required_artifact("Cpp_standard_library");
            add_required_artifact("Iris_standard_library");
        }

        for (std::filesystem::path const& artifact_file_path : artifact_file_paths)
        {
            Artifact const artifact = get_artifact(artifact_file_path, environment_variables);
            auto const location = std::find_if(
                artifacts.begin(),
                artifacts.end(),
                [&](Artifact const& current_artifact) -> bool { return current_artifact.name == artifact.name; }
            );
            if (location != artifacts.end())
                continue;

            add_artifact_dependencies(
                artifacts,
                artifact,
                repositories,
                environment_variables,
                output_allocator,
                temporaries_allocator
            );
            
            artifacts.push_back(artifact);
        }

        return std::pmr::vector<Artifact>{std::move(artifacts), output_allocator};
    }

    // Two spellings of the same file give the same identity: '..' is resolved and, on Windows, the
    // casing comes from the file system.
    static std::string get_file_identity(
        std::filesystem::path const& file_path
    )
    {
        std::error_code error_code;
        std::filesystem::path const canonical_path = std::filesystem::weakly_canonical(file_path, error_code);
        if (!error_code)
            return canonical_path.generic_string();

        std::filesystem::path const absolute_path = std::filesystem::absolute(file_path, error_code);
        return (error_code ? file_path : absolute_path).lexically_normal().generic_string();
    }

    // Keeps the first spelling of each file, in order.
    static void remove_duplicate_files(
        std::pmr::vector<std::filesystem::path>& file_paths,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::unordered_set<std::string> seen_files{temporaries_allocator};
        seen_files.reserve(file_paths.size());

        auto const is_duplicate = [&](std::filesystem::path const& file_path) -> bool
        {
            return !seen_files.insert(get_file_identity(file_path)).second;
        };

        file_paths.erase(std::remove_if(file_paths.begin(), file_paths.end(), is_duplicate), file_paths.end());
    }

    std::pmr::vector<std::filesystem::path> get_artifacts_source_files(
        std::span<Artifact const> const artifacts,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::filesystem::path> source_files{temporaries_allocator};

        source_files.push_back(iris::common::get_builtin_module_file_path());

        for (Artifact const& artifact : artifacts)
        {
            std::pmr::vector<std::filesystem::path> artifact_source_files = get_artifact_iris_source_files(
                artifact,
                temporaries_allocator,
                temporaries_allocator
            );

            source_files.insert(source_files.end(), artifact_source_files.begin(), artifact_source_files.end());
        }

        if (is_test_mode)
            source_files.push_back(iris::common::get_json_module_file_path());

        // A file can be listed by several artifacts, for example by one through a glob and by another
        // through a relative path. Each file must become a single module: a second copy would be
        // preprocessed against declarations the first copy already added and come out incomplete.
        remove_duplicate_files(source_files, temporaries_allocator);

        return std::pmr::vector<std::filesystem::path>{std::move(source_files), output_allocator};
    }

    struct C_header_groups
    {
        std::pmr::vector<C_header> c_headers;
        std::pmr::vector<std::pmr::vector<std::filesystem::path>> header_search_paths;
        std::pmr::vector<Import_c_header_source_group const*> source_groups;
    };

    static C_header_groups get_c_headers(
        std::span<iris::compiler::Artifact const> const artifacts,
        std::span<std::filesystem::path const> const builder_header_search_paths,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::filesystem::path const builtin_include_directory = iris::common::get_builtin_include_directory();

        std::pmr::vector<C_header> all_c_headers{temporaries_allocator};
        std::pmr::vector<std::pmr::vector<std::filesystem::path>> all_header_search_paths{temporaries_allocator};
        std::pmr::vector<Import_c_header_source_group const*> all_source_groups{temporaries_allocator};
        
        for (iris::compiler::Artifact const& artifact : artifacts)
        {
            std::filesystem::path const artifact_parent_path = artifact.file_path.parent_path();
            std::pmr::vector<Source_group const*> const c_header_source_groups = get_c_header_source_groups(artifact, temporaries_allocator);

            for (Source_group const* source_group : c_header_source_groups)
            {
                Import_c_header_source_group const& c_header_source_group = std::get<Import_c_header_source_group>(*source_group->data);
                std::span<C_header const> const c_headers = c_header_source_group.c_headers;
                all_c_headers.insert(all_c_headers.end(), c_headers.begin(), c_headers.end());

                std::pmr::vector<std::filesystem::path> header_search_paths{temporaries_allocator};
                header_search_paths.reserve(builder_header_search_paths.size() + c_header_source_group.search_paths.size() + 2);
                header_search_paths.push_back(builtin_include_directory);
                header_search_paths.push_back(artifact_parent_path);
                header_search_paths.insert(header_search_paths.end(), c_header_source_group.search_paths.begin(), c_header_source_group.search_paths.end());
                header_search_paths.insert(header_search_paths.end(), builder_header_search_paths.begin(), builder_header_search_paths.end());

                for (std::size_t index = 0; index < c_headers.size(); ++index)
                {
                    all_header_search_paths.push_back(header_search_paths);
                    all_source_groups.push_back(&c_header_source_group);
                }
            }
        }

        assert(all_c_headers.size() == all_source_groups.size());
        return {
            std::pmr::vector<C_header>{all_c_headers.begin(), all_c_headers.end(), output_allocator},
            std::pmr::vector<std::pmr::vector<std::filesystem::path>>{all_header_search_paths.begin(), all_header_search_paths.end(), output_allocator},
            std::pmr::vector<Import_c_header_source_group const*>{all_source_groups.begin(), all_source_groups.end(), output_allocator},
        };
    }

    static Cache_key_builder create_c_header_cache_key_builder(
        std::uint64_t const parse_identity,
        std::filesystem::path const& header_path,
        iris::c::Options const& options,
        std::span<C_function_lifetime const> const lifetimes
    )
    {
        Cache_key_builder key_builder;

        add_key_token(key_builder, std::string_view{"c_header_cache/v1"});
        add_key_token(key_builder, parse_identity);
        add_key_path_token(key_builder, header_path);
        add_key_token(key_builder, options.target_triple.value_or("<default>"));

        add_key_token(key_builder, std::string_view{"include_directories"});
        for (std::filesystem::path const& include_directory : options.include_directories)
            add_key_path_token(key_builder, include_directory);

        add_key_token(key_builder, std::string_view{"public_prefixes"});
        for (std::pmr::string const& prefix : options.public_prefixes)
            add_key_token(key_builder, std::string_view{prefix});

        add_key_token(key_builder, std::string_view{"remove_prefixes"});
        for (std::pmr::string const& prefix : options.remove_prefixes)
            add_key_token(key_builder, std::string_view{prefix});

        add_key_token(key_builder, options.allow_errors);

        add_key_token(key_builder, std::string_view{"lifetimes"});
        for (C_function_lifetime const& lifetime : lifetimes)
        {
            add_key_token(key_builder, std::string_view{lifetime.function_name});
            for (std::size_t const parameter_index : lifetime.parameter_indices)
                add_key_token(key_builder, std::string_view{std::to_string(parameter_index)});
        }

        return key_builder;
    }

    static std::optional<iris::Module> parse_c_header_and_cache(
        Builder const& builder,
        Task_context& context,
        std::span<std::filesystem::path const> const header_search_paths,
        C_header const& c_header,
        Import_c_header_source_group const& source_group,
        bool const force_allow_errors
    )
    {
        std::filesystem::path const& build_directory_path = builder.build_directory_path;

        std::string_view const header_module_name = c_header.module_name;
        std::string_view const header_filename = c_header.header;

        std::optional<std::filesystem::path> const header_path = iris::compiler::find_c_header_path(header_filename, header_search_paths);
        if (!header_path.has_value())
            iris::common::print_message_and_exit(std::format("Could not find header {}. Please provide its location using --header-search-path.", header_filename));

        std::filesystem::path const header_module_filename = std::format("{}.irisb", header_module_name);
        std::filesystem::path const output_header_module_path = get_hl_build_directory(build_directory_path) / header_module_filename;
        std::filesystem::path const dependency_file_path = get_header_dependency_file_path(get_hl_build_directory(build_directory_path), header_module_name);

        iris::c::Options const options
        {
            .target_triple = std::nullopt,
            .include_directories = header_search_paths,
            .public_prefixes = source_group.public_prefixes,
            .remove_prefixes = source_group.remove_prefixes,
            .allow_errors = force_allow_errors ? true : (c_header.allow_errors.has_value() ? c_header.allow_errors.value() : false),
        };

        Cache_key_builder const key_builder = create_c_header_cache_key_builder(builder.build_identity.parse_identity, header_path.value(), options, c_header.lifetimes);
        std::uint64_t const cache_key = finish_cache_key(key_builder);

        if (std::filesystem::exists(output_header_module_path))
        {
            std::optional<Header_cache_metadata> const metadata = read_header_cache_metadata(dependency_file_path);

            if (metadata.has_value() &&
                metadata->cache_key == cache_key &&
                is_at_or_after_floor(output_header_module_path, builder.build_identity.parse_floor) &&
                are_header_includes_up_to_date(output_header_module_path, metadata.value()))
            {
                std::optional<Module> header_module = iris::binary_serializer::read_module_from_file(output_header_module_path);

                if (!header_module.has_value())
                    iris::common::print_message_and_exit(std::format("Failed to read cached module {}.", output_header_module_path.generic_string()));

                return header_module.value();
            }
        }

        write_task_output(context, "Importing c header \"{}\"\n    output is \"{}\"\n", header_path->generic_string(), output_header_module_path.generic_string());
        if (!options.include_directories.empty())
        {
            write_task_output(context, "    header search paths\n");
            for (std::filesystem::path const& include_directory : options.include_directories)
            {
                write_task_output(context, "    - \"{}\"\n", include_directory.generic_string());
            }
        }

        std::optional<iris::c::Imported_header> imported_header = iris::c::import_header_with_includes(header_module_name, header_path.value(), options, {});
        if (!imported_header.has_value())
            return std::nullopt;

        iris::Module& header_module = imported_header->core_module;

        std::optional<std::string> const lifetime_error = iris::apply_c_function_lifetimes(header_module, c_header.lifetimes);
        if (lifetime_error.has_value())
            iris::common::print_message_and_exit(std::format("{}: {}", header_path->generic_string(), lifetime_error.value()));

        iris::binary_serializer::write_module_to_file(output_header_module_path, header_module, {});

        Header_cache_metadata const metadata
        {
            .cache_key = cache_key,
            .includes = std::move(imported_header->included_files),
        };

        write_header_cache_metadata(
            dependency_file_path,
            header_module_name,
            header_path.value(),
            metadata,
            builder.output_module_json ? std::optional<std::string_view>{key_builder.canonical} : std::nullopt
        );

        if (builder.output_module_json)
        {
            std::filesystem::path const output_module_json_filename = std::format("{}.irisb.json", header_module_name);
            std::filesystem::path const output_module_json_path = get_hl_build_directory(build_directory_path) / output_module_json_filename;
            iris::json::write_module_to_file(output_module_json_path, header_module);
        }

        return std::move(header_module);
    }

    static std::filesystem::path create_output_header_path(
        Builder& builder,
        std::optional<std::filesystem::path> const& output_directory,
        std::string_view const module_name,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::filesystem::path module_path = {};
        std::pmr::vector<std::string_view> const parts = iris::common::split_string(module_name, '.', temporaries_allocator);
        for (std::string_view const part : parts)
            module_path = module_path / part;

        if (output_directory.has_value())
        {
            if (output_directory.value().is_absolute())
                return output_directory.value() / module_path;
            else
                return builder.build_directory_path / output_directory.value() / module_path;
        }

        return (builder.build_directory_path / "include" / module_path).replace_extension(".h");
    }

    static std::pmr::unordered_map<std::pmr::string, std::filesystem::path> create_output_header_paths(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        std::span<iris::Module const> const core_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> output_header_paths{temporaries_allocator};

        for (iris::compiler::Artifact const& artifact : artifacts)
        {
            std::pmr::vector<Source_group const*> const source_groups = get_export_c_header_source_groups(artifact, temporaries_allocator);
            
            for (Source_group const* group : source_groups)
            {
                iris::compiler::Export_c_header_source_group const& export_group = std::get<iris::compiler::Export_c_header_source_group>(group->data.value());
                
                std::pmr::vector<std::filesystem::path> const included_files = iris::compiler::find_included_files(artifact.file_path.parent_path(), group->include, temporaries_allocator, temporaries_allocator);
                
                for (iris::Module const& core_module : core_modules)
                {
                    if (!core_module.source_file_path.has_value())
                        continue;

                    auto const location = std::find(included_files.begin(), included_files.end(), core_module.source_file_path.value());
                    if (location == included_files.end())
                        continue;

                    std::filesystem::path output_header_path = create_output_header_path(builder, export_group.output_directory, core_module.name, temporaries_allocator);
                    output_header_paths.insert(std::make_pair(core_module.name, std::move(output_header_path)));
                }
            }
        }

        return std::pmr::unordered_map<std::pmr::string, std::filesystem::path>{output_header_paths, output_allocator};
    }

    static bool is_c_header_file_up_to_date(
        iris::Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& output_header_paths,
        Module_input_times& input_times
    )
    {
        std::filesystem::path const& output_c_header_path = output_header_paths.at(core_module.name);
        std::filesystem::path const output_cpp_header_path = std::filesystem::path{output_c_header_path}.replace_extension("hpp");

        if (!std::filesystem::exists(output_cpp_header_path))
            return false;

        return is_output_up_to_date(input_times, core_module.name, output_c_header_path);
    }

    static void generate_c_header_file(
        Task_context& context,
        iris::Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& output_header_paths,
        std::filesystem::path const& include_directory,
        iris::Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::filesystem::path const& output_c_header_path = output_header_paths.at(core_module.name);
        std::filesystem::path const output_cpp_header_path = std::filesystem::path{output_c_header_path}.replace_extension("hpp");

        create_directory_if_it_does_not_exist(output_c_header_path.parent_path());

        write_task_output(context, "Generating c header \"{}\"\n", output_c_header_path.generic_string());
        // A declaration that C does not support is an error in the user's code.
        auto const export_header = [&](auto const& create_header)
        {
            try
            {
                return create_header();
            }
            catch (iris::c::Export_error const& error)
            {
                std::optional<Source_position> source_position;
                if (error.source_location.has_value())
                    source_position = error.source_location->range.start;

                Compile_error compile_error{ error.what(), source_position };
                compile_error.file_path = core_module.source_file_path;
                throw compile_error;
            }
        };

        iris::c::Exported_c_header const c_header = export_header([&]() { return iris::c::export_module_as_c_header(core_module, declaration_database, output_header_paths, include_directory, temporaries_allocator, temporaries_allocator); });
        iris::common::write_to_file(output_c_header_path, c_header.content);

        write_task_output(context, "Generating c++ header \"{}\"\n", output_cpp_header_path.generic_string());
        iris::c::Exported_cpp_header const cpp_header = export_header([&]() { return iris::c::export_module_as_cpp_header(core_module, declaration_database, output_c_header_path, include_directory, temporaries_allocator, temporaries_allocator); });
        iris::common::write_to_file(output_cpp_header_path, cpp_header.content);
    }

    enum class Source_file_node_type
    {
        Module = 0,
        Export_c_header,
        Import_c_header,
    };

    struct Source_file_node
    {
        std::string_view module_name;
        Source_file_node_type type;
        std::size_t index;
    };

    struct Source_file_graph_rank_range
    {
        std::size_t start_index;
        std::size_t count;
    };

    struct Source_file_graph
    {
        std::pmr::vector<Source_file_node> nodes;
        std::pmr::vector<Source_file_graph_rank_range> ranks;
    };

    static bool is_c_header_used(
        std::string_view const header_module_name,
        std::span<iris::Module const> const core_modules
    )
    {
        for (std::size_t index = 0; index < core_modules.size(); ++index)
        {
            iris::Module const& core_module = core_modules[index];
            Import_module_with_alias const* const import_module = find_import_module_with_module_name(
                core_module.dependencies,
                header_module_name
            );
            if (import_module != nullptr)
                return true;
        }

        return false;
    }

    Source_file_graph create_source_file_graph(
        std::span<C_header const> const c_headers,
        std::span<iris::Module const> const core_modules,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& output_header_paths,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::unordered_map<std::string_view, std::size_t> module_name_to_node_index;
        std::pmr::vector<Source_file_node> nodes{temporaries_allocator};
        std::unordered_multimap<std::size_t, std::size_t> edges;

        for (std::size_t index = 0; index < c_headers.size(); ++index)
        {
            C_header const& c_header = c_headers[index];
            
            bool const is_used = is_c_header_used(c_header.module_name, core_modules);
            if (!is_used)
                continue;

            Source_file_node const node
            {
                .module_name = c_header.module_name,
                .type = Source_file_node_type::Import_c_header,
                .index = index,
            };
            module_name_to_node_index[c_header.module_name] = nodes.size();
            nodes.push_back(node);
        }

        for (std::size_t index = 0; index < core_modules.size(); ++index)
        {
            iris::Module const& core_module = core_modules[index];

            auto const output_header_path_location = output_header_paths.find(core_module.name);
            Source_file_node_type const node_type = output_header_path_location != output_header_paths.end() ? Source_file_node_type::Export_c_header : Source_file_node_type::Module;

            Source_file_node const node
            {
                .module_name = core_module.name,
                .type = node_type,
                .index = index,
            };
            module_name_to_node_index[core_module.name] = nodes.size();
            nodes.push_back(node);
        }

        for (iris::compiler::C_header const& c_header : c_headers)
        {
            auto const source_node_index_location = module_name_to_node_index.find(c_header.module_name);
            if (source_node_index_location == module_name_to_node_index.end())
                continue;
            std::size_t const source_node_index = source_node_index_location->second;
            for (std::string_view const dependency : c_header.dependencies)
            {
                std::size_t const destination_node_index = module_name_to_node_index.at(dependency);
                edges.insert(std::make_pair(source_node_index, destination_node_index));
            }
        }

        for (iris::Module const& core_module : core_modules)
        {
            std::size_t const source_node_index = module_name_to_node_index.at(core_module.name);
            for (iris::Import_module_with_alias const& import_module : core_module.dependencies.alias_imports)
            {
                // An import of a module that does not exist has no edge. Validation reports it at the import.
                auto const location = module_name_to_node_index.find(import_module.module_name);
                if (location == module_name_to_node_index.end())
                    continue;

                std::size_t const destination_node_index = location->second;
                edges.insert(std::make_pair(source_node_index, destination_node_index));
            }
        }
        
        std::pmr::vector<Source_file_graph_rank_range> ranks{temporaries_allocator};
        std::pmr::vector<std::size_t> sorted_nodes_indices{temporaries_allocator};
        sorted_nodes_indices.reserve(nodes.size());
        
        while (sorted_nodes_indices.size() < nodes.size())
        {
            std::size_t rank_start_index = sorted_nodes_indices.size();
            
            for (std::size_t node_index = 0; node_index < nodes.size(); ++node_index)
            {
                if (!edges.contains(node_index))
                {
                    auto const location = std::find(sorted_nodes_indices.begin(), sorted_nodes_indices.end(), node_index);
                    if (location == sorted_nodes_indices.end())
                        sorted_nodes_indices.push_back(node_index);
                }
            }
            
            if (sorted_nodes_indices.size() == rank_start_index)
            {
                std::pmr::string cycle_modules{temporaries_allocator};
                for (std::size_t node_index = 0; node_index < nodes.size(); ++node_index)
                {
                    if (edges.contains(node_index))
                    {
                        if (!cycle_modules.empty())
                            cycle_modules += ", ";
                        cycle_modules += nodes[node_index].module_name;
                    }
                }
                throw std::runtime_error{ std::format("Circular module dependency detected among: {}", std::string_view{cycle_modules}) };
            }

            for (std::size_t index = rank_start_index; index < sorted_nodes_indices.size(); ++index)
            {
                std::size_t const node_index = sorted_nodes_indices[index];
                std::erase_if(edges, [&](std::pair<std::size_t const, std::size_t> const& edge) -> bool { return edge.second == node_index; });
            }

            ranks.push_back({ .start_index = rank_start_index, .count = sorted_nodes_indices.size() - rank_start_index });
        }
        
        Source_file_graph graph{ .nodes{temporaries_allocator}, .ranks{temporaries_allocator} };
        graph.nodes.resize(sorted_nodes_indices.size());

        for (std::size_t index = 0; index < sorted_nodes_indices.size(); ++index)
        {
            std::size_t node_index = sorted_nodes_indices[index];
            graph.nodes[index] = nodes[node_index];
        }

        graph.ranks = std::move(ranks);

        return graph;
    }

    Modules_and_declaration_database import_and_export_c_headers(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        std::span<iris::Module> const core_modules,
        bool const force_allow_errors,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "import_and_export_c_headers");

        create_directory_if_it_does_not_exist(builder.build_directory_path / "artifacts");

        Declaration_database declaration_database = create_declaration_database();
        fill_default_memory_safety_levels(artifacts, core_modules, declaration_database, temporaries_allocator);

        C_header_groups const c_header_groups = get_c_headers(artifacts, builder.header_search_paths, temporaries_allocator, temporaries_allocator);
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const output_header_paths = create_output_header_paths(builder, artifacts, core_modules, temporaries_allocator, temporaries_allocator);

        Source_file_graph const graph = create_source_file_graph(c_header_groups.c_headers, core_modules, output_header_paths, temporaries_allocator);

        Module_input_times input_times = create_module_input_times(
            get_hl_build_directory(builder.build_directory_path),
            std::span<iris::Module const>{core_modules.data(), core_modules.size()},
            builder.build_identity.codegen_floor,
            temporaries_allocator
        );

        std::pmr::vector<iris::Module> header_modules{output_allocator};
        header_modules.resize(c_header_groups.c_headers.size());

        std::pmr::vector<std::size_t> node_indices_to_process{temporaries_allocator};

        for (Source_file_graph_rank_range const rank : graph.ranks)
        {
            for (std::size_t index = 0; index < rank.count; ++index)
            {
                std::size_t const node_index = rank.start_index + index;
                Source_file_node const node = graph.nodes[node_index];

                if (node.type == Source_file_node_type::Module || node.type == Source_file_node_type::Export_c_header)
                {
                    iris::Module const& core_module = core_modules[node.index];
                    add_declarations(declaration_database, core_module);
                }
            }

            // Checking what is out of date fills the cache in input_times, so it happens before any
            // work is handed to other threads.
            node_indices_to_process.clear();
            for (std::size_t index = 0; index < rank.count; ++index)
            {
                std::size_t const node_index = rank.start_index + index;
                Source_file_node const node = graph.nodes[node_index];

                if (node.type == Source_file_node_type::Export_c_header)
                {
                    iris::Module const& core_module = core_modules[node.index];
                    if (!is_c_header_file_up_to_date(core_module, output_header_paths, input_times))
                        node_indices_to_process.push_back(node_index);
                }
                else if (node.type == Source_file_node_type::Import_c_header)
                {
                    node_indices_to_process.push_back(node_index);
                }
            }

            // Nodes of a rank only depend on earlier ranks, whose declarations are already in the
            // database, so they can run in parallel. The database is only read until the rank ends.
            parallel_for_each(
                get_parallel_options(builder),
                std::span<std::size_t const>{ node_indices_to_process },
                [&](std::size_t const node_index, Task_context& context) -> void
                {
                    // temporaries_allocator may not be safe to share between threads.
                    std::pmr::polymorphic_allocator<> const task_allocator;

                    Source_file_node const node = graph.nodes[node_index];

                    if (node.type == Source_file_node_type::Export_c_header)
                    {
                        iris::Module const& core_module = core_modules[node.index];

                        generate_c_header_file(
                            context,
                            core_module,
                            output_header_paths,
                            builder.build_directory_path / "include",
                            declaration_database,
                            task_allocator
                        );
                    }
                    else if (node.type == Source_file_node_type::Import_c_header)
                    {
                        C_header const& c_header = c_header_groups.c_headers[node.index];
                        std::span<std::filesystem::path const> const header_search_paths = c_header_groups.header_search_paths[node.index];
                        Import_c_header_source_group const& source_group = *c_header_groups.source_groups[node.index];

                        std::chrono::steady_clock::time_point const start_time_point = std::chrono::steady_clock::now();

                        std::optional<iris::Module> header_module = parse_c_header_and_cache(
                            builder,
                            context,
                            header_search_paths,
                            c_header,
                            source_group,
                            force_allow_errors
                        );

                        add_duration(
                            context.profiler,
                            "parse_c_header_and_cache",
                            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_time_point)
                        );

                        // Each node owns its own slot, so tasks never write the same element.
                        if (header_module.has_value())
                            header_modules[node.index] = std::move(header_module.value());
                    }
                }
            );

            for (std::size_t index = 0; index < rank.count; ++index)
            {
                std::size_t const node_index = rank.start_index + index;
                Source_file_node const node = graph.nodes[node_index];

                if (node.type == Source_file_node_type::Import_c_header)
                {
                    iris::Module const& header_module = header_modules[node.index];
                    add_declarations(declaration_database, header_module);
                }
            }
        }

        std::pmr::vector<iris::Module const*> sorted_modules{output_allocator};
        sorted_modules.resize(graph.nodes.size());

        for (std::size_t index = 0; index < graph.nodes.size(); ++index)
        {
            Source_file_node const& node = graph.nodes[index];
            if (node.type == Source_file_node_type::Module || node.type == Source_file_node_type::Export_c_header)
                sorted_modules[index] = &core_modules[node.index];
            else
                sorted_modules[index] = &header_modules[node.index];
        }

        for (iris::Module& core_module : core_modules)
            iris::compiler::add_import_usages(core_module, output_allocator);

        // TODO can be done in parallel but declaration_database.call_instances needs to be guarded...
        for (Module& core_module : core_modules)
        {
            Compilation_scope const module_scope{"processing module", core_module.name};
            process_module(core_module, declaration_database, {.validate=false}, temporaries_allocator);
        }

        end_timer(get_profiler(builder), "import_and_export_c_headers");

        return Modules_and_declaration_database {
            .header_modules = std::move(header_modules),
            .sorted_modules = std::move(sorted_modules),
            .declaration_database = std::move(declaration_database),
        };
    }

    void validate_modules_and_exit_if_needed(
        Builder& builder,
        std::span<iris::Module const> const core_modules,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "validate_modules");

        std::filesystem::path const records_file_path = get_validation_records_file_path(builder);
        std::uint64_t const parse_identity = builder.build_identity.parse_identity;

        std::map<std::string, Validation_record> records = read_validation_records(records_file_path, parse_identity);
        Validation_fingerprints fingerprints = create_validation_fingerprints(get_hl_build_directory(builder.build_directory_path), declaration_database);

        struct Module_to_validate
        {
            iris::Module const* core_module = nullptr;
            std::optional<std::uint64_t> fingerprint;
            std::pmr::vector<iris::compiler::Diagnostic> diagnostics;
        };

        std::pmr::vector<Module_to_validate> modules_to_validate{temporaries_allocator};
        std::pmr::vector<iris::compiler::Diagnostic> all_diagnostics{temporaries_allocator};

        for (iris::Module const& core_module : core_modules)
        {
            std::optional<std::uint64_t> const fingerprint = get_validation_fingerprint(fingerprints, core_module.name);

            auto const record = records.find(std::string{core_module.name});
            if (fingerprint.has_value() && record != records.end() && record->second.fingerprint == fingerprint.value())
            {
                all_diagnostics.insert(all_diagnostics.end(), record->second.warnings.begin(), record->second.warnings.end());
                continue;
            }

            modules_to_validate.push_back(Module_to_validate{ .core_module = &core_module, .fingerprint = fingerprint });
        }

        // Validation only reads the modules and the declaration database, and each task writes its own element.
        parallel_for_each(
            get_parallel_options(builder),
            std::span<Module_to_validate>{ modules_to_validate },
            [&](Module_to_validate& module_to_validate, Task_context&) -> void
            {
                Compilation_scope const module_scope{"validating module", module_to_validate.core_module->name};

                // temporaries_allocator may not be safe to share between threads.
                std::pmr::polymorphic_allocator<> const task_allocator;

                module_to_validate.diagnostics = validate_module_and_instances(
                    *module_to_validate.core_module,
                    declaration_database,
                    task_allocator
                );
            }
        );

        for (Module_to_validate const& module_to_validate : modules_to_validate)
        {
            std::pmr::vector<iris::compiler::Diagnostic> const& diagnostics = module_to_validate.diagnostics;
            all_diagnostics.insert(all_diagnostics.end(), diagnostics.begin(), diagnostics.end());

            bool const contains_errors = std::any_of(
                diagnostics.begin(),
                diagnostics.end(),
                [](iris::compiler::Diagnostic const& diagnostic) -> bool { return diagnostic.severity == Diagnostic_severity::Error; }
            );

            // A module with errors is validated every time.
            std::string const module_name{module_to_validate.core_module->name};
            if (contains_errors || !module_to_validate.fingerprint.has_value())
                records.erase(module_name);
            else
                records.insert_or_assign(module_name, Validation_record{ .fingerprint = module_to_validate.fingerprint.value(), .warnings = diagnostics });
        }

        if (!modules_to_validate.empty())
            write_validation_records(records_file_path, parse_identity, records);

        sort_diagnostics(all_diagnostics);

        // Modules that instantiate the same function constructor report the same errors in its body.
        remove_duplicate_diagnostics(all_diagnostics);

        end_timer(get_profiler(builder), "validate_modules");

        print_diagnostics_and_exit_if_needed(all_diagnostics, temporaries_allocator);
    }

    static bool is_compiled_cpp_up_to_date(
        std::filesystem::path const& output_dependency_file,
        std::filesystem::file_time_type const floor
    )
    {
        if (!std::filesystem::exists(output_dependency_file))
            return false;

        if (!is_at_or_after_floor(output_dependency_file, floor))
            return false;

        std::optional<std::pmr::string> const file_contents = iris::common::get_file_contents(output_dependency_file);
        if (!file_contents.has_value())
            return false;

        std::size_t start_index = 0;
        std::size_t current_index = 0;

        std::pmr::vector<std::string_view> files;

        std::pmr::string const& input = file_contents.value();
        while (current_index < input.size())
        {
            char const current_character = input[current_index];
            if (current_character == '\n')
            {
                std::string_view const view{ &input[start_index], current_index - start_index };
                
                std::size_t end_index = current_index - 1;
                while (end_index > 0)
                {
                    char const end_character = input[end_index];
                    if (std::isalpha(end_character))
                    {
                        files.push_back(std::string_view{&input[start_index], end_index + 1 - start_index});
                        break;
                    }

                    end_index -= 1;
                }

                start_index = current_index;
                while (start_index < input.size())
                {
                    char const start_character = input[start_index];
                    if (std::isalpha(start_character))
                        break;

                    start_index += 1;
                }
            }

            current_index += 1;
        }

        std::filesystem::file_time_type const output_time = std::filesystem::last_write_time(output_dependency_file);

        for (std::string_view const& file_path_string : files)
        {
            std::filesystem::path const file_path = file_path_string;
            if (!std::filesystem::exists(file_path))
                return false;

            std::filesystem::file_time_type const input_time = std::filesystem::last_write_time(file_path);
            if (input_time > output_time)
                return false;
        }

        return true;
    }

    // Test executables link the runner in share/iris/source/tests_main.cpp. Scripts/tests_main_library.cmake
    // prebuilds it for the host, which saves compiling it (and LTO-linking its bitcode) in every
    // test build. It is used only when building for the host, and only if it is at least as new as
    // the source, so that an edited tests_main.cpp is never silently ignored.
    static std::optional<std::filesystem::path> get_prebuilt_tests_main_library(
        Builder const& builder
    )
    {
        if (builder.target.operating_system != "windows" || builder.compilation_options.target_triple.has_value())
            return std::nullopt;

        std::filesystem::path const library_path = iris::common::get_tests_main_library_path(builder.compilation_options.debug);

        std::error_code error_code;
        std::filesystem::file_time_type const library_time = std::filesystem::last_write_time(library_path, error_code);
        if (error_code)
            return std::nullopt;

        std::filesystem::file_time_type const source_time = std::filesystem::last_write_time(iris::common::get_tests_main_file_path(), error_code);
        if (error_code || source_time > library_time)
            return std::nullopt;

        return library_path;
    }

    namespace
    {
        struct Cpp_compile_job
        {
            std::filesystem::path source_file_path;
            std::filesystem::path output_assembly_file;
            std::optional<std::filesystem::path> output_llvm_ir_file;
            std::filesystem::path output_dependency_file;
            std::span<std::pmr::string const> include_directories;
            std::span<std::pmr::string const> additional_flags;
        };

        // Thrown by a task to stop the batch the way the serial loop stopped at the first failure.
        struct Cpp_compile_failed
        {
        };
    }

    bool compile_cpp_and_write_to_bitcode_files(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        LLVM_data& llvm_data,
        Compilation_options const& compilation_options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "compile_cpp_and_write_to_bitcode_files");

        bool const use_objects = builder.compilation_options.output_debug_code_view;
        std::string_view const extension = use_objects ? "obj" : "bc";
        std::filesystem::path const build_directory_path = get_hl_build_directory(builder.build_directory_path);

        bool const use_clang_cl = builder.target.operating_system == "windows";

        // Owns the include directories that the jobs point into, one entry per artifact.
        std::pmr::list<std::pmr::vector<std::pmr::string>> include_directories_per_artifact{temporaries_allocator};

        static std::array<std::pmr::string, 1> const tests_main_additional_flags
        {
            "-std=c++20",
        };

        // Decide what to compile first, serially. It only reads dependency files.
        std::pmr::vector<Cpp_compile_job> jobs{temporaries_allocator};

        for (Artifact const& artifact : artifacts)
        {
            std::pmr::vector<std::filesystem::path> const public_include_directories = get_public_include_directories(artifact, artifacts, temporaries_allocator, temporaries_allocator);
            std::pmr::vector<std::pmr::string> const& public_include_directories_strings = include_directories_per_artifact.emplace_back(
                iris::common::convert_path_to_string(public_include_directories, temporaries_allocator)
            );

            for (Source_group const& group : artifact.sources)
            {
                if (!group.data.has_value() || !std::holds_alternative<Cpp_source_group>(*group.data))
                    continue;

                std::pmr::vector<std::filesystem::path> const source_file_paths = find_included_files(
                    artifact.file_path.parent_path(),
                    group.include,
                    temporaries_allocator,
                    temporaries_allocator
                );

                for (std::filesystem::path const& source_file_path : source_file_paths)
                {
                    std::filesystem::path const output_assembly_file = build_directory_path / std::format("{}.{}.{}", artifact.name, source_file_path.stem().generic_string(), extension);
                    std::filesystem::path const output_llvm_ir_file = build_directory_path / std::format("{}.{}.ll", artifact.name, source_file_path.stem().generic_string());
                    std::filesystem::path const output_dependency_file = build_directory_path / std::format("{}.{}.d", artifact.name, source_file_path.stem().generic_string());

                    if (is_compiled_cpp_up_to_date(output_dependency_file, builder.build_identity.codegen_floor))
                        continue;

                    jobs.push_back(Cpp_compile_job
                    {
                        .source_file_path = source_file_path,
                        .output_assembly_file = output_assembly_file,
                        .output_llvm_ir_file = builder.output_llvm_ir ? std::optional<std::filesystem::path>{output_llvm_ir_file} : std::nullopt,
                        .output_dependency_file = output_dependency_file,
                        .include_directories = public_include_directories_strings,
                        .additional_flags = group.additional_flags,
                    });
                }
            }
        }

        if (builder.is_test_mode && !get_prebuilt_tests_main_library(builder).has_value())
        {
            std::filesystem::path const output_dependency_file = build_directory_path / std::format("iris.tests_main.d");

            if (!is_compiled_cpp_up_to_date(output_dependency_file, builder.build_identity.codegen_floor))
            {
                jobs.push_back(Cpp_compile_job
                {
                    .source_file_path = iris::common::get_tests_main_file_path(),
                    .output_assembly_file = build_directory_path / std::format("iris.tests_main.{}", extension),
                    .output_llvm_ir_file = std::nullopt,
                    .output_dependency_file = output_dependency_file,
                    .include_directories = {},
                    .additional_flags = tests_main_additional_flags,
                });
            }
        }

        std::string const target_triple = llvm_data.target_triple.str();

        // Every clang process has exited by now, so nothing holds the logs open anymore.
        auto const remove_output_logs = [&]() -> void
        {
            for (Cpp_compile_job const& job : jobs)
            {
                std::error_code error_code;
                if (job.output_llvm_ir_file.has_value())
                    std::filesystem::remove(get_compile_cpp_output_log_path(*job.output_llvm_ir_file), error_code);
                std::filesystem::remove(get_compile_cpp_output_log_path(job.output_assembly_file), error_code);
            }
        };

        // Each file is compiled by its own clang process, so the jobs share nothing.
        try
        {
            parallel_for_each(
                get_parallel_options(builder),
                std::span<Cpp_compile_job const>{jobs},
                [&](Cpp_compile_job const& job, Task_context& context) -> void
                {
                    // temporaries_allocator may not be safe to share between threads.
                    std::pmr::polymorphic_allocator<> const task_allocator;

                    auto const compile = [&](std::filesystem::path const& output_file_path, std::optional<std::filesystem::path> const& output_dependency_file_path) -> bool
                    {
                        std::pmr::string output{task_allocator};

                        bool const success = compile_cpp(
                            *llvm_data.clang_data,
                            target_triple,
                            job.source_file_path,
                            output_file_path,
                            output_dependency_file_path,
                            build_directory_path,
                            job.include_directories,
                            job.additional_flags,
                            use_clang_cl,
                            compilation_options.debug,
                            compilation_options.is_optimized,
                            output,
                            task_allocator
                        );

                        write_task_output(context, output);

                        return success;
                    };

                    if (job.output_llvm_ir_file.has_value())
                    {
                        if (!compile(*job.output_llvm_ir_file, std::nullopt))
                            throw Cpp_compile_failed{};
                    }

                    if (!compile(job.output_assembly_file, job.output_dependency_file))
                        throw Cpp_compile_failed{};
                }
            );
        }
        catch (Cpp_compile_failed const&)
        {
            remove_output_logs();
            end_timer(get_profiler(builder), "compile_cpp_and_write_to_bitcode_files");
            return false;
        }

        remove_output_logs();
        end_timer(get_profiler(builder), "compile_cpp_and_write_to_bitcode_files");
        return true;
    }

    static void add_module_dependency(
        iris::Module& core_module,
        std::string_view const module_name,
        std::string_view const alias_name
    )
    {
        if (core_module.name == module_name)
            return;

        auto const location = std::find_if(
            core_module.dependencies.alias_imports.begin(),
            core_module.dependencies.alias_imports.end(),
            [&](iris::Import_module_with_alias const& import_module) -> bool { return import_module.module_name == module_name; }
        );
        if (location != core_module.dependencies.alias_imports.end())
            return;

        core_module.dependencies.alias_imports.push_back({
            .module_name = std::pmr::string{module_name},
            .alias = std::pmr::string{alias_name},
            .usages = {},
            .source_range = std::nullopt,
        });
    }

    std::pmr::vector<iris::Module> parse_source_files_and_cache(
        Builder& builder,
        std::span<std::filesystem::path const> const source_files_paths,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "parse_source_files_and_cache");

        std::pmr::vector<iris::Module> core_modules{output_allocator};
        core_modules.resize(source_files_paths.size(), iris::Module{});

        // Read every module name first. It is cheap, and checking for duplicates before parsing means two
        // tasks never write the same cached module.
        std::pmr::vector<std::pmr::string> module_names{temporaries_allocator};
        module_names.reserve(source_files_paths.size());

        for (std::filesystem::path const& source_file_path : source_files_paths)
        {
            std::optional<std::pmr::string> module_name = iris::parser::read_module_name(source_file_path);
            if (!module_name.has_value())
                iris::common::print_message_and_exit(std::format("Could not read module name of source file {}.", source_file_path.generic_string()));

            module_names.push_back(std::move(module_name.value()));
        }

        // Modules are found and their outputs are written by name, so two files cannot share one.
        {
            std::pmr::unordered_map<std::string_view, std::size_t> module_name_to_index{temporaries_allocator};
            module_name_to_index.reserve(module_names.size());

            for (std::size_t index = 0; index < module_names.size(); ++index)
            {
                auto const [location, inserted] = module_name_to_index.insert(std::make_pair(std::string_view{module_names[index]}, index));
                if (!inserted)
                {
                    iris::common::print_message_and_exit(std::format(
                        "Module '{}' is defined by both \"{}\" and \"{}\".",
                        module_names[index],
                        source_files_paths[location->second].generic_string(),
                        source_files_paths[index].generic_string()
                    ));
                }
            }
        }

        // One entry per file, so tasks never share a vector.
        std::pmr::vector<std::pmr::vector<iris::compiler::Diagnostic>> parser_diagnostics_per_file{temporaries_allocator};
        parser_diagnostics_per_file.resize(source_files_paths.size());

        parallel_for(
            get_parallel_options(builder),
            source_files_paths.size(),
            [&](Task_context& context) -> void
            {
                std::size_t const index = context.index;
                std::filesystem::path const& source_file_path = source_files_paths[index];

                // The caller's allocators may not be safe to share between threads.
                std::pmr::polymorphic_allocator<> const task_allocator;

                std::string_view const module_name = module_names[index];

                std::filesystem::path const output_module_filename = std::format("{}.irisb", module_name);
                std::filesystem::path const output_module_path = get_hl_build_directory(builder.build_directory_path) / output_module_filename;

                if (std::filesystem::exists(output_module_path))
                {
                    if (is_file_newer_than(output_module_path, source_file_path) && is_at_or_after_floor(output_module_path, builder.build_identity.parse_floor))
                    {
                        std::optional<Module> core_module = iris::binary_serializer::read_module_from_file(output_module_path);
                        if (!core_module.has_value())
                            iris::common::print_message_and_exit(std::format("Failed to read cached module {}.", output_module_path.generic_string()));

                        core_modules[index] = std::move(core_module.value());

                        return;
                    }
                }

                std::optional<std::pmr::string> const source_content = iris::common::get_file_contents(source_file_path);
                if (!source_content.has_value())
                    iris::common::print_message_and_exit(std::format("Could not read source file {}.", source_file_path.generic_string()));

                // A tree-sitter parser must not be used by two threads at once, and creating one is cheap.
                iris::parser::Parser parser = iris::parser::create_parser();

                std::pmr::u8string const utf_8_source_content{reinterpret_cast<char8_t const*>(source_content->data()), source_content->size(), task_allocator};
                iris::parser::Parse_tree parse_tree = iris::parser::parse(parser, std::move(utf_8_source_content));

                iris::parser::Parse_node const root = get_root_node(parse_tree);

                {
                    std::pmr::vector<iris::compiler::Diagnostic> file_diagnostics = create_parser_diagnostics(
                        source_file_path,
                        parse_tree,
                        task_allocator,
                        task_allocator
                    );

                    if (!file_diagnostics.empty())
                    {
                        parser_diagnostics_per_file[index] = std::move(file_diagnostics);

                        // Nothing is written to the cache for a file that did not parse.
                        iris::parser::destroy_tree(std::move(parse_tree));
                        iris::parser::destroy_parser(std::move(parser));
                        return;
                    }
                }

                std::optional<iris::Module> core_module = iris::parser::parse_node_to_module(
                    parse_tree,
                    root,
                    source_file_path,
                    task_allocator,
                    task_allocator
                );
                if (!core_module.has_value())
                    iris::common::print_message_and_exit(std::format("Could not parse source file {}.", source_file_path.generic_string()));

                iris::binary_serializer::write_module_to_file(output_module_path, core_module.value(), {});

                if (builder.output_module_json)
                {
                    std::filesystem::path const output_module_json_filename = std::format("{}.irisb.json", module_name);
                    std::filesystem::path const output_module_json_path = get_hl_build_directory(builder.build_directory_path) / output_module_json_filename;
                    iris::json::write_module_to_file(output_module_json_path, core_module.value());
                }

                core_modules[index] = std::move(core_module.value());

                iris::parser::destroy_tree(std::move(parse_tree));
                iris::parser::destroy_parser(std::move(parser));
            }
        );

        std::pmr::vector<iris::compiler::Diagnostic> parser_diagnostics{temporaries_allocator};
        for (std::pmr::vector<iris::compiler::Diagnostic>& file_diagnostics : parser_diagnostics_per_file)
        {
            parser_diagnostics.insert(
                parser_diagnostics.end(),
                std::make_move_iterator(file_diagnostics.begin()),
                std::make_move_iterator(file_diagnostics.end())
            );
        }

        if (!parser_diagnostics.empty())
        {
            sort_diagnostics(parser_diagnostics);
            print_diagnostics_and_exit_if_needed(parser_diagnostics, temporaries_allocator, "Parsing failed.");
        }

        for (iris::Module& core_module : core_modules)
        {
            add_module_dependency(core_module, "iris.builtin", "iris");
            if (builder.is_test_mode && core_module.name != "iris.builtin")
                add_module_dependency(core_module, "iris.json", "iris_json");
        }

        end_timer(get_profiler(builder), "parse_source_files_and_cache");

        return core_modules;
    }

    static std::filesystem::path get_test_executable_path(
        Builder const& builder,
        Artifact const& artifact
    )
    {
        return builder.build_directory_path / "bin" / (artifact.name + ".iris.test");
    }

    static std::filesystem::path get_link_record_file_path(
        Builder const& builder,
        std::filesystem::path const& output_file_path
    )
    {
        return get_hl_build_directory(builder.build_directory_path) / std::format("{}.link.json", output_file_path.filename().generic_string());
    }

    // Identifies which modules the generated test module lists. Their contents are tracked by time.
    static std::uint64_t create_test_information_key(
        std::span<std::filesystem::path const> const source_file_paths,
        std::span<std::pmr::string const> const module_names
    )
    {
        Cache_key_builder key_builder;
        add_key_token(key_builder, std::string_view{"iris_test_information/v1"});

        for (std::size_t index = 0; index < source_file_paths.size(); ++index)
        {
            add_key_path_token(key_builder, source_file_paths[index]);
            add_key_token(key_builder, std::string_view{module_names[index]});
        }

        return finish_cache_key(key_builder);
    }

    void write_test_information_records(
        Test_artifact_modules const& test_artifacts
    )
    {
        for (auto const& [file_path, key] : test_artifacts.records_to_write)
            write_versioned_json(file_path, { {"key", key} });
    }

    // An artifact without tests must not leave a test executable behind, because 'iris test' runs every
    // test executable that it finds.
    static void remove_test_outputs(
        Builder const& builder,
        Artifact const& artifact,
        std::filesystem::path const& output_assembly_file,
        std::filesystem::path const& record_file_path
    )
    {
        std::filesystem::path const executable_file_path = get_link_output_file_path(get_test_executable_path(builder, artifact), Link_type::Executable);

        std::filesystem::path debug_file_path = executable_file_path;
        debug_file_path.replace_extension(".pdb");

        std::filesystem::path llvm_ir_file_path = output_assembly_file;
        llvm_ir_file_path.replace_extension(".ll");

        for (std::filesystem::path const& file_path : { executable_file_path, debug_file_path, output_assembly_file, llvm_ir_file_path, record_file_path, get_link_record_file_path(builder, executable_file_path) })
        {
            std::error_code error_code;
            std::filesystem::remove(file_path, error_code);
            if (error_code)
                iris::common::print_message_and_exit(std::format("Could not remove \"{}\", which belongs to tests that no longer exist: {}", file_path.generic_string(), error_code.message()));
        }
    }

    Test_artifact_modules create_test_artifact_modules(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::span<Artifact const> const artifacts,
        std::span<iris::Module const> const core_modules,
        Compilation_options const& compilation_options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "create_test_artifact_modules");

        bool const use_objects = builder.compilation_options.output_debug_code_view;
        std::string_view const extension = use_objects ? "obj" : "bc";

        Test_artifact_modules output;

        Module_input_times input_times = create_module_input_times(
            get_hl_build_directory(builder.build_directory_path),
            core_modules,
            builder.build_identity.codegen_floor,
            temporaries_allocator
        );

        for (std::filesystem::path const& artifact_file_path : artifact_file_paths)
        {
            auto const artifact_location = std::find_if(artifacts.begin(), artifacts.end(), [&](Artifact const& artifact) -> bool { return artifact.file_path == artifact_file_path; });
            if (artifact_location == artifacts.end())
                continue;

            Artifact const& artifact = *artifact_location;

            std::pmr::vector<std::filesystem::path> const iris_source_files = get_artifact_iris_source_files(
                artifact,
                temporaries_allocator,
                temporaries_allocator
            );

            std::pmr::vector<std::pmr::string> module_names{temporaries_allocator};
            module_names.reserve(iris_source_files.size());

            for (std::filesystem::path const& source_file_path : iris_source_files)
            {
                std::optional<std::pmr::string> module_name = iris::parser::read_module_name(source_file_path);
                if (!module_name.has_value())
                    iris::common::print_message_and_exit(std::format("Could not read module name of source file {}.", source_file_path.generic_string()));

                module_names.push_back(std::move(module_name.value()));
            }

            // The module is compiled in test mode, which adds '.test' to the names of its outputs.
            std::pmr::string const test_module_name = iris::compiler::get_test_module_name(artifact.name);
            std::filesystem::path const build_directory_path = get_bitcode_build_directory(builder.build_directory_path);
            std::filesystem::path const output_assembly_file = build_directory_path / std::format("{}.test.{}", test_module_name, extension);
            std::filesystem::path const record_file_path = build_directory_path / std::format("{}.test.json", test_module_name);
            std::uint64_t const key = create_test_information_key(iris_source_files, module_names);

            // The test module aggregates every module of the artifact, so it is up to date only if
            // its output is newer than the inputs of all of them, dependencies of other artifacts
            // included. The key covers modules that were added or removed.
            nlohmann::json const record = read_versioned_json(record_file_path);
            bool const is_up_to_date =
                record.contains("key") &&
                record["key"] == key &&
                std::all_of(
                    module_names.begin(),
                    module_names.end(),
                    [&](std::pmr::string const& module_name) -> bool { return is_output_up_to_date(input_times, module_name, output_assembly_file); }
                );
            if (is_up_to_date)
            {
                output.artifacts_with_tests.push_back(&artifact);
                continue;
            }

            std::pmr::vector<iris::Module const*> artifact_core_modules;
            artifact_core_modules.reserve(module_names.size());

            for (std::pmr::string const& module_name : module_names)
            {
                auto const location = std::find_if(core_modules.begin(), core_modules.end(), [&](iris::Module const& core_module) -> bool { return core_module.name == module_name; });
                if (location != core_modules.end())
                    artifact_core_modules.push_back(&(*location));
            }

            std::optional<iris::Module> test_module = create_test_module(
                artifact.name,
                artifact_core_modules,
                temporaries_allocator
            );

            if (!test_module.has_value())
            {
                remove_test_outputs(builder, artifact, output_assembly_file, record_file_path);
                continue;
            }

            output.modules.push_back(std::move(test_module.value()));
            output.artifacts_with_tests.push_back(&artifact);
            output.records_to_write.push_back(std::make_pair(record_file_path, key));
        }

        end_timer(get_profiler(builder), "create_test_artifact_modules");

        return output;
    }

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> create_module_name_to_file_path_map(
        Builder const& builder,
        std::span<iris::Module const* const> const header_modules,
        std::span<iris::Module const> const core_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> map{temporaries_allocator};

        auto const insert_entries = [&](std::span<iris::Module const> const elements) -> void {
            for (iris::Module const& core_module : elements)
            {
                std::string_view const module_name = core_module.name;

                std::filesystem::path const module_filename = std::format("{}.irisb", module_name);
                std::filesystem::path const output_module_path = get_hl_build_directory(builder.build_directory_path) / module_filename;

                map.insert(std::make_pair(std::pmr::string{ module_name }, output_module_path));
            }
        };

        for (iris::Module const* const header_module : header_modules)
        {
            std::string_view const module_name = header_module->name;

            std::filesystem::path const module_filename = std::format("{}.irisb", module_name);
            std::filesystem::path const output_module_path = get_hl_build_directory(builder.build_directory_path) / module_filename;

            map.insert(std::make_pair(std::pmr::string{ module_name }, output_module_path));
        }

        for (iris::Module const& core_module : core_modules)
        {
            std::string_view const module_name = core_module.name;

            std::filesystem::path const module_filename = std::format("{}.irisb", module_name);
            std::filesystem::path const output_module_path = get_hl_build_directory(builder.build_directory_path) / module_filename;

            map.insert(std::make_pair(std::pmr::string{ module_name }, output_module_path));
        }

        return std::pmr::unordered_map<std::pmr::string, std::filesystem::path>{std::move(map), output_allocator};
    }

    struct Module_to_compile
    {
        iris::Module const* core_module;
        std::filesystem::path output_assembly_file;
        std::filesystem::path output_llvm_ir_file;
    };

    static std::optional<Module_to_compile> get_module_to_compile_if_out_of_date(
        Builder const& builder,
        iris::Module const& core_module,
        Module_input_times& input_times,
        Compilation_options const& compilation_options,
        bool const is_test_mode
    )
    {
        bool const use_objects = compilation_options.output_debug_code_view;
        std::string_view const extension = use_objects ? "obj" : "bc";
        std::string_view const test_extension = is_test_mode ? ".test" : "";

        std::filesystem::path output_assembly_file = get_bitcode_build_directory(builder.build_directory_path) / std::format("{}{}.{}", core_module.name, test_extension, extension);
        std::filesystem::path output_llvm_ir_file = get_bitcode_build_directory(builder.build_directory_path) / std::format("{}{}.{}", core_module.name, test_extension, "ll");

        if (!builder.output_llvm_ir || std::filesystem::exists(output_llvm_ir_file))
        {
            if (is_output_up_to_date(input_times, core_module.name, output_assembly_file))
            {
                return std::nullopt;
            }
        }

        return Module_to_compile
        {
            .core_module = &core_module,
            .output_assembly_file = std::move(output_assembly_file),
            .output_llvm_ir_file = std::move(output_llvm_ir_file),
        };
    }

    static void compile_and_write_to_bitcode_file(
        Builder const& builder,
        Task_context& context,
        Module_to_compile const& module_to_compile,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& module_name_to_file_path_map,
        std::span<iris::Module const* const> const all_sorted_modules,
        Declaration_database const& declaration_database,
        Lambda_database const& lambda_database,
        Compilation_options const& compilation_options,
        bool const is_test_mode
    )
    {
        iris::Module const& core_module = *module_to_compile.core_module;
        std::filesystem::path const& output_assembly_file = module_to_compile.output_assembly_file;
        std::filesystem::path const& output_llvm_ir_file = module_to_compile.output_llvm_ir_file;

        write_task_output(context, "Compiling '{}'{}\n", core_module.name, is_test_mode ? " tests" : "");
        if (core_module.source_file_path.has_value())
            write_task_output(context, "    input is \"{}\"\n", core_module.source_file_path->generic_string());
        if (builder.output_llvm_ir)
            write_task_output(context, "    output llvm IR is \"{}\"\n", output_llvm_ir_file.generic_string());
        write_task_output(context, "    output is \"{}\"\n", output_assembly_file.generic_string());

        Compilation_scope const module_scope{"compiling module", core_module.name};

        // Every module gets its own LLVM context, clang instance and pass managers. They cannot be
        // shared between threads, and sharing them between modules would let one module's output
        // depend on which modules were compiled before it.
        LLVM_data llvm_data = initialize_llvm(compilation_options);

        std::unique_ptr<llvm::Module> llvm_module = [&]() -> std::unique_ptr<llvm::Module>
        {
            try
            {
                return create_llvm_module(
                    llvm_data,
                    core_module,
                    all_sorted_modules,
                    module_name_to_file_path_map,
                    declaration_database,
                    lambda_database,
                    compilation_options
                );
            }
            catch (Compile_error& error)
            {
                if (!error.file_path.has_value())
                    error.file_path = core_module.source_file_path;
                throw;
            }
        }();

        if (builder.output_llvm_ir)
            iris::compiler::write_llvm_ir_to_file(*llvm_module, output_llvm_ir_file);

        if (compilation_options.output_debug_code_view)
            iris::compiler::write_object_file(llvm_data, *llvm_module, output_assembly_file);
        else
            iris::compiler::write_bitcode_to_file(llvm_data, *llvm_module, output_assembly_file);
    }

    void compile_and_write_to_bitcode_files(
        Builder& builder,
        std::span<iris::Module const> const core_modules,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& module_name_to_file_path_map,
        std::span<iris::Module const* const> const all_sorted_modules,
        Declaration_database const& declaration_database,
        Lambda_database const& lambda_database,
        Compilation_options const& compilation_options,
        bool is_test_mode
    )
    {
        start_timer(get_profiler(builder), "compile_and_write_to_bitcode_files");

        Module_input_times input_times = create_module_input_times(
            get_hl_build_directory(builder.build_directory_path),
            all_sorted_modules,
            builder.build_identity.codegen_floor,
            {}
        );

        // Checking what is out of date fills the cache in input_times, so it happens before any
        // work is handed to other threads.
        std::pmr::vector<Module_to_compile> modules_to_compile;
        modules_to_compile.reserve(core_modules.size());

        for (iris::Module const& core_module : core_modules)
        {
            std::optional<Module_to_compile> module_to_compile = get_module_to_compile_if_out_of_date(
                builder,
                core_module,
                input_times,
                compilation_options,
                is_test_mode
            );

            if (module_to_compile.has_value())
                modules_to_compile.push_back(std::move(module_to_compile.value()));
        }

        parallel_for_each(
            get_parallel_options(builder),
            std::span<Module_to_compile const>{ modules_to_compile },
            [&](Module_to_compile const& module_to_compile, Task_context& context) -> void
            {
                compile_and_write_to_bitcode_file(
                    builder,
                    context,
                    module_to_compile,
                    module_name_to_file_path_map,
                    all_sorted_modules,
                    declaration_database,
                    lambda_database,
                    compilation_options,
                    is_test_mode
                );
            }
        );

        end_timer(get_profiler(builder), "compile_and_write_to_bitcode_files");
    }

    // Preprocessing transforms every module, so it is skipped when no module needs to be compiled.
    void preprocess_and_compile_modules(
        Builder& builder,
        LLVM_data& llvm_data,
        std::span<iris::Module const* const> const header_modules,
        std::span<iris::Module const> const core_modules,
        Compilation_options const& compilation_options,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        {
            std::pmr::vector<iris::Module const*> all_modules{temporaries_allocator};
            all_modules.reserve(header_modules.size() + core_modules.size());
            all_modules.insert(all_modules.end(), header_modules.begin(), header_modules.end());
            for (iris::Module const& core_module : core_modules)
                all_modules.push_back(&core_module);

            Module_input_times input_times = create_module_input_times(
                get_hl_build_directory(builder.build_directory_path),
                all_modules,
                builder.build_identity.codegen_floor,
                temporaries_allocator
            );

            bool const is_any_out_of_date = std::any_of(
                core_modules.begin(),
                core_modules.end(),
                [&](iris::Module const& core_module) -> bool
                {
                    return get_module_to_compile_if_out_of_date(builder, core_module, input_times, compilation_options, is_test_mode).has_value();
                }
            );
            if (!is_any_out_of_date)
                return;
        }

        start_timer(get_profiler(builder), "preprocess_modules");

        iris::compiler::Preprocessed_modules const preprocessed = iris::compiler::preprocess_modules(
            llvm_data,
            header_modules,
            core_modules,
            compilation_options,
            {},
            temporaries_allocator
        );

        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map = create_module_name_to_file_path_map(
            builder,
            header_modules,
            preprocessed.transformed_core_modules,
            {},
            temporaries_allocator
        );

        end_timer(get_profiler(builder), "preprocess_modules");

        compile_and_write_to_bitcode_files(
            builder,
            preprocessed.transformed_core_modules,
            module_name_to_file_path_map,
            preprocessed.sorted_modules,
            preprocessed.declaration_database,
            preprocessed.lambda_database,
            compilation_options,
            is_test_mode
        );
    }

    std::pmr::vector<iris::compiler::Artifact const*> get_artifact_pointers(
        std::span<iris::compiler::Artifact const> const artifacts,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<iris::compiler::Artifact const*> output{output_allocator};
        output.reserve(artifacts.size());

        for (iris::compiler::Artifact const& artifact : artifacts)
            output.push_back(&artifact);

        return output;
    }

    static std::pmr::vector<std::filesystem::path> get_artifact_bitcode_files(
        Builder const& builder,
        Artifact const& artifact,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::filesystem::path> bitcode_files{temporaries_allocator};

        std::filesystem::path const build_directory_path = get_hl_build_directory(builder.build_directory_path);

        std::pmr::vector<std::filesystem::path> const iris_source_files = get_artifact_iris_source_files(
            artifact,
            temporaries_allocator,
            temporaries_allocator
        );

        bool const use_objects = builder.compilation_options.output_debug_code_view;
        std::string_view const extension = use_objects ? "obj" : "bc";
        std::string_view const test_extension = is_test_mode ? ".test" : "";

        for (std::filesystem::path const& source_file_path : iris_source_files)
        {
            std::optional<std::pmr::string> const module_name = iris::parser::read_module_name(source_file_path);
            if (!module_name.has_value())
                iris::common::print_message_and_exit(std::format("Could not read module name of source file {}.", source_file_path.generic_string()));

            std::filesystem::path bitcode_file = build_directory_path / std::format("{}{}.{}", module_name.value(), test_extension, extension);
            bitcode_files.push_back(std::move(bitcode_file));
        }
        
        std::pmr::vector<std::filesystem::path> const cpp_source_files = get_artifact_cpp_source_files(
            artifact,
            temporaries_allocator,
            temporaries_allocator
        );

        for (std::filesystem::path const& source_file_path : cpp_source_files)
        {
            std::filesystem::path bitcode_file = build_directory_path / std::format("{}.{}.{}", artifact.name, source_file_path.stem().generic_string(), extension);
            bitcode_files.push_back(std::move(bitcode_file));
        }

        if (is_test_mode)
        {
            std::optional<std::filesystem::path> prebuilt_tests_main_library = get_prebuilt_tests_main_library(builder);
            std::filesystem::path main_test_file = prebuilt_tests_main_library.has_value() ?
                std::move(prebuilt_tests_main_library.value()) :
                build_directory_path / std::format("iris.tests_main.{}", extension);
            bitcode_files.push_back(std::move(main_test_file));

            std::pmr::string const test_module_name = iris::compiler::get_test_module_name(artifact.name);
            std::filesystem::path generated_test_bitcode_file = build_directory_path / std::format("{}.test.{}", test_module_name, extension);
            bitcode_files.push_back(std::move(generated_test_bitcode_file));
        }

        return bitcode_files;
    }

    struct Artifact_libraries
    {
        std::pmr::vector<std::pmr::string> libraries;
        std::pmr::vector<std::pmr::string> dll_names;
    };

    static void add_dependency_libraries(
        Artifact_libraries& artifact_libraries,
        Artifact const& artifact,
        std::span<Artifact const> const artifacts,
        iris::compiler::Target const& target,
        std::filesystem::path const& build_directory_path,
        bool const is_debug
    )
    {
        if (artifact.info.has_value())
        {
            if (std::holds_alternative<Library_info>(*artifact.info))
            {
                Library_info const& library_info = std::get<Library_info>(*artifact.info);
        
                std::optional<iris::compiler::External_library_info> const external_library = iris::compiler::get_external_library(library_info.external_libraries, target, is_debug, true);
                if (external_library.has_value())
                {
                    for (std::pmr::string const& name : external_library->names)
                        artifact_libraries.libraries.push_back(name);

                    std::pmr::vector<std::string_view> const dll_names = iris::compiler::get_external_library_dlls(library_info.external_libraries, external_library.value().key);
                    for (std::string_view const dll_name : dll_names)
                    {
                        artifact_libraries.dll_names.push_back(std::pmr::string{dll_name});
                    }
                }
            }
        }

        for (Dependency const& dependency : artifact.dependencies)
        {
            auto const location = std::find_if(
                artifacts.begin(),
                artifacts.end(),
                [&](Artifact const& artifact) -> bool { return artifact.name == dependency.artifact_name; }
            );
            if (location == artifacts.end())
                continue;

            if (contains_any_compilable_source(*location))
            {
                std::filesystem::path const output_path = build_directory_path / "lib" / location->name;
                artifact_libraries.libraries.push_back(std::pmr::string{output_path.generic_string()});
            }

            add_dependency_libraries(
                artifact_libraries,
                *location,
                artifacts,
                target,
                build_directory_path,
                is_debug
            );
        }
    }

    static Artifact_libraries get_artifact_libraries_for_linking(
        Artifact const& artifact,
        std::span<Artifact const> const artifacts,
        iris::compiler::Target const& target,
        std::filesystem::path const& build_directory_path,
        bool const is_debug,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        Artifact_libraries artifact_libraries
        {
            .libraries = std::pmr::vector<std::pmr::string>{temporaries_allocator},
            .dll_names = std::pmr::vector<std::pmr::string>{temporaries_allocator}
        };
        
        add_dependency_libraries(
            artifact_libraries,
            artifact,
            artifacts,
            target,
            build_directory_path,
            is_debug
        );

        if (is_test_mode)
        {
            auto const artifact_location = std::find_if(artifacts.begin(), artifacts.end(), [](Artifact const& artifact) -> bool { return artifact.name == "Cpp_standard_library"; });
            if (artifact_location == artifacts.end())
                iris::common::print_message_and_exit("Could not find artifact 'Cpp_standard_library'");

            add_dependency_libraries(
                artifact_libraries,
                *artifact_location,
                artifacts,
                target,
                build_directory_path,
                is_debug
            );
        }

        return
        {
            .libraries = std::pmr::vector<std::pmr::string>{std::move(artifact_libraries.libraries), output_allocator},
            .dll_names = std::pmr::vector<std::pmr::string>{std::move(artifact_libraries.dll_names), output_allocator}
        };
    }

    // Identifies everything that decides what the linker writes. Returns no value when an input cannot
    // be read, and then the output is always linked.
    static std::optional<std::uint64_t> create_link_key(
        Builder const& builder,
        std::span<std::filesystem::path const> const object_file_paths,
        std::span<std::pmr::string const> const libraries,
        std::filesystem::path const& output_file_path,
        Linker_options const& options
    )
    {
        Cache_key_builder key_builder;
        add_key_token(key_builder, std::string_view{"iris_link/v1"});
        add_key_token(key_builder, builder.build_identity.parse_identity);
        add_key_token(key_builder, std::string_view{builder.target.operating_system});
        add_key_token(key_builder, builder.compilation_options.target_triple.value_or("<default>"));
        add_key_path_token(key_builder, output_file_path);
        add_key_token(key_builder, static_cast<std::uint64_t>(options.link_type));
        add_key_token(key_builder, options.debug);
        add_key_token(key_builder, options.entry_point.value_or("<default>"));

        add_key_token(key_builder, static_cast<std::uint64_t>(options.exported_symbols.size()));
        for (std::pmr::string const& exported_symbol : options.exported_symbols)
            add_key_token(key_builder, std::string_view{exported_symbol});

        for (std::filesystem::path const& object_file_path : object_file_paths)
        {
            if (!add_key_file_token(key_builder, object_file_path))
                return std::nullopt;
        }

        for (std::filesystem::path const& input_file_path : get_additional_link_input_files(libraries, options))
        {
            // The linker looks for these in places that only it knows. They are system libraries.
            if (!input_file_path.is_absolute() && !std::filesystem::exists(input_file_path))
                add_key_token(key_builder, input_file_path.generic_string());
            else if (!add_key_file_token(key_builder, input_file_path))
                return std::nullopt;
        }

        return finish_cache_key(key_builder);
    }

    static bool is_link_up_to_date(
        std::filesystem::path const& record_file_path,
        std::uint64_t const key
    )
    {
        nlohmann::json const record = read_versioned_json(record_file_path);
        if (!record.contains("key") || record["key"] != key || !record.contains("outputs") || !record["outputs"].is_object() || record["outputs"].empty())
            return false;

        for (auto const& [output_file_path, output_time] : record["outputs"].items())
        {
            std::error_code error_code;
            std::filesystem::file_time_type const time = std::filesystem::last_write_time(output_file_path, error_code);
            if (error_code || output_time != get_time_ticks(time))
                return false;
        }

        return true;
    }

    static void write_link_record(
        std::filesystem::path const& record_file_path,
        std::uint64_t const key,
        std::filesystem::path const& output_file_path,
        Linker_options const& options
    )
    {
        std::pmr::vector<std::filesystem::path> output_file_paths{ output_file_path };

        // The linker also writes debug information, and an import library if anything is exported.
        if (options.link_type != Link_type::Static_library)
        {
            for (std::string_view const extension : { std::string_view{".pdb"}, std::string_view{".lib"} })
                output_file_paths.push_back(std::filesystem::path{output_file_path}.replace_extension(extension));
        }

        nlohmann::json outputs = nlohmann::json::object();
        for (std::filesystem::path const& file_path : output_file_paths)
        {
            std::error_code error_code;
            std::filesystem::file_time_type const time = std::filesystem::last_write_time(file_path, error_code);
            if (!error_code)
                outputs[file_path.generic_string()] = get_time_ticks(time);
            else if (file_path == output_file_path)
                return;
        }

        write_versioned_json(record_file_path, { {"key", key}, {"outputs", std::move(outputs)} });
    }

    static bool link_if_out_of_date(
        Builder const& builder,
        std::span<std::filesystem::path const> const object_file_paths,
        std::span<std::pmr::string const> const libraries,
        std::filesystem::path const& output,
        Linker_options const& options
    )
    {
        std::filesystem::path const output_file_path = get_link_output_file_path(output, options.link_type);
        std::filesystem::path const record_file_path = get_link_record_file_path(builder, output_file_path);

        // Created before linking, so that an input that changes in the meantime causes another link.
        std::optional<std::uint64_t> const key = create_link_key(builder, object_file_paths, libraries, output_file_path, options);
        if (key.has_value() && is_link_up_to_date(record_file_path, key.value()))
            return true;

        // If linking fails or is interrupted, the output must not count as up to date.
        std::error_code error_code;
        std::filesystem::remove(record_file_path, error_code);

        create_directory_if_it_does_not_exist(output.parent_path());

        bool const result = options.link_type == Link_type::Static_library ?
            iris::compiler::create_static_library(object_file_paths, libraries, output, options) :
            iris::compiler::link(object_file_paths, libraries, output, options);

        if (result && key.has_value())
            write_link_record(record_file_path, key.value(), output_file_path, options);

        return result;
    }

    void link_artifacts(
        Builder& builder,
        std::span<Artifact const> const artifacts,
        std::span<Artifact const* const> const artifacts_to_link,
        bool const debug,
        bool const is_test_mode,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        start_timer(get_profiler(builder), "link_artifacts");

        for (std::size_t index = 0; index < artifacts_to_link.size(); ++index)
        {
            Artifact const& artifact = *artifacts_to_link[index];

            std::pmr::vector<std::filesystem::path> const bitcode_files = get_artifact_bitcode_files(
                builder,
                artifact,
                is_test_mode,
                temporaries_allocator
            );
            if (bitcode_files.empty())
                continue;

            Artifact_libraries const artifact_libraries = get_artifact_libraries_for_linking(
                artifact,
                artifacts,
                builder.target,
                builder.build_directory_path,
                debug,
                is_test_mode,
                temporaries_allocator,
                temporaries_allocator
            );

            if (is_test_mode)
            {
                iris::compiler::Linker_options const linker_options
                {
                    .entry_point = "main",
                    .debug = debug,
                    .link_type = iris::compiler::Link_type::Executable
                };

                std::filesystem::path const output = get_test_executable_path(builder, artifact);

                bool const result = link_if_out_of_date(
                    builder,
                    bitcode_files,
                    artifact_libraries.libraries,
                    output,
                    linker_options
                );
                if (!result)
                    iris::common::print_message_and_exit(std::format("Failed to link executable '{}.test'.", artifact.name));
            }
            else if (artifact.type == Artifact_type::Library)
            {
                iris::compiler::Linker_options const linker_options
                {
                    .entry_point = std::nullopt,
                    .debug = debug,
                    .link_type = iris::compiler::Link_type::Static_library
                };

                std::filesystem::path const output = builder.build_directory_path / "lib" / artifact.name;

                bool const result = link_if_out_of_date(
                    builder,
                    bitcode_files,
                    artifact_libraries.libraries,
                    output,
                    linker_options
                );
                if (!result)
                    iris::common::print_message_and_exit(std::format("Failed to link static library '{}'.", artifact.name));
            }
            else if (artifact.type == Artifact_type::Dynamic_library)
            {
                std::pmr::vector<std::pmr::string> exported_symbols{ temporaries_allocator };
                if (artifact.info.has_value() && std::holds_alternative<iris::compiler::Dynamic_library_info>(*artifact.info))
                    exported_symbols = std::get<iris::compiler::Dynamic_library_info>(*artifact.info).exports;

                iris::compiler::Linker_options const linker_options
                {
                    .entry_point = std::nullopt,
                    .debug = debug,
                    .link_type = iris::compiler::Link_type::Shared_library,
                    .exported_symbols = exported_symbols
                };

                std::filesystem::path const output = builder.build_directory_path / "bin" / artifact.name;

                bool const result = link_if_out_of_date(
                    builder,
                    bitcode_files,
                    artifact_libraries.libraries,
                    output,
                    linker_options
                );
                if (!result)
                    iris::common::print_message_and_exit(std::format("Failed to link dynamic library '{}'.", artifact.name));
            }
            else if (artifact.info.has_value() && std::holds_alternative<iris::compiler::Executable_info>(*artifact.info))
            {
                iris::compiler::Executable_info const& executable_info = std::get<iris::compiler::Executable_info>(*artifact.info);

                iris::compiler::Linker_options const linker_options
                {
                    .entry_point = executable_info.entry_point,
                    .debug = debug,
                    .link_type = iris::compiler::Link_type::Executable
                };

                std::filesystem::path const output = builder.build_directory_path / "bin" / artifact.name;

                bool const result = link_if_out_of_date(
                    builder,
                    bitcode_files,
                    artifact_libraries.libraries,
                    output,
                    linker_options
                );
                if (!result)
                    iris::common::print_message_and_exit(std::format("Failed to link executable '{}'.", artifact.name));
            }
        }

        end_timer(get_profiler(builder), "link_artifacts");
    }

    void copy_dll(
        std::string_view const dll_name,
        std::filesystem::path const& output_directory
    )
    {
        std::filesystem::path const dll_path = dll_name;
        if (!std::filesystem::exists(dll_path))
        {
            std::fprintf(stderr, "Copy dll: could not find dll '%s'.\n", dll_name.data());
            return;
        }

        std::filesystem::path const destination_path = output_directory / dll_path.filename();

        if (std::filesystem::exists(destination_path) && is_file_newer_than(destination_path, dll_path))
            return;

        std::string const source_string = dll_path.generic_string();
        std::string const destination_string = destination_path.generic_string();

        std::filesystem::copy_options const copy_options = std::filesystem::copy_options::update_existing;
        bool const success = std::filesystem::copy_file(dll_path, destination_path, copy_options);
        if (success)
            std::printf("Copy dll: copied '%s' to '%s'.\n", source_string.c_str(), destination_string.c_str());
    }

    void copy_dlls(
        Builder const& builder,
        std::span<Artifact const> const artifacts,
        std::filesystem::path const& output_directory
    )
    {
        create_directory_if_it_does_not_exist(output_directory);

        for (std::size_t artifact_index = 0; artifact_index < artifacts.size(); ++artifact_index)
        {
            Artifact const& artifact = artifacts[artifact_index];

            if (artifact.info.has_value() && std::holds_alternative<Library_info>(artifact.info.value()))
            {
                Library_info const& library_info = std::get<Library_info>(artifact.info.value());

                bool const prefer_debug = builder.compilation_options.debug;
                bool const prefer_dynamic = true;

                std::optional<External_library_info> const external_library_info = get_external_library(
                    library_info.external_libraries,
                    builder.target,
                    prefer_debug,
                    prefer_dynamic
                );

                if (external_library_info.has_value())
                {
                    std::string_view const key = external_library_info.value().key;

                    std::pmr::vector<std::string_view> const external_library_dlls = get_external_library_dlls(
                        library_info.external_libraries,
                        key
                    );

                    for (std::string_view const dll_name : external_library_dlls)
                    {
                        copy_dll(dll_name, output_directory);
                    }
                }
            }
        }
    }

    bool is_file_newer_than(
        std::filesystem::path const& first,
        std::filesystem::path const& second
    )
    {
        std::filesystem::file_time_type first_time = std::filesystem::last_write_time(first);
        std::filesystem::file_time_type second_time = std::filesystem::last_write_time(second);
        return first_time > second_time;
    }

    static void copy_file_if_different(
        std::filesystem::path const& source,
        std::filesystem::path const& destination
    )
    {
        if (std::filesystem::exists(destination) && !is_file_newer_than(source, destination))
            return;

        std::filesystem::path const parent = destination.parent_path();
        if (!parent.empty())
            create_directory_if_it_does_not_exist(parent);

        std::string const source_string = source.generic_string();
        std::string const destination_string = destination.generic_string();
        std::printf("Copy '%s' to '%s'.\n", source_string.c_str(), destination_string.c_str());

        std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing);
    }

    static bool should_copy_in_phase(Copy_when const when, Copy_phase const phase)
    {
        switch (when)
        {
        case Copy_when::Always:
            return true;
        case Copy_when::Build:
            return phase == Copy_phase::Build;
        case Copy_when::Install:
            return phase == Copy_phase::Install;
        }
        return true;
    }

    static void copy_files_from_artifacts(
        std::span<Artifact const> const artifacts,
        std::filesystem::path const& destination_root,
        Copy_phase const phase
    )
    {
        for (Artifact const& artifact : artifacts)
        {
            for (Copy_entry const& entry : artifact.copy_entries)
            {
                if (!should_copy_in_phase(entry.when, phase))
                    continue;

                if (phase == Copy_phase::Install && entry.destination.is_absolute())
                {
                    std::fprintf(stderr, "Install: skipping copy to absolute destination '%s' of artifact '%s'.\n", entry.destination.generic_string().c_str(), artifact.name.c_str());
                    continue;
                }

                std::filesystem::path const destination_base = destination_root / entry.destination;

                if (std::filesystem::is_directory(entry.source))
                {
                    for (auto const& directory_entry : std::filesystem::recursive_directory_iterator(entry.source))
                    {
                        if (!directory_entry.is_regular_file())
                            continue;

                        std::filesystem::path const relative = std::filesystem::relative(directory_entry.path(), entry.source);
                        if (is_copy_excluded(entry, relative.generic_string()))
                            continue;

                        copy_file_if_different(directory_entry.path(), destination_base / relative);
                    }
                }
                else if (std::filesystem::is_regular_file(entry.source))
                {
                    copy_file_if_different(entry.source, destination_base);
                }
            }
        }
    }

    static std::optional<std::filesystem::path> get_installed_binary_name(
        Artifact const& artifact,
        Target const& target
    )
    {
        if (!contains_any_compilable_source(artifact))
            return std::nullopt;

        bool const is_windows = target.operating_system == "windows";

        if (artifact.type == Artifact_type::Dynamic_library)
            return std::filesystem::path{ std::format("{}{}", artifact.name, is_windows ? ".dll" : ".so") };

        if (artifact.info.has_value() && std::holds_alternative<Executable_info>(*artifact.info))
            return std::filesystem::path{ std::format("{}{}", artifact.name, is_windows ? ".exe" : "") };

        return std::nullopt;
    }

    static void write_install_archive(
        std::filesystem::path const& prefix,
        std::filesystem::path const& archive_path
    )
    {
        if (std::filesystem::exists(archive_path))
            std::filesystem::remove(archive_path);
        if (!archive_path.parent_path().empty())
            create_directory_if_it_does_not_exist(archive_path.parent_path());

        std::optional<std::pmr::string> const error = iris::common::create_archive_from_directory(prefix, archive_path);
        if (error.has_value())
            iris::common::print_message_and_exit(std::format("Install: failed to create archive '{}': {}", archive_path.generic_string(), error.value()));

        std::printf("Install: wrote archive '%s'.\n", archive_path.generic_string().c_str());
    }

    static bool is_requested_artifact(
        Artifact const& artifact,
        std::span<std::filesystem::path const> const artifact_file_paths
    )
    {
        std::filesystem::path const artifact_path = std::filesystem::absolute(artifact.file_path).lexically_normal();
        return std::ranges::any_of(artifact_file_paths, [&](std::filesystem::path const& requested_path)
        {
            return std::filesystem::absolute(requested_path).lexically_normal() == artifact_path;
        });
    }

    static std::string_view get_msi_architecture()
    {
        llvm::Triple const triple{llvm::sys::getDefaultTargetTriple()};
        switch (triple.getArch())
        {
        case llvm::Triple::x86_64:
            return "x64";
        case llvm::Triple::aarch64:
            return "Arm64";
        default:
            iris::common::print_message_and_exit(std::format("Install: Windows Installer packages are not supported for target '{}'.", triple.str()));
            return {};
        }
    }

    static void write_install_msi(
        Builder const& builder,
        std::span<Artifact const> const artifacts,
        std::span<std::filesystem::path const> const artifact_file_paths,
        std::filesystem::path const& prefix,
        std::filesystem::path const& msi_path
    )
    {
        if (builder.target.operating_system != "windows")
            iris::common::print_message_and_exit("Install: --msi is only supported when targeting Windows.");

        std::pmr::vector<Artifact const*> requested_artifacts;
        std::pmr::vector<Artifact const*> installer_artifacts;
        for (Artifact const& artifact : artifacts)
        {
            if (!is_requested_artifact(artifact, artifact_file_paths))
                continue;

            requested_artifacts.push_back(&artifact);
            if (artifact.installer.has_value())
                installer_artifacts.push_back(&artifact);
        }

        if (installer_artifacts.size() != 1)
        {
            std::string names;
            for (Artifact const* const artifact : installer_artifacts)
                names += std::format("{}'{}'", names.empty() ? "" : ", ", artifact->name);

            iris::common::print_message_and_exit(
                installer_artifacts.empty()
                    ? std::string{"Install: --msi needs exactly one of the artifacts being installed to have an 'installer' section; none has."}
                    : std::format("Install: --msi needs exactly one of the artifacts being installed to have an 'installer' section; {} have one.", names)
            );
        }

        Artifact const& installer_artifact = *installer_artifacts.front();
        Installer_info const& installer = installer_artifact.installer.value();

        std::pmr::vector<iris::common::Msi_shortcut> shortcuts;
        if (installer.start_menu_shortcut)
        {
            std::size_t executable_count = 0;
            for (Artifact const* const artifact : requested_artifacts)
            {
                if (artifact->info.has_value() && std::holds_alternative<Executable_info>(*artifact->info))
                    ++executable_count;
            }

            for (Artifact const* const artifact : requested_artifacts)
            {
                if (!artifact->info.has_value() || !std::holds_alternative<Executable_info>(*artifact->info))
                    continue;

                std::optional<std::filesystem::path> const binary_name = get_installed_binary_name(*artifact, builder.target);
                if (!binary_name.has_value())
                    continue;

                // A single executable is the product; with several, each keeps its own name.
                shortcuts.push_back(
                    iris::common::Msi_shortcut
                    {
                        .target = std::filesystem::path{"bin"} / binary_name.value(),
                        .name = executable_count == 1 ? installer.product_name : artifact->name,
                    }
                );
            }
        }

        Version const& version = installer_artifact.version;

        iris::common::Msi_package_options const msi_options
        {
            .source_directory = prefix,
            .output_path = msi_path,
            .product_name = installer.product_name,
            .manufacturer = installer.manufacturer,
            .upgrade_code = installer.upgrade_code,
            .product_version = std::pmr::string{std::format("{}.{}.{}", version.major, version.minor, version.patch)},
            .architecture = std::pmr::string{get_msi_architecture()},
            .path_directory = installer.add_to_path ? std::optional<std::filesystem::path>{"bin"} : std::nullopt,
            .shortcuts = std::move(shortcuts),
        };

        std::optional<std::pmr::string> const error = iris::common::create_msi_from_directory(msi_options);
        if (error.has_value())
            iris::common::print_message_and_exit(std::format("Install: failed to create MSI '{}': {}", msi_path.generic_string(), error.value()));

        std::printf("Install: wrote MSI '%s'.\n", msi_path.generic_string().c_str());
    }

    void install_artifacts(
        Builder& builder,
        std::span<std::filesystem::path const> const artifact_file_paths,
        Install_options const& options
    )
    {
        build_artifacts(builder, artifact_file_paths);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        std::pmr::vector<Artifact> const artifacts = get_sorted_artifacts(
            artifact_file_paths,
            builder.repositories,
            false,
            builder.environment_variables,
            output_allocator,
            temporaries_allocator
        );

        if (options.clean && std::filesystem::exists(options.prefix))
            std::filesystem::remove_all(options.prefix);

        std::filesystem::path const built_binary_directory = builder.build_directory_path / "bin";
        std::filesystem::path const installed_binary_directory = options.prefix / "bin";
        create_directory_if_it_does_not_exist(installed_binary_directory);

        for (Artifact const& artifact : artifacts)
        {
            std::optional<std::filesystem::path> const binary_name = get_installed_binary_name(artifact, builder.target);
            if (!binary_name.has_value())
                continue;

            std::filesystem::path const binary_path = built_binary_directory / binary_name.value();
            if (!std::filesystem::exists(binary_path))
                iris::common::print_message_and_exit(std::format("Install: '{}' was not built.", binary_path.generic_string()));

            copy_file_if_different(binary_path, installed_binary_directory / binary_name.value());

            if (options.include_debug_files)
            {
                std::filesystem::path debug_file_name = binary_name.value();
                debug_file_name.replace_extension(".pdb");
                std::filesystem::path const debug_file_path = built_binary_directory / debug_file_name;
                if (std::filesystem::exists(debug_file_path))
                    copy_file_if_different(debug_file_path, installed_binary_directory / debug_file_name);
            }
        }

        if (builder.target.operating_system == "windows")
            copy_dlls(builder, artifacts, installed_binary_directory);

        copy_files_from_artifacts(artifacts, options.prefix, Copy_phase::Install);

        if (options.msi_path.has_value())
            write_install_msi(builder, artifacts, artifact_file_paths, options.prefix, options.msi_path.value());

        if (options.archive_path.has_value())
            write_install_archive(options.prefix, options.archive_path.value());

        std::printf("Install: installed into '%s'.\n", options.prefix.generic_string().c_str());
    }

    void print_struct_layout(
        std::filesystem::path const input_file_path,
        std::string_view const struct_name,
        std::optional<std::string_view> const target_triple
    )
    {
        std::optional<iris::Module> core_module = iris::compiler::read_core_module(input_file_path);
        if (!core_module.has_value())
            iris::common::print_message_and_exit(std::format("Failed to read module of '{}'", input_file_path.generic_string()));

        iris::compiler::Compilation_options const options
        {
            .target_triple = target_triple,
            .is_optimized = false,
            .debug = true,
        };
        iris::compiler::LLVM_data llvm_data = iris::compiler::initialize_llvm(options);

        iris::add_tagged_union_layout_declarations(*core_module);

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, *core_module);

        std::pmr::vector<iris::Module const*> core_modules{ &core_module.value() };
        iris::compiler::Clang_module_data_pointer clang_module_data = iris::compiler::create_clang_module_data(
            *llvm_data.context,
            *llvm_data.clang_data,
            "Iris_clang_module",
            core_modules,
            declaration_database,
            llvm_data.simd_target_info
        );

        iris::compiler::Type_database type_database = iris::compiler::create_type_database(*llvm_data.context);
        type_database.simd_target_info = llvm_data.simd_target_info;
        iris::compiler::add_module_types(type_database, *llvm_data.context, llvm_data.data_layout, *clang_module_data, *core_module);

        std::optional<iris::Struct_layout> const struct_layout = iris::compiler::calculate_struct_layout(llvm_data.data_layout, type_database, core_module->name, struct_name);
        if (!struct_layout.has_value())
        {
            std::puts("<error>");
            return;
        }

        std::stringstream string_stream;
        string_stream << struct_layout.value();
        std::string const output = string_stream.str();
        std::puts(output.c_str());
    }

    void write_compile_commands_json_to_file(
        Builder const& builder,
        std::filesystem::path const& artifact_file_path,
        iris::compiler::Compilation_options const& compilation_options,
        std::filesystem::path const output_file_path
    )
    {
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        std::filesystem::path const build_directory_path = get_hl_build_directory(builder.build_directory_path);
        bool const use_clang_cl = builder.target.operating_system == "windows";
        bool const use_objects = builder.compilation_options.output_debug_code_view;

        std::pmr::vector<Artifact> const artifacts = get_sorted_artifacts(
            { &artifact_file_path, 1 },
            builder.repositories,
            true,
            builder.environment_variables,
            temporaries_allocator,
            temporaries_allocator
        );

        std::pmr::vector<Compile_command> const commands = create_compile_commands(
            artifacts,
            build_directory_path,
            use_clang_cl,
            use_objects,
            temporaries_allocator,
            temporaries_allocator
        );

        write_compile_commands_to_file(commands, output_file_path);
    }

    std::pmr::vector<std::filesystem::path> find_artifact_file_paths(
        std::filesystem::path const& path,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::filesystem::path> found_files{temporaries_allocator};

        std::error_code error;
        std::filesystem::recursive_directory_iterator iterator(
            path,
            std::filesystem::directory_options::skip_permission_denied,
            error
        );
        std::filesystem::recursive_directory_iterator const end{};

        if (error)
        {
            return std::pmr::vector<std::filesystem::path>{std::move(found_files), output_allocator};
        }

        for (; iterator != end; iterator.increment(error))
        {
            if (error)
            {
                error.clear();
                continue;
            }

            std::filesystem::directory_entry const& entry = *iterator;

            if (entry.is_directory(error))
            {
                if (error)
                {
                    error.clear();
                    continue;
                }

                std::string const filename = entry.path().filename().generic_string();
                bool const is_hidden_directory = !filename.empty() && filename[0] == '.';
                if (filename == "build" || is_hidden_directory)
                {
                    iterator.disable_recursion_pending();
                }

                continue;
            }

            if (!entry.is_regular_file(error))
            {
                if (error)
                    error.clear();

                continue;
            }

            if (entry.path().filename().generic_string() == "iris_artifact.json")
            {
                found_files.push_back(entry.path());
            }
        }

        return std::pmr::vector<std::filesystem::path>{std::move(found_files), output_allocator};
    }

    // Extensions accepted for a dependency archive, in lookup order.
    static constexpr std::array<std::string_view, 2> g_dependency_archive_extensions = {".7z", ".zip"};

    static std::optional<std::filesystem::path> find_dependency_archive(
        std::filesystem::path const& storage_path,
        std::string_view const name,
        std::string_view const version
    )
    {
        for (std::string_view const extension : g_dependency_archive_extensions)
        {
            std::filesystem::path const candidate = storage_path / std::format("{}-{}{}", name, version, extension);
            if (std::filesystem::exists(candidate))
                return candidate;
        }

        return std::nullopt;
    }

    void download_dependency(
        Iris_project const& project,
        Project_dependency const& dependency
    )
    {
        std::printf("Downloading dependency '%s'...\n", dependency.name.c_str());

        std::filesystem::path const storage_path = std::filesystem::current_path() / project.dependencies_storage_path;
        std::filesystem::create_directories(storage_path);

        if (std::optional<std::filesystem::path> const existing_archive = find_dependency_archive(storage_path, dependency.name, dependency.version))
        {
            std::printf("Archive already exists: %s\n", existing_archive->generic_string().c_str());
            return;
        }

        // Downloads and git clones are always stored as .zip.
        std::string const archive_name = std::format("{}-{}.zip", dependency.name, dependency.version);
        std::filesystem::path const archive_path = storage_path / archive_name;

        // Branch: git repo vs. direct archive
        if (iris::common::is_git_url(dependency.source_url))
        {
            // git_ref is optional — empty string means "use default branch" (omit --branch)
            std::pmr::string const git_ref = dependency.git_ref.has_value()
                ? *dependency.git_ref
                : "";

            std::optional<std::filesystem::path> const clone_result = iris::common::download_git_repo(
                dependency.source_url,
                git_ref,
                true
            );

            if (!clone_result.has_value())
            {
                iris::common::print_message_and_exit(
                    std::format("Failed to clone '{}': {}", dependency.name, dependency.source_url)
                );
            }

            std::filesystem::path const& cloned_directory = clone_result.value();

            // Remove .git folder
            std::filesystem::path const git_dir = cloned_directory / ".git";
            if (std::filesystem::exists(git_dir))
            {
                std::filesystem::remove_all(git_dir);
            }

            // Create archive
            auto const zip_error = iris::common::create_archive_from_directory(cloned_directory, archive_path);

            // Clean up temp directory
            std::filesystem::remove_all(cloned_directory);

            if (zip_error.has_value())
            {
                std::filesystem::remove_all(cloned_directory);
                iris::common::print_message_and_exit(
                    std::format("Failed to zip '{}': {}", dependency.name, zip_error.value())
                );
            }

            std::printf("Downloaded '%s' (git) -> %s\n", dependency.name.c_str(), archive_path.generic_string().c_str());
        }
        else
        {
            auto const result = iris::common::download_file(dependency.source_url, archive_path);
            if (!result.has_value())
            {
                iris::common::print_message_and_exit(std::format("Failed to download '{}': {}", dependency.name, result.value()));
            }

            std::printf("Downloaded '%s' -> %s\n", dependency.name.c_str(), archive_path.generic_string().c_str());
        }
    }

    void download_dependencies(
        Iris_project const& project,
        std::optional<std::span<Project_dependency const>> const targets
    )
    {
        std::vector<Project_dependency const*> dependencies_to_download;

        if (targets.has_value())
        {
            for (Project_dependency const& dependency : *targets)
                dependencies_to_download.push_back(&dependency);
        }
        else
        {
            for (Project_dependency const& dependency : project.dependencies)
                dependencies_to_download.push_back(&dependency);
        }

        for (Project_dependency const* dependency : dependencies_to_download)
        {
            download_dependency(project, *dependency);
        }
    }

    void build_dependency(
        Iris_project const& project,
        Project_dependency const& dependency
    )
    {
        std::printf("Building dependency '%s'...\n", dependency.name.c_str());

        std::filesystem::path const storage_path = std::filesystem::current_path() / project.dependencies_storage_path;

        std::optional<std::filesystem::path> const archive_path = find_dependency_archive(storage_path, dependency.name, dependency.version);

        if (!archive_path.has_value())
        {
            iris::common::print_message_and_exit(
                std::format(
                    "Archive not found: {}/{}-{} with extension {} or {}. Did you run 'download-dependencies'?",
                    storage_path.generic_string(),
                    dependency.name,
                    dependency.version,
                    g_dependency_archive_extensions[0],
                    g_dependency_archive_extensions[1]
                )
            );
        }

        std::filesystem::path const build_path = std::filesystem::current_path() / project.dependencies_build_path;
        std::filesystem::create_directories(build_path);

        std::filesystem::path const extract_path = build_path / std::format("{}-{}", dependency.name, dependency.version);

        std::optional<std::pmr::string> const extract_error = iris::common::extract_archive(*archive_path, extract_path);

        if (extract_error.has_value())
        {
            // Remove the partial extraction so it is not mistaken for a completed one on the next run.
            std::error_code remove_error;
            std::filesystem::remove_all(extract_path, remove_error);

            iris::common::print_message_and_exit(
                std::format(
                    "Failed to extract '{}': {}",
                    archive_path->generic_string(),
                    extract_error->c_str()
                )
            );
        }

        for (std::string_view const build_command : dependency.build_commands)
        {
            std::printf("Running: %s\n", build_command.data());
            int const exit_code = iris::common::execute_command(extract_path, build_command);
            if (exit_code != 0)
            {
                std::filesystem::path const log_path = extract_path / "build-log.txt";
                iris::common::print_message_and_exit(
                    std::format(
                        "Build command failed for '{}': '{}' (exit code: {}).\nSee log file for details: {}",
                        dependency.name,
                        build_command,
                        exit_code,
                        log_path.generic_string()
                    )
                );
            }
        }

        // Update iris_presets.json
        std::filesystem::path const presets_path = std::filesystem::current_path() / "iris_presets.json";
        auto const existing_presets = try_get_presets(presets_path);

        Environment_variables env_vars;
        if (existing_presets.has_value())
            env_vars = existing_presets->environment_variables;

        std::pmr::string const var_name = std::pmr::string{std::format("{}_root_path", dependency.name)};
        std::filesystem::path const install_path = extract_path / (dependency.install_path.value_or("install"));
        env_vars[var_name] = install_path.generic_string();

        // Write presets
        nlohmann::json presets_json;
        if (existing_presets.has_value())
        {
            presets_json = nlohmann::json::object();
            if (existing_presets->build_directory_path.has_value())
                presets_json["build_directory"] = existing_presets->build_directory_path.value().generic_string();
            presets_json["repository_paths"] = existing_presets->repository_paths;
            presets_json["header_search_paths"] = existing_presets->header_search_paths;
            if (existing_presets->function_contract_options.has_value())
            {
                presets_json["function_contracts"] = (existing_presets->function_contract_options.value() == Contract_options::Disabled) ? "disabled" : "log_error_and_abort";
            }
            if (existing_presets->output_llvm_ir.has_value())
                presets_json["output_llvm_ir"] = existing_presets->output_llvm_ir.value();
            presets_json["environment_variables"] = env_vars;
        }
        else
        {
            presets_json = nlohmann::json::object({{"environment_variables", env_vars}});
        }

        std::string const json_string = presets_json.dump(4);
        iris::common::write_to_file(presets_path, json_string);

        std::printf("Updated %s with %s=%s\n", presets_path.generic_string().c_str(), var_name.c_str(), env_vars.at(var_name).c_str());
    }

    void build_dependencies(
        Iris_project const& project,
        std::optional<std::span<Project_dependency const>> const targets
    )
    {
        std::vector<Project_dependency const*> dependencies_to_build;

        if (targets.has_value())
        {
            for (Project_dependency const& dependency : *targets)
                dependencies_to_build.push_back(&dependency);
        }
        else
        {
            for (Project_dependency const& dependency : project.dependencies)
                dependencies_to_build.push_back(&dependency);
        }

        for (Project_dependency const* dependency : dependencies_to_build)
        {
            build_dependency(project, *dependency);
        }
    }
}
