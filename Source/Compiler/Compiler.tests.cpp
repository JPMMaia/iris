#include <cstdio>
#include <algorithm>
#include <vector>
#include <numeric>
#include <array>
#include <filesystem>
#include <format>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <unordered_map>

#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/PassInstrumentation.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/StandardInstrumentations.h>
#include <llvm/Target/TargetMachine.h>

import iris.binary_serializer;
import iris.core;
import iris.core.declarations;
import iris.core.struct_layout;
import iris.core.types;
import iris.common;
import iris.common.filesystem;
import iris.compiler;
import iris.compiler.artifact;
import iris.compiler.clang_code_generation;
import iris.compiler.clang_data;
import iris.compiler.common;
import iris.compiler.expressions;
import iris.compiler.types;
import iris.json_serializer.operators;
import iris.c_header_converter;
import iris.parser.convertor;
import iris.parser.parse_tree;
import iris.parser.parser;

using iris::json::operators::operator<<;

#include <catch2/catch_all.hpp>

namespace iris
{
  static std::filesystem::path const g_test_source_files_path = std::filesystem::path{ TEST_SOURCE_FILES_PATH };
  static std::filesystem::path const g_standard_library_path = std::filesystem::path{ C_STANDARD_LIBRARY_PATH };
  static std::filesystem::path const g_tests_output_directory_path = std::filesystem::path{ TESTS_OUTPUT_DIRECTORY_PATH };

  std::filesystem::path find_c_header_path(std::string_view const filename)
  {
    std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
    std::optional<std::filesystem::path> const header_path = iris::compiler::find_c_header_path(filename, header_search_directories);
    REQUIRE(header_path.has_value());
    return header_path.value();
  }

  std::filesystem::path import_c_header_and_get_file_path(
    std::string_view const header_name,
    std::string_view const filename
  )
  {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock{mutex};

    std::filesystem::path const input_file_path = find_c_header_path(filename);
    std::filesystem::path const output_file_path = (g_standard_library_path / filename).replace_extension(".irisb");

    // A file left by an earlier build may be in an older binary module format, so each header is
    // imported again once per run rather than trusting a file that already exists.
    static std::set<std::filesystem::path> imported_file_paths;
    if (imported_file_paths.contains(output_file_path))
      return output_file_path;

    if (!std::filesystem::exists(output_file_path.parent_path()))
      std::filesystem::create_directories(output_file_path.parent_path());

    std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
    iris::c::Options const options = {
      .include_directories = header_search_directories,
    };
    std::optional<iris::Module> const header_module = iris::c::import_header_and_write_to_file(
      header_name,
      input_file_path,
      output_file_path,
      options
    );
    REQUIRE(header_module.has_value());

    imported_file_paths.insert(output_file_path);
    return output_file_path;
  }

  std::filesystem::path create_and_import_c_header(
    std::string_view const header_content,
    std::string_view const header_filename,
    std::string_view const header_module_filename,
    std::string_view const header_module_name,
    std::filesystem::path const output_directory
  )
  {
    std::filesystem::path const header_file_path = output_directory / header_filename;
    iris::common::write_to_file(header_file_path, header_content);

    std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
    iris::c::Options const options = {
      .include_directories = header_search_directories,
    };
    std::filesystem::path const header_module_file_path = output_directory / header_module_filename;
    std::optional<iris::Module> const header_module = iris::c::import_header_and_write_to_file(header_module_name, header_file_path, header_module_file_path, options);
    REQUIRE(header_module.has_value());

    return header_module_file_path;
  }

  std::filesystem::path parse_and_get_file_path(
    std::filesystem::path const& source_file_path
  )
  {
    std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(
        source_file_path,
        {},
        {}
    );
    REQUIRE(core_module.has_value());

    std::filesystem::path const output_file_path = g_tests_output_directory_path / std::format("{}.irisb", core_module.value().name);
    if (!std::filesystem::exists(output_file_path.parent_path()))
      std::filesystem::create_directories(output_file_path.parent_path());

    iris::binary_serializer::write_module_to_file(output_file_path, core_module.value(), {});

    return output_file_path;
  }

  std::string_view exclude_header(std::string_view const llvm_ir)
  {
    std::size_t current_index = 0;

    std::size_t const location = llvm_ir.find("\n\n", current_index);
    if (location == std::string_view::npos)
      return "";

    current_index = location + 1;
    return llvm_ir.substr(current_index, llvm_ir.size());
  }

  std::optional<std::string_view> find_metadata_id_for_file(
    std::string_view const llvm_ir,
    std::string_view const filename
  )
  {
    std::string const token = std::format("= !DIFile(filename: \"{}\"", filename);
    std::size_t const location = llvm_ir.find(token);
    if (location == std::string_view::npos)
      return std::nullopt;

    std::size_t const line_start = llvm_ir.rfind('\n', location);
    if (line_start == std::string_view::npos)
      return std::nullopt;

    std::size_t const id_start = line_start + 1;
    std::size_t const id_end = llvm_ir.find(' ', id_start);
    if (id_end == std::string_view::npos || id_end <= id_start)
      return std::nullopt;

    return llvm_ir.substr(id_start, id_end - id_start);
  }

  struct Test_options
  {
    bool debug = false;
    std::string_view target_triple = "x86_64-pc-linux-gnu";
    std::optional<std::string_view> target_cpu = std::nullopt;
    std::optional<std::string_view> target_features = std::nullopt;
    iris::compiler::Contract_options contract_options = iris::compiler::Contract_options::Log_error_and_abort;
    bool enable_bounds_checks = false;
    bool enable_decimal_overflow_checks = false;
    bool enable_optional_checks = true;
    bool enable_tagged_union_checks = true;
    bool is_test_mode = false;
    // Compiles with the O2 pipeline that optimized builds use (create_llvm_module runs it).
    bool is_optimized = false;
  };

  static void add_test_mode_dependencies(
    iris::Module& core_module,
    std::pmr::unordered_map<std::pmr::string, std::filesystem::path>& module_name_to_file_path_map
  )
  {
    module_name_to_file_path_map.emplace("c.inttypes", import_c_header_and_get_file_path("c.inttypes", "inttypes.h"));
    module_name_to_file_path_map.emplace("c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h"));
    module_name_to_file_path_map.emplace("c.string", import_c_header_and_get_file_path("c.string", "string.h"));
    module_name_to_file_path_map.emplace("iris.json", parse_and_get_file_path(iris::common::get_json_module_file_path()));
    core_module.dependencies.alias_imports.push_back({"iris.json", "iris_json"});
  }

  std::string create_llvm_ir_body(
    std::string_view const input_file,
    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> module_name_to_file_path_map,
    Test_options const test_options = {}
  )
  {
    std::filesystem::path const input_file_path = g_test_source_files_path / input_file;
    std::optional<std::pmr::u8string> input_content = iris::common::get_file_utf8_contents(input_file_path);
    REQUIRE(input_content.has_value());

    iris::parser::Parser parser = iris::parser::create_parser();

    iris::parser::Parse_tree parse_tree = iris::parser::parse(parser, std::move(input_content.value()));

    iris::parser::Parse_node const root = get_root_node(parse_tree);

    std::optional<iris::Module> core_module = iris::parser::parse_node_to_module(
      parse_tree,
      root,
      input_file_path,
      {},
      {}
    );
    REQUIRE(core_module.has_value());

    if (test_options.is_test_mode)
      add_test_mode_dependencies(core_module.value(), module_name_to_file_path_map);

    iris::compiler::Compilation_options const compilation_options
    {
      .target_triple = test_options.target_triple,
      .target_cpu = test_options.target_cpu,
      .target_features = test_options.target_features,
      .is_optimized = test_options.is_optimized,
      .debug = test_options.debug,
      .contract_options = test_options.contract_options,
      .enable_bounds_checks = test_options.enable_bounds_checks,
      .enable_decimal_overflow_checks = test_options.enable_decimal_overflow_checks,
      .enable_optional_checks = test_options.enable_optional_checks,
      .enable_tagged_union_checks = test_options.enable_tagged_union_checks,
      .is_test_mode = test_options.is_test_mode,
    };

    iris::compiler::LLVM_data llvm_data = iris::compiler::initialize_llvm(compilation_options);

    // Read header/dependency modules from the file-path map.
    std::pmr::vector<iris::Module> core_modules;
    core_modules.reserve(module_name_to_file_path_map.size());
    iris::compiler::add_builtin_module(core_modules);
    
    std::pmr::vector<iris::Module> header_modules;
    header_modules.reserve(module_name_to_file_path_map.size());
    
    for (auto const& [name, path] : module_name_to_file_path_map)
    {
      std::optional<iris::Module> dependency = iris::compiler::read_core_module(path);
      if (dependency.has_value())
      {
        if (path.extension().generic_string() == ".h")
          header_modules.push_back(std::move(dependency.value()));
        else
          core_modules.push_back(std::move(dependency.value()));
      }
    }
    core_modules.push_back(core_module.value());

    std::pmr::vector<iris::Module const*> header_module_pointers;
    header_module_pointers.reserve(header_modules.size());
    for (iris::Module const& header_module : header_modules)
      header_module_pointers.push_back(&header_module);

    iris::compiler::Preprocessed_modules preprocessed = iris::compiler::preprocess_modules(
      llvm_data,
      header_module_pointers,
      core_modules,
      compilation_options,
      {},
      {}
    );

    auto const transformed_location = std::find_if(
      preprocessed.transformed_core_modules.begin(),
      preprocessed.transformed_core_modules.end(),
      [&](iris::Module const& transformed) -> bool { return transformed.name == core_module->name; }
    );
    REQUIRE(transformed_location != preprocessed.transformed_core_modules.end());
    iris::Module const& transformed_core_module = *transformed_location;

    std::unique_ptr<llvm::Module> llvm_module = iris::compiler::create_llvm_module(
      llvm_data,
      transformed_core_module,
      preprocessed.sorted_modules,
      module_name_to_file_path_map,
      preprocessed.declaration_database,
      preprocessed.lambda_database,
      compilation_options
    );

    std::string const llvm_ir = iris::compiler::to_string(*llvm_module);

    iris::parser::destroy_tree(std::move(parse_tree));
    iris::parser::destroy_parser(std::move(parser));

    return std::string{exclude_header(llvm_ir)};
  }

  void test_create_llvm_module(
    std::string_view const input_file,
    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> module_name_to_file_path_map,
    std::string_view const expected_llvm_ir,
    Test_options const test_options = {}
  )
  {
    std::string const llvm_ir_body = create_llvm_ir_body(
      input_file,
      std::move(module_name_to_file_path_map),
      test_options
    );

    CHECK(llvm_ir_body == expected_llvm_ir);
  }

  // Renames the function itself, every local value and every label in order of first appearance,
  // drops comments (the `; preds = ...` padding depends on the original label lengths) and masks
  // what depends on names rather than on the code: attribute group numbers and the lengths of error
  // messages, which embed the module name and source path.
  static std::string canonicalize_function_definition(std::string definition, std::string_view const function_name)
  {
    std::string const name_token = std::format("@{}(", function_name);
    std::size_t const own_name_location = definition.find(name_token);
    if (own_name_location != std::string::npos)
      definition.replace(own_name_location, name_token.size(), "@function(");

    definition = std::regex_replace(definition, std::regex{ R"re([ \t]*;[^\n"]*)re" }, "");
    definition = std::regex_replace(definition, std::regex{ R"re(#[0-9]+)re" }, "#attributes");
    definition = std::regex_replace(definition, std::regex{ R"re((@iris_error_string[.0-9]*, i64 )[0-9]+)re" }, "$1N");

    std::regex const local_pattern{ R"re(%("[^"]*"|[-a-zA-Z$._0-9]+))re" };
    std::regex const label_pattern{ R"re((^|\n)([-a-zA-Z$._0-9]+):)re" };

    std::unordered_map<std::string, std::string> renames;
    auto const get_rename = [&](std::string const& name) -> std::string
    {
      auto const location = renames.find(name);
      if (location != renames.end())
        return location->second;

      std::string rename = std::format("v{}", renames.size());
      renames.emplace(name, rename);
      return rename;
    };

    // Labels first, in block order, so that a branch to a later block and the block agree.
    for (auto iterator = std::sregex_iterator(definition.begin(), definition.end(), label_pattern); iterator != std::sregex_iterator(); ++iterator)
      get_rename((*iterator)[2].str());

    std::string output;
    std::size_t previous = 0;
    for (auto iterator = std::sregex_iterator(definition.begin(), definition.end(), local_pattern); iterator != std::sregex_iterator(); ++iterator)
    {
      std::string const name = (*iterator)[1].str();
      std::string const unquoted = name.starts_with('"') ? name.substr(1, name.size() - 2) : name;

      output.append(definition, previous, static_cast<std::size_t>(iterator->position()) - previous);
      output += "%";
      output += get_rename(unquoted);
      previous = static_cast<std::size_t>(iterator->position() + iterator->length());
    }
    output.append(definition, previous);

    std::string relabeled;
    previous = 0;
    for (auto iterator = std::sregex_iterator(output.begin(), output.end(), label_pattern); iterator != std::sregex_iterator(); ++iterator)
    {
      relabeled.append(output, previous, static_cast<std::size_t>(iterator->position()) - previous);
      relabeled += (*iterator)[1].str();
      relabeled += get_rename((*iterator)[2].str());
      relabeled += ":";
      previous = static_cast<std::size_t>(iterator->position() + iterator->length());
    }
    relabeled.append(output, previous);

    return relabeled;
  }

  // The definition of `@<function_name>` in `llvm_ir`, from `define` to its closing brace.
  static std::optional<std::string> get_function_definition(
    std::string_view const llvm_ir,
    std::string_view const function_name
  )
  {
    std::size_t const name_location = llvm_ir.find(std::format("@{}(", function_name));
    if (name_location == std::string_view::npos)
      return std::nullopt;

    std::size_t const start = llvm_ir.rfind("define ", name_location);
    std::size_t const end = llvm_ir.find("\n}\n", name_location);
    if (start == std::string_view::npos || end == std::string_view::npos)
      return std::nullopt;

    return std::string{ llvm_ir.substr(start, end + 2 - start) };
  }

  // True when the two definitions are the same code: equal after canonicalization, allowing the phi
  // instructions at the start of each block to appear in any order. That order follows the order in
  // which the source declared its variables, which says nothing about the code.
  static bool are_same_function_code(
    std::string const& left_definition,
    std::string_view const left_function_name,
    std::string const& right_definition,
    std::string_view const right_function_name
  )
  {
    std::string const right = canonicalize_function_definition(right_definition, right_function_name);

    std::vector<std::string> lines;
    {
      std::size_t start = 0;
      while (start <= left_definition.size())
      {
        std::size_t const end = left_definition.find('\n', start);
        lines.push_back(left_definition.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos)
          break;
        start = end + 1;
      }
    }

    // Each run of two or more phis is a group whose order is free.
    std::regex const phi_pattern{ R"re(^\s*%\S+ = phi )re" };
    std::vector<std::pair<std::size_t, std::size_t>> groups;
    for (std::size_t index = 0; index < lines.size();)
    {
      std::size_t end = index;
      while (end < lines.size() && std::regex_search(lines[end], phi_pattern))
        end += 1;

      if (end - index > 1)
        groups.emplace_back(index, end);

      index = end == index ? index + 1 : end;
    }

    // Try every combination of orders, group by group, like an odometer. Groups are small.
    std::vector<std::vector<std::size_t>> orders;
    for (auto const& [begin, end] : groups)
    {
      std::vector<std::size_t> order(end - begin);
      std::iota(order.begin(), order.end(), std::size_t{ 0 });
      orders.push_back(std::move(order));
    }

    for (std::size_t attempt = 0; attempt < 100000; ++attempt)
    {
      std::vector<std::string> candidate = lines;
      for (std::size_t group_index = 0; group_index < groups.size(); ++group_index)
      {
        auto const [begin, end] = groups[group_index];
        for (std::size_t offset = 0; offset < end - begin; ++offset)
          candidate[begin + offset] = lines[begin + orders[group_index][offset]];
      }

      std::string joined;
      for (std::size_t index = 0; index < candidate.size(); ++index)
      {
        if (index > 0)
          joined += '\n';
        joined += candidate[index];
      }

      if (canonicalize_function_definition(joined, left_function_name) == right)
        return true;

      std::size_t group_index = 0;
      while (group_index < orders.size() && !std::next_permutation(orders[group_index].begin(), orders[group_index].end()))
        group_index += 1;

      if (group_index == orders.size())
        return false;
    }

    return false;
  }

  static std::uint32_t get_simd_preferred_vector_bits(
    std::string_view const target_triple,
    std::optional<std::string_view> const target_cpu,
    std::optional<std::string_view> const target_features = std::nullopt
  )
  {
    iris::compiler::Compilation_options const compilation_options
    {
      .target_triple = target_triple,
      .target_cpu = target_cpu,
      .target_features = target_features,
    };

    iris::compiler::LLVM_data const llvm_data = iris::compiler::initialize_llvm(compilation_options);
    return llvm_data.simd_target_info.preferred_vector_bits;
  }

  TEST_CASE("Simd preferred vector width follows the target CPU", "[Simd]")
  {
    // The default CPU stays generic: SSE2 on x86-64.
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-linux-gnu", std::nullopt) == 128);
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-windows-msvc", std::nullopt) == 128);
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-linux-gnu", "x86-64-v3") == 256);
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-linux-gnu", std::nullopt, "+avx2") == 256);
    // Skylake prefers 256-bit vectors even though it has AVX-512 registers.
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-linux-gnu", "skylake-avx512") == 256);
    CHECK(get_simd_preferred_vector_bits("x86_64-pc-linux-gnu", "znver4") == 512);
  }

  TEST_CASE("Compile Simd type", "[LLVM_IR][Simd]")
  {
    char const* const input_file = "simd_type.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define <4 x float> @Simd_type_pass_through(<4 x float> noundef %"arguments[0].a", <4 x i32> noundef %"arguments[1].b", i8 noundef %"arguments[2].c", i8 noundef %"arguments[3].d") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x i32>, align 16
  %c = alloca <4 x i1>, align 1
  %d = alloca <4 x i1>, align 1
  %e = alloca <4 x float>, align 16
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x i32> %"arguments[1].b", ptr %b, align 16
  %0 = trunc i8 %"arguments[2].c" to i4
  %1 = bitcast i4 %0 to <4 x i1>
  store <4 x i1> %1, ptr %c, align 1
  %2 = trunc i8 %"arguments[3].d" to i4
  %3 = bitcast i4 %2 to <4 x i1>
  store <4 x i1> %3, ptr %d, align 1
  %4 = load <4 x float>, ptr %a, align 16
  store <4 x float> %4, ptr %e, align 16
  %5 = load <4 x float>, ptr %e, align 16
  ret <4 x float> %5
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Simd arithmetic", "[LLVM_IR][Simd]")
  {
    char const* const input_file = "simd_arithmetic.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@iris_error_string = private unnamed_addr constant [87 x i8] c"simd_arithmetic.iris:36:5: Out-of-bounds Simd lane access in 'Simd_arithmetic.lanes'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [88 x i8] c"simd_arithmetic.iris:36:12: Out-of-bounds Simd lane access in 'Simd_arithmetic.lanes'!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [88 x i8] c"simd_arithmetic.iris:37:12: Out-of-bounds Simd lane access in 'Simd_arithmetic.lanes'!\0A\00"

; Function Attrs: convergent
define <4 x float> @Simd_arithmetic_add(<4 x float> noundef %"arguments[0].a", <4 x float> noundef %"arguments[1].b") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x float>, align 16
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x float> %"arguments[1].b", ptr %b, align 16
  %0 = load <4 x float>, ptr %a, align 16
  %1 = load <4 x float>, ptr %b, align 16
  %2 = fadd <4 x float> %0, %1
  ret <4 x float> %2
}

; Function Attrs: convergent
define <4 x float> @Simd_arithmetic_scale_and_offset(<4 x float> noundef %"arguments[0].a", float noundef %"arguments[1].factor") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %factor = alloca float, align 4
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store float %"arguments[1].factor", ptr %factor, align 4
  %0 = load <4 x float>, ptr %a, align 16
  %1 = load float, ptr %factor, align 4
  %.splatinsert = insertelement <4 x float> poison, float %1, i64 0
  %.splat = shufflevector <4 x float> %.splatinsert, <4 x float> poison, <4 x i32> zeroinitializer
  %2 = fmul <4 x float> %0, %.splat
  %3 = fadd <4 x float> %2, splat (float 1.000000e+00)
  %4 = load <4 x float>, ptr %a, align 16
  %5 = fneg <4 x float> %4
  %6 = fsub <4 x float> %3, %5
  ret <4 x float> %6
}

; Function Attrs: convergent
define <4 x i32> @Simd_arithmetic_integer_operations(<4 x i32> noundef %"arguments[0].a", <4 x i32> noundef %"arguments[1].b") #0 {
entry:
  %a = alloca <4 x i32>, align 16
  %b = alloca <4 x i32>, align 16
  %c = alloca <4 x i32>, align 16
  store <4 x i32> %"arguments[0].a", ptr %a, align 16
  store <4 x i32> %"arguments[1].b", ptr %b, align 16
  %0 = load <4 x i32>, ptr %a, align 16
  %1 = load <4 x i32>, ptr %b, align 16
  %2 = sdiv <4 x i32> %0, %1
  %3 = load <4 x i32>, ptr %b, align 16
  %4 = srem <4 x i32> %2, %3
  store <4 x i32> %4, ptr %c, align 16
  %5 = load <4 x i32>, ptr %c, align 16
  %6 = load <4 x i32>, ptr %a, align 16
  %7 = shl <4 x i32> %6, splat (i32 1)
  %8 = add <4 x i32> %5, %7
  store <4 x i32> %8, ptr %c, align 16
  %9 = load <4 x i32>, ptr %c, align 16
  %10 = mul <4 x i32> %9, splat (i32 3)
  store <4 x i32> %10, ptr %c, align 16
  %11 = load <4 x i32>, ptr %c, align 16
  %12 = ashr <4 x i32> %11, splat (i32 2)
  %13 = load <4 x i32>, ptr %b, align 16
  %14 = xor <4 x i32> %13, splat (i32 -1)
  %15 = and <4 x i32> %12, %14
  %16 = load <4 x i32>, ptr %a, align 16
  %17 = load <4 x i32>, ptr %b, align 16
  %18 = xor <4 x i32> %16, %17
  %19 = or <4 x i32> %15, %18
  ret <4 x i32> %19
}

; Function Attrs: convergent
define <16 x i8> @Simd_arithmetic_unsigned_operations(<16 x i8> noundef %"arguments[0].a", <16 x i8> noundef %"arguments[1].b") #0 {
entry:
  %a = alloca <16 x i8>, align 16
  %b = alloca <16 x i8>, align 16
  store <16 x i8> %"arguments[0].a", ptr %a, align 16
  store <16 x i8> %"arguments[1].b", ptr %b, align 16
  %0 = load <16 x i8>, ptr %a, align 16
  %1 = load <16 x i8>, ptr %b, align 16
  %2 = udiv <16 x i8> %0, %1
  %3 = lshr <16 x i8> %2, splat (i8 1)
  ret <16 x i8> %3
}

; Function Attrs: convergent
define i8 @Simd_arithmetic_compare(<4 x float> noundef %"arguments[0].a", <4 x float> noundef %"arguments[1].b") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x float>, align 16
  %less = alloca <4 x i1>, align 1
  %equal = alloca <4 x i1>, align 1
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x float> %"arguments[1].b", ptr %b, align 16
  %0 = load <4 x float>, ptr %a, align 16
  %1 = load <4 x float>, ptr %b, align 16
  %2 = fcmp olt <4 x float> %0, %1
  store <4 x i1> %2, ptr %less, align 1
  %3 = load <4 x float>, ptr %a, align 16
  %4 = load <4 x float>, ptr %b, align 16
  %5 = fcmp oeq <4 x float> %3, %4
  store <4 x i1> %5, ptr %equal, align 1
  %6 = load <4 x i1>, ptr %less, align 1
  %7 = load <4 x i1>, ptr %equal, align 1
  %8 = or <4 x i1> %6, %7
  %9 = load <4 x float>, ptr %a, align 16
  %10 = load <4 x float>, ptr %a, align 16
  %11 = fcmp une <4 x float> %9, %10
  %12 = xor <4 x i1> %11, splat (i1 true)
  %13 = and <4 x i1> %8, %12
  %14 = bitcast <4 x i1> %13 to i4
  %15 = zext i4 %14 to i8
  ret i8 %15
}

; Function Attrs: convergent
define i32 @Simd_arithmetic_lanes(<4 x i32> noundef %"arguments[0].a") #0 {
entry:
  %a = alloca <4 x i32>, align 16
  %b = alloca <4 x i32>, align 16
  store <4 x i32> %"arguments[0].a", ptr %a, align 16
  store <4 x i32> zeroinitializer, ptr %b, align 16
  br i1 true, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %simd_lane_pointer = getelementptr i32, ptr %b, i32 2
  br i1 true, label %bounds_check_pass1, label %bounds_check_fail2

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %0 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %1 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass1:                               ; preds = %bounds_check_pass
  %simd_lane_pointer4 = getelementptr i32, ptr %a, i32 1
  %2 = load i32, ptr %simd_lane_pointer4, align 4
  %3 = add i32 %2, 5
  store i32 %3, ptr %simd_lane_pointer, align 4
  br i1 true, label %bounds_check_pass5, label %bounds_check_fail6

bounds_check_fail2:                               ; preds = %bounds_check_pass
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %4 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer3)
  %5 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass5:                               ; preds = %bounds_check_pass1
  %simd_lane_pointer8 = getelementptr i32, ptr %b, i32 2
  %6 = load i32, ptr %simd_lane_pointer8, align 4
  ret i32 %6

bounds_check_fail6:                               ; preds = %bounds_check_pass1
  %stderr_pointer7 = load ptr, ptr @stderr, align 8
  %7 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer7)
  %8 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  TEST_CASE("Compile Simd builtins", "[LLVM_IR][Simd]")
  {
    char const* const input_file = "simd_builtins.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

@iris_error_string = private unnamed_addr constant [86 x i8] c"simd_builtins.iris:10:13: Out-of-bounds Simd load in 'Simd_builtins.load_and_store'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [86 x i8] c"simd_builtins.iris:11:13: Out-of-bounds Simd load in 'Simd_builtins.load_and_store'!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [86 x i8] c"simd_builtins.iris:12:5: Out-of-bounds Simd store in 'Simd_builtins.load_and_store'!\0A\00"
@iris_error_string.3 = private unnamed_addr constant [86 x i8] c"simd_builtins.iris:13:5: Out-of-bounds Simd store in 'Simd_builtins.load_and_store'!\0A\00"
@iris_error_string.4 = private unnamed_addr constant [100 x i8] c"simd_builtins.iris:19:13: Out-of-bounds Simd masked load in 'Simd_builtins.load_and_store_masked'!\0A\00"
@iris_error_string.5 = private unnamed_addr constant [100 x i8] c"simd_builtins.iris:20:5: Out-of-bounds Simd masked store in 'Simd_builtins.load_and_store_masked'!\0A\00"
@iris_error_string.6 = private unnamed_addr constant [86 x i8] c"simd_builtins.iris:25:12: Out-of-bounds Simd load in 'Simd_builtins.explicit_width'!\0A\00"

; Function Attrs: convergent
define i64 @Simd_builtins_lane_count() #0 {
entry:
  ret i64 20
}

; Function Attrs: convergent
define void @Simd_builtins_load_and_store(ptr %"arguments[0].input_0", i64 %"arguments[0].input_1", ptr %"arguments[1].output_0", i64 %"arguments[1].output_1", i64 noundef %"arguments[2].offset") #0 {
entry:
  %input = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %output = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %offset = alloca i64, align 8
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x float>, align 16
  %0 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 0
  store ptr %"arguments[0].input_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 1
  store i64 %"arguments[0].input_1", ptr %1, align 8
  %2 = getelementptr inbounds { ptr, i64 }, ptr %output, i32 0, i32 0
  store ptr %"arguments[1].output_0", ptr %2, align 8
  %3 = getelementptr inbounds { ptr, i64 }, ptr %output, i32 0, i32 1
  store i64 %"arguments[1].output_1", ptr %3, align 8
  store i64 %"arguments[2].offset", ptr %offset, align 8
  %4 = load i64, ptr %offset, align 8
  %5 = load %struct.iris_builtin_Generic_array_slice, ptr %input, align 8
  %6 = extractvalue %struct.iris_builtin_Generic_array_slice %5, 1
  %7 = extractvalue %struct.iris_builtin_Generic_array_slice %5, 0
  %8 = icmp ule i64 %4, %6
  %9 = sub i64 %6, %4
  %10 = select i1 %8, i64 %9, i64 0
  %bounds_check_in_bounds = icmp ult i64 3, %10
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %simd_pointer = getelementptr float, ptr %7, i64 %4
  %simd_load = load <4 x float>, ptr %simd_pointer, align 4
  store <4 x float> %simd_load, ptr %a, align 16
  %11 = load %struct.iris_builtin_Generic_array_slice, ptr %input, align 8
  %12 = extractvalue %struct.iris_builtin_Generic_array_slice %11, 1
  %13 = extractvalue %struct.iris_builtin_Generic_array_slice %11, 0
  %14 = icmp ule i64 0, %12
  %15 = sub i64 %12, 0
  %16 = select i1 %14, i64 %15, i64 0
  %bounds_check_in_bounds1 = icmp ult i64 3, %16
  br i1 %bounds_check_in_bounds1, label %bounds_check_pass2, label %bounds_check_fail3

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %17 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %18 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass2:                               ; preds = %bounds_check_pass
  %simd_pointer5 = getelementptr float, ptr %13, i64 0
  %simd_load6 = load <4 x float>, ptr %simd_pointer5, align 16
  store <4 x float> %simd_load6, ptr %b, align 16
  %19 = load <4 x float>, ptr %a, align 16
  %20 = load i64, ptr %offset, align 8
  %21 = load %struct.iris_builtin_Generic_array_slice, ptr %output, align 8
  %22 = extractvalue %struct.iris_builtin_Generic_array_slice %21, 1
  %23 = extractvalue %struct.iris_builtin_Generic_array_slice %21, 0
  %24 = icmp ule i64 %20, %22
  %25 = sub i64 %22, %20
  %26 = select i1 %24, i64 %25, i64 0
  %bounds_check_in_bounds7 = icmp ult i64 3, %26
  br i1 %bounds_check_in_bounds7, label %bounds_check_pass8, label %bounds_check_fail9

bounds_check_fail3:                               ; preds = %bounds_check_pass
  %stderr_pointer4 = load ptr, ptr @stderr, align 8
  %27 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer4)
  %28 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass8:                               ; preds = %bounds_check_pass2
  %simd_pointer11 = getelementptr float, ptr %23, i64 %20
  store <4 x float> %19, ptr %simd_pointer11, align 4
  %29 = load <4 x float>, ptr %b, align 16
  %30 = load %struct.iris_builtin_Generic_array_slice, ptr %output, align 8
  %31 = extractvalue %struct.iris_builtin_Generic_array_slice %30, 1
  %32 = extractvalue %struct.iris_builtin_Generic_array_slice %30, 0
  %33 = icmp ule i64 0, %31
  %34 = sub i64 %31, 0
  %35 = select i1 %33, i64 %34, i64 0
  %bounds_check_in_bounds12 = icmp ult i64 3, %35
  br i1 %bounds_check_in_bounds12, label %bounds_check_pass13, label %bounds_check_fail14

bounds_check_fail9:                               ; preds = %bounds_check_pass2
  %stderr_pointer10 = load ptr, ptr @stderr, align 8
  %36 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer10)
  %37 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass13:                              ; preds = %bounds_check_pass8
  %simd_pointer16 = getelementptr float, ptr %32, i64 0
  store <4 x float> %29, ptr %simd_pointer16, align 16
  ret void

bounds_check_fail14:                              ; preds = %bounds_check_pass8
  %stderr_pointer15 = load ptr, ptr @stderr, align 8
  %38 = call i32 @fputs(ptr @iris_error_string.3, ptr %stderr_pointer15)
  %39 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define void @Simd_builtins_load_and_store_masked(ptr %"arguments[0].input_0", i64 %"arguments[0].input_1", ptr %"arguments[1].output_0", i64 %"arguments[1].output_1", i64 noundef %"arguments[2].offset") #0 {
entry:
  %input = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %output = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %offset = alloca i64, align 8
  %mask = alloca <4 x i1>, align 1
  %a = alloca <4 x float>, align 16
  %0 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 0
  store ptr %"arguments[0].input_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 1
  store i64 %"arguments[0].input_1", ptr %1, align 8
  %2 = getelementptr inbounds { ptr, i64 }, ptr %output, i32 0, i32 0
  store ptr %"arguments[1].output_0", ptr %2, align 8
  %3 = getelementptr inbounds { ptr, i64 }, ptr %output, i32 0, i32 1
  store i64 %"arguments[1].output_1", ptr %3, align 8
  store i64 %"arguments[2].offset", ptr %offset, align 8
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %input, i32 0, i32 1
  %5 = load i64, ptr %4, align 8
  %6 = load i64, ptr %offset, align 8
  %7 = sub i64 %5, %6
  %simd_mask = call <4 x i1> @llvm.get.active.lane.mask.v4i1.i64(i64 0, i64 %7)
  store <4 x i1> %simd_mask, ptr %mask, align 1
  %8 = load <4 x i1>, ptr %mask, align 1
  %9 = bitcast <4 x i1> %8 to i4
  %10 = icmp ne i4 %9, 0
  %11 = call i4 @llvm.ctlz.i4(i4 %9, i1 false)
  %12 = zext i4 %11 to i64
  %13 = sub i64 3, %12
  %14 = load i64, ptr %offset, align 8
  %15 = load %struct.iris_builtin_Generic_array_slice, ptr %input, align 8
  %16 = extractvalue %struct.iris_builtin_Generic_array_slice %15, 1
  %17 = extractvalue %struct.iris_builtin_Generic_array_slice %15, 0
  %18 = icmp ule i64 %14, %16
  %19 = sub i64 %16, %14
  %20 = select i1 %18, i64 %19, i64 0
  %21 = select i1 %10, i64 %13, i64 0
  %22 = select i1 %10, i64 %20, i64 1
  %bounds_check_in_bounds = icmp ult i64 %21, %22
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %simd_pointer = getelementptr float, ptr %17, i64 %14
  %simd_masked_load = call <4 x float> @llvm.masked.load.v4f32.p0(ptr align 4 %simd_pointer, <4 x i1> %8, <4 x float> zeroinitializer)
  store <4 x float> %simd_masked_load, ptr %a, align 16
  %23 = load <4 x float>, ptr %a, align 16
  %24 = load <4 x i1>, ptr %mask, align 1
  %25 = bitcast <4 x i1> %24 to i4
  %26 = icmp ne i4 %25, 0
  %27 = call i4 @llvm.ctlz.i4(i4 %25, i1 false)
  %28 = zext i4 %27 to i64
  %29 = sub i64 3, %28
  %30 = load i64, ptr %offset, align 8
  %31 = load %struct.iris_builtin_Generic_array_slice, ptr %output, align 8
  %32 = extractvalue %struct.iris_builtin_Generic_array_slice %31, 1
  %33 = extractvalue %struct.iris_builtin_Generic_array_slice %31, 0
  %34 = icmp ule i64 %30, %32
  %35 = sub i64 %32, %30
  %36 = select i1 %34, i64 %35, i64 0
  %37 = select i1 %26, i64 %29, i64 0
  %38 = select i1 %26, i64 %36, i64 1
  %bounds_check_in_bounds1 = icmp ult i64 %37, %38
  br i1 %bounds_check_in_bounds1, label %bounds_check_pass2, label %bounds_check_fail3

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %39 = call i32 @fputs(ptr @iris_error_string.4, ptr %stderr_pointer)
  %40 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass2:                               ; preds = %bounds_check_pass
  %simd_pointer5 = getelementptr float, ptr %33, i64 %30
  call void @llvm.masked.store.v4f32.p0(<4 x float> %23, ptr align 4 %simd_pointer5, <4 x i1> %24)
  ret void

bounds_check_fail3:                               ; preds = %bounds_check_pass
  %stderr_pointer4 = load ptr, ptr @stderr, align 8
  %41 = call i32 @fputs(ptr @iris_error_string.5, ptr %stderr_pointer4)
  %42 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define <8 x i32> @Simd_builtins_explicit_width(ptr %"arguments[0].input_0", i64 %"arguments[0].input_1") #0 {
entry:
  %input = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 0
  store ptr %"arguments[0].input_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %input, i32 0, i32 1
  store i64 %"arguments[0].input_1", ptr %1, align 8
  %2 = load %struct.iris_builtin_Generic_array_slice, ptr %input, align 8
  %3 = extractvalue %struct.iris_builtin_Generic_array_slice %2, 1
  %4 = extractvalue %struct.iris_builtin_Generic_array_slice %2, 0
  %5 = icmp ule i64 0, %3
  %6 = sub i64 %3, 0
  %7 = select i1 %5, i64 %6, i64 0
  %bounds_check_in_bounds = icmp ult i64 7, %7
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %simd_pointer = getelementptr i32, ptr %4, i64 0
  %simd_load = load <8 x i32>, ptr %simd_pointer, align 4
  %8 = add <8 x i32> %simd_load, splat (i32 1)
  ret <8 x i32> %8

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %9 = call i32 @fputs(ptr @iris_error_string.6, ptr %stderr_pointer)
  %10 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
})"
      R"(

; Function Attrs: convergent
define i1 @Simd_builtins_select_and_test(<4 x float> noundef %"arguments[0].a", <4 x float> noundef %"arguments[1].b") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x float>, align 16
  %mask = alloca <4 x i1>, align 1
  %chosen = alloca <4 x float>, align 16
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x float> %"arguments[1].b", ptr %b, align 16
  %0 = load <4 x float>, ptr %a, align 16
  %1 = load <4 x float>, ptr %b, align 16
  %2 = fcmp ogt <4 x float> %0, %1
  store <4 x i1> %2, ptr %mask, align 1
  %3 = load <4 x float>, ptr %b, align 16
  %4 = load <4 x float>, ptr %a, align 16
  %5 = load <4 x i1>, ptr %mask, align 1
  %simd_select = select <4 x i1> %5, <4 x float> %4, <4 x float> %3
  store <4 x float> %simd_select, ptr %chosen, align 16
  %6 = load <4 x i1>, ptr %mask, align 1
  %7 = call i1 @llvm.vector.reduce.or.v4i1(<4 x i1> %6)
  %8 = zext i1 %7 to i8
  %9 = trunc i8 %8 to i1
  br i1 %9, label %logical_and_rhs, label %logical_and_end

logical_and_rhs:                                  ; preds = %entry
  %10 = load <4 x float>, ptr %chosen, align 16
  %11 = load <4 x float>, ptr %chosen, align 16
  %12 = fcmp oeq <4 x float> %10, %11
  %13 = call i1 @llvm.vector.reduce.and.v4i1(<4 x i1> %12)
  %14 = zext i1 %13 to i8
  %15 = trunc i8 %14 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %16 = phi i1 [ false, %entry ], [ %15, %logical_and_rhs ]
  %17 = zext i1 %16 to i8
  %18 = trunc i8 %17 to i1
  ret i1 %18
}

; Function Attrs: convergent
define float @Simd_builtins_reductions(<4 x float> noundef %"arguments[0].a", <4 x i32> noundef %"arguments[1].b", <8 x i16> noundef %"arguments[2].c") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x i32>, align 16
  %c = alloca <8 x i16>, align 16
  %sum_of_integers = alloca i32, align 4
  %unsigned_maximum = alloca i16, align 2
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x i32> %"arguments[1].b", ptr %b, align 16
  store <8 x i16> %"arguments[2].c", ptr %c, align 16
  %0 = load <4 x i32>, ptr %b, align 16
  %1 = call i32 @llvm.vector.reduce.add.v4i32(<4 x i32> %0)
  %2 = load <4 x i32>, ptr %b, align 16
  %3 = call i32 @llvm.vector.reduce.smin.v4i32(<4 x i32> %2)
  %4 = add i32 %1, %3
  %5 = load <4 x i32>, ptr %b, align 16
  %6 = call i32 @llvm.vector.reduce.smax.v4i32(<4 x i32> %5)
  %7 = add i32 %4, %6
  store i32 %7, ptr %sum_of_integers, align 4
  %8 = load <8 x i16>, ptr %c, align 16
  %9 = call i16 @llvm.vector.reduce.umax.v8i16(<8 x i16> %8)
  store i16 %9, ptr %unsigned_maximum, align 2
  %10 = load <4 x float>, ptr %a, align 16
  %11 = call reassoc float @llvm.vector.reduce.fadd.v4f32(float -0.000000e+00, <4 x float> %10)
  %12 = load <4 x float>, ptr %a, align 16
  %13 = call float @llvm.vector.reduce.fmin.v4f32(<4 x float> %12)
  %14 = fadd float %11, %13
  %15 = load <4 x float>, ptr %a, align 16
  %16 = call float @llvm.vector.reduce.fmax.v4f32(<4 x float> %15)
  %17 = fadd float %14, %16
  ret float %17
}

; Function Attrs: convergent
define <4 x float> @Simd_builtins_math(<4 x float> noundef %"arguments[0].a", <4 x float> noundef %"arguments[1].b", <4 x i32> noundef %"arguments[2].c", <4 x i32> noundef %"arguments[3].d") #0 {
entry:
  %a = alloca <4 x float>, align 16
  %b = alloca <4 x float>, align 16
  %c = alloca <4 x i32>, align 16
  %d = alloca <4 x i32>, align 16
  %integer_result = alloca <4 x i32>, align 16
  %unsigned_result = alloca <4 x i32>, align 16
  store <4 x float> %"arguments[0].a", ptr %a, align 16
  store <4 x float> %"arguments[1].b", ptr %b, align 16
  store <4 x i32> %"arguments[2].c", ptr %c, align 16
  store <4 x i32> %"arguments[3].d", ptr %d, align 16
  %0 = load <4 x i32>, ptr %c, align 16
  %1 = load <4 x i32>, ptr %c, align 16
  %2 = call <4 x i32> @llvm.smin.v4i32(<4 x i32> %0, <4 x i32> %1)
  %3 = call <4 x i32> @llvm.abs.v4i32(<4 x i32> %2, i1 false)
  %4 = load <4 x i32>, ptr %c, align 16
  %5 = load <4 x i32>, ptr %c, align 16
  %6 = call <4 x i32> @llvm.smax.v4i32(<4 x i32> %4, <4 x i32> %5)
  %7 = add <4 x i32> %3, %6
  store <4 x i32> %7, ptr %integer_result, align 16
  %8 = load <4 x i32>, ptr %d, align 16
  %9 = load <4 x i32>, ptr %d, align 16
  %10 = call <4 x i32> @llvm.umin.v4i32(<4 x i32> %8, <4 x i32> %9)
  %11 = load <4 x i32>, ptr %d, align 16
  %12 = load <4 x i32>, ptr %d, align 16
  %13 = call <4 x i32> @llvm.umax.v4i32(<4 x i32> %11, <4 x i32> %12)
  %14 = add <4 x i32> %10, %13
  store <4 x i32> %14, ptr %unsigned_result, align 16
  %15 = load <4 x float>, ptr %a, align 16
  %16 = load <4 x float>, ptr %b, align 16
  %17 = call <4 x float> @llvm.minnum.v4f32(<4 x float> %15, <4 x float> %16)
  %18 = load <4 x float>, ptr %a, align 16
  %19 = load <4 x float>, ptr %b, align 16
  %20 = call <4 x float> @llvm.maxnum.v4f32(<4 x float> %18, <4 x float> %19)
  %21 = load <4 x float>, ptr %a, align 16
  %22 = call <4 x float> @llvm.fabs.v4f32(<4 x float> %21)
  %23 = call <4 x float> @llvm.sqrt.v4f32(<4 x float> %22)
  %24 = call <4 x float> @llvm.fma.v4f32(<4 x float> %17, <4 x float> %20, <4 x float> %23)
  ret <4 x float> %24
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i1> @llvm.get.active.lane.mask.v4i1.i64(i64, i64) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i4 @llvm.ctlz.i4(i4, i1 immarg) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: read)
declare <4 x float> @llvm.masked.load.v4f32.p0(ptr captures(none), <4 x i1>, <4 x float>) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: write)
declare void @llvm.masked.store.v4f32.p0(<4 x float>, ptr captures(none), <4 x i1>) #3

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i1 @llvm.vector.reduce.or.v4i1(<4 x i1>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i1 @llvm.vector.reduce.and.v4i1(<4 x i1>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i32 @llvm.vector.reduce.add.v4i32(<4 x i32>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i32 @llvm.vector.reduce.smin.v4i32(<4 x i32>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i32 @llvm.vector.reduce.smax.v4i32(<4 x i32>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare i16 @llvm.vector.reduce.umax.v8i16(<8 x i16>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare float @llvm.vector.reduce.fadd.v4f32(float, <4 x float>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare float @llvm.vector.reduce.fmin.v4f32(<4 x float>) #1

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare float @llvm.vector.reduce.fmax.v4f32(<4 x float>) #1

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i32> @llvm.smin.v4i32(<4 x i32>, <4 x i32>) #4

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i32> @llvm.abs.v4i32(<4 x i32>, i1 immarg) #1

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i32> @llvm.smax.v4i32(<4 x i32>, <4 x i32>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i32> @llvm.umin.v4i32(<4 x i32>, <4 x i32>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i32> @llvm.umax.v4i32(<4 x i32>, <4 x i32>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x float> @llvm.minnum.v4f32(<4 x float>, <4 x float>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x float> @llvm.maxnum.v4f32(<4 x float>, <4 x float>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x float> @llvm.fabs.v4f32(<4 x float>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x float> @llvm.sqrt.v4f32(<4 x float>) #4

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x float> @llvm.fma.v4f32(<4 x float>, <4 x float>, <4 x float>) #4

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #2 = { nocallback nofree nosync nounwind willreturn memory(argmem: read) }
attributes #3 = { nocallback nofree nosync nounwind willreturn memory(argmem: write) }
attributes #4 = { nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  TEST_CASE("Compile Simd sum", "[LLVM_IR][Simd]")
  {
    char const* const input_file = "simd_sum.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define float @Simd_sum_sum(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %lanes = alloca i64, align 8
  %accumulator = alloca <4 x float>, align 16
  %index = alloca i64, align 8
  %tail = alloca <4 x i1>, align 1
  %0 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  store i64 4, ptr %lanes, align 8
  store <4 x float> zeroinitializer, ptr %accumulator, align 16
  store i64 0, ptr %index, align 8
  br label %while_loop_condition

while_loop_condition:                             ; preds = %while_loop_then, %entry
  %2 = load i64, ptr %index, align 8
  %3 = load i64, ptr %lanes, align 8
  %4 = add i64 %2, %3
  %5 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %6 = load i64, ptr %5, align 8
  %7 = icmp ule i64 %4, %6
  %8 = zext i1 %7 to i8
  %9 = trunc i8 %8 to i1
  br i1 %9, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  %10 = load <4 x float>, ptr %accumulator, align 16
  %11 = load i64, ptr %index, align 8
  %12 = load %struct.iris_builtin_Generic_array_slice, ptr %values, align 8
  %13 = extractvalue %struct.iris_builtin_Generic_array_slice %12, 1
  %14 = extractvalue %struct.iris_builtin_Generic_array_slice %12, 0
  %simd_pointer = getelementptr float, ptr %14, i64 %11
  %simd_load = load <4 x float>, ptr %simd_pointer, align 4
  %15 = fadd <4 x float> %10, %simd_load
  store <4 x float> %15, ptr %accumulator, align 16
  %16 = load i64, ptr %index, align 8
  %17 = load i64, ptr %lanes, align 8
  %18 = add i64 %16, %17
  store i64 %18, ptr %index, align 8
  br label %while_loop_condition

while_loop_after:                                 ; preds = %while_loop_condition
  %19 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %20 = load i64, ptr %19, align 8
  %21 = load i64, ptr %index, align 8
  %22 = sub i64 %20, %21
  %simd_mask = call <4 x i1> @llvm.get.active.lane.mask.v4i1.i64(i64 0, i64 %22)
  store <4 x i1> %simd_mask, ptr %tail, align 1
  %23 = load <4 x float>, ptr %accumulator, align 16
  %24 = load <4 x i1>, ptr %tail, align 1
  %25 = load i64, ptr %index, align 8
  %26 = load %struct.iris_builtin_Generic_array_slice, ptr %values, align 8
  %27 = extractvalue %struct.iris_builtin_Generic_array_slice %26, 1
  %28 = extractvalue %struct.iris_builtin_Generic_array_slice %26, 0
  %simd_pointer1 = getelementptr float, ptr %28, i64 %25
  %simd_masked_load = call <4 x float> @llvm.masked.load.v4f32.p0(ptr align 4 %simd_pointer1, <4 x i1> %24, <4 x float> zeroinitializer)
  %29 = fadd <4 x float> %23, %simd_masked_load
  store <4 x float> %29, ptr %accumulator, align 16
  %30 = load <4 x float>, ptr %accumulator, align 16
  %31 = call reassoc float @llvm.vector.reduce.fadd.v4f32(float -0.000000e+00, <4 x float> %30)
  ret float %31
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare <4 x i1> @llvm.get.active.lane.mask.v4i1.i64(i64, i64) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: read)
declare <4 x float> @llvm.masked.load.v4f32.p0(ptr captures(none), <4 x i1>, <4 x float>) #2

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare float @llvm.vector.reduce.fadd.v4f32(float, <4 x float>) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #2 = { nocallback nofree nosync nounwind willreturn memory(argmem: read) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Simd sum for AVX2", "[LLVM_IR][Simd]")
  {
    char const* const input_file = "simd_sum.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define float @Simd_sum_sum(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %lanes = alloca i64, align 8
  %accumulator = alloca <8 x float>, align 32
  %index = alloca i64, align 8
  %tail = alloca <8 x i1>, align 1
  %0 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  store i64 8, ptr %lanes, align 8
  store <8 x float> zeroinitializer, ptr %accumulator, align 32
  store i64 0, ptr %index, align 8
  br label %while_loop_condition

while_loop_condition:                             ; preds = %while_loop_then, %entry
  %2 = load i64, ptr %index, align 8
  %3 = load i64, ptr %lanes, align 8
  %4 = add i64 %2, %3
  %5 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %6 = load i64, ptr %5, align 8
  %7 = icmp ule i64 %4, %6
  %8 = zext i1 %7 to i8
  %9 = trunc i8 %8 to i1
  br i1 %9, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  %10 = load <8 x float>, ptr %accumulator, align 32
  %11 = load i64, ptr %index, align 8
  %12 = load %struct.iris_builtin_Generic_array_slice, ptr %values, align 8
  %13 = extractvalue %struct.iris_builtin_Generic_array_slice %12, 1
  %14 = extractvalue %struct.iris_builtin_Generic_array_slice %12, 0
  %simd_pointer = getelementptr float, ptr %14, i64 %11
  %simd_load = load <8 x float>, ptr %simd_pointer, align 4
  %15 = fadd <8 x float> %10, %simd_load
  store <8 x float> %15, ptr %accumulator, align 32
  %16 = load i64, ptr %index, align 8
  %17 = load i64, ptr %lanes, align 8
  %18 = add i64 %16, %17
  store i64 %18, ptr %index, align 8
  br label %while_loop_condition

while_loop_after:                                 ; preds = %while_loop_condition
  %19 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %20 = load i64, ptr %19, align 8
  %21 = load i64, ptr %index, align 8
  %22 = sub i64 %20, %21
  %simd_mask = call <8 x i1> @llvm.get.active.lane.mask.v8i1.i64(i64 0, i64 %22)
  store <8 x i1> %simd_mask, ptr %tail, align 1
  %23 = load <8 x float>, ptr %accumulator, align 32
  %24 = load <8 x i1>, ptr %tail, align 1
  %25 = load i64, ptr %index, align 8
  %26 = load %struct.iris_builtin_Generic_array_slice, ptr %values, align 8
  %27 = extractvalue %struct.iris_builtin_Generic_array_slice %26, 1
  %28 = extractvalue %struct.iris_builtin_Generic_array_slice %26, 0
  %simd_pointer1 = getelementptr float, ptr %28, i64 %25
  %simd_masked_load = call <8 x float> @llvm.masked.load.v8f32.p0(ptr align 4 %simd_pointer1, <8 x i1> %24, <8 x float> zeroinitializer)
  %29 = fadd <8 x float> %23, %simd_masked_load
  store <8 x float> %29, ptr %accumulator, align 32
  %30 = load <8 x float>, ptr %accumulator, align 32
  %31 = call reassoc float @llvm.vector.reduce.fadd.v8f32(float -0.000000e+00, <8 x float> %30)
  ret float %31
}

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare <8 x i1> @llvm.get.active.lane.mask.v8i1.i64(i64, i64) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: read)
declare <8 x float> @llvm.masked.load.v8f32.p0(ptr captures(none), <8 x i1>, <8 x float>) #2

; Function Attrs: nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare float @llvm.vector.reduce.fadd.v8f32(float, <8 x float>) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-cpu"="x86-64-v3" "target-features"="+avx,+avx2,+bmi,+bmi2,+cmov,+crc32,+cx16,+cx8,+f16c,+fma,+fxsr,+lzcnt,+mmx,+movbe,+popcnt,+sahf,+sse,+sse2,+sse3,+sse4.1,+sse4.2,+ssse3,+x87,+xsave" }
attributes #1 = { nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #2 = { nocallback nofree nosync nounwind willreturn memory(argmem: read) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .target_cpu = "x86-64-v3" });
  }

  TEST_CASE("Compile Address Of", "[LLVM_IR]")
  {
    char const* const input_file = "address_of.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Address_of_My_struct = type { i32, i32 }

; Function Attrs: convergent
define void @Address_of_take(ptr noundef %"arguments[0].integers", i64 noundef %"arguments[1].instance") #0 {
entry:
  %integers = alloca ptr, align 8
  %0 = alloca %struct.Address_of_My_struct, align 4
  %p0 = alloca ptr, align 8
  %p1 = alloca ptr, align 8
  store ptr %"arguments[0].integers", ptr %integers, align 8
  %1 = getelementptr inbounds %struct.Address_of_My_struct, ptr %0, i32 0, i32 0
  store i64 %"arguments[1].instance", ptr %1, align 4
  %2 = load ptr, ptr %integers, align 8
  %array_element_pointer = getelementptr i32, ptr %2, i32 1
  store ptr %array_element_pointer, ptr %p0, align 8
  %3 = getelementptr inbounds %struct.Address_of_My_struct, ptr %0, i32 0, i32 1
  store ptr %3, ptr %p1, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Fixed_capacity_array type", "[LLVM_IR]")
  {
    char const* const input_file = "fixed_capacity_array.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.iris_builtin_Fixed_capacity_array_Int32_4 = type {{ [4 x i32], i64 }}
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}

; Function Attrs: convergent
define i32 @Fixed_capacity_array_run() #0 {{
entry:
  %values = alloca %struct.iris_builtin_Fixed_capacity_array_Int32_4, align 8
  %last = alloca i32, align 4
  %length = alloca i64, align 8
  %capacity = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %total = alloca i32, align 4
  %1 = getelementptr inbounds %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 4 %1, i8 0, i64 16, i1 false)
  %2 = getelementptr inbounds %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  store i64 0, ptr %2, align 8
  %3 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %4 = load i64, ptr %3, align 8
  %5 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer = getelementptr [4 x i32], ptr %5, i32 0, i64 %4
  store i32 1, ptr %fixed_capacity_array_element_pointer, align 4
  %fixed_capacity_array_length = add nuw nsw i64 %4, 1
  store i64 %fixed_capacity_array_length, ptr %3, align 8
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %7 = load i64, ptr %6, align 8
  %8 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer1 = getelementptr [4 x i32], ptr %8, i32 0, i64 %7
  store i32 2, ptr %fixed_capacity_array_element_pointer1, align 4
  %fixed_capacity_array_length2 = add nuw nsw i64 %7, 1
  store i64 %fixed_capacity_array_length2, ptr %6, align 8
  %9 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %10 = load i64, ptr %9, align 8
  %11 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer3 = getelementptr [4 x i32], ptr %11, i32 0, i64 %10
  store i32 3, ptr %fixed_capacity_array_element_pointer3, align 4
  %fixed_capacity_array_length4 = add nuw nsw i64 %10, 1
  store i64 %fixed_capacity_array_length4, ptr %9, align 8
  %12 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %13 = load i64, ptr %12, align 8
  %fixed_capacity_array_length5 = sub nuw nsw i64 %13, 1
  store i64 %fixed_capacity_array_length5, ptr %12, align 8
  %14 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer6 = getelementptr [4 x i32], ptr %14, i32 0, i64 %fixed_capacity_array_length5
  %15 = load i32, ptr %fixed_capacity_array_element_pointer6, align 4
  store i32 %15, ptr %last, align 4
  %16 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer7 = getelementptr [4 x i32], ptr %16, i32 0, i64 0
  %17 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer8 = getelementptr [4 x i32], ptr %17, i32 0, i64 1
  %18 = load i32, ptr %fixed_capacity_array_element_pointer8, align 4
  %19 = load i32, ptr %last, align 4
  %20 = add i32 %18, %19
  store i32 %20, ptr %fixed_capacity_array_element_pointer7, align 4
  %21 = getelementptr inbounds %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %22 = load i64, ptr %21, align 8
  store i64 %22, ptr %length, align 8
  store i64 4, ptr %capacity, align 8
  %23 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 0
  %fixed_capacity_array_element_pointer9 = getelementptr [4 x i32], ptr %23, i32 0, i64 0
  %24 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  %25 = load i64, ptr %24, align 8
  %26 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %fixed_capacity_array_element_pointer9, ptr %26, align 8
  %27 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 %25, ptr %27, align 8
  %28 = getelementptr inbounds {{ ptr, i64 }}, ptr %0, i32 0, i32 0
  %29 = load ptr, ptr %28, align 8
  %30 = getelementptr inbounds {{ ptr, i64 }}, ptr %0, i32 0, i32 1
  %31 = load i64, ptr %30, align 8
  %32 = call i32 @Fixed_capacity_array_sum(ptr %29, i64 %31)
  store i32 %32, ptr %total, align 4
  %33 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %values, i32 0, i32 1
  store i64 0, ptr %33, align 8
  %34 = load i32, ptr %total, align 4
  %35 = load i64, ptr %length, align 8
  %36 = trunc i64 %35 to i32
  %37 = add i32 %34, %36
  %38 = load i64, ptr %capacity, align 8
  %39 = trunc i64 %38 to i32
  %40 = add i32 %37, %39
  ret i32 %40
}}

; Function Attrs: convergent
define private i32 @Fixed_capacity_array_sum(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {{
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %total = alloca i32, align 4
  %index = alloca i64, align 8
  %0 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  store i32 0, ptr %total, align 4
  store i64 0, ptr %index, align 8
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %entry
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %3 = load i64, ptr %2, align 8
  %4 = load i64, ptr %index, align 8
  %5 = icmp ult i64 %4, %3
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  %8 = load i32, ptr %total, align 4
  %9 = load i64, ptr %index, align 8
  %10 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 0
  %11 = load ptr, ptr %10, align 8
  %array_slice_element_pointer = getelementptr i32, ptr %11, i64 %9
  %12 = load i32, ptr %array_slice_element_pointer, align 4
  %13 = add i32 %8, %12
  store i32 %13, ptr %total, align 4
  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %14 = load i64, ptr %index, align 8
  %15 = add i64 %14, 1
  store i64 %15, ptr %index, align 8
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  %16 = load i32, ptr %total, align 4
  ret i32 %16
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: write) }}
)");

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile view of a Constant_array and a Fixed_capacity_array", "[LLVM_IR]")
  {
    char const* const input_file = "array_view.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }
%struct.iris_builtin_Fixed_capacity_array_Int32_4 = type { [4 x i32], i64 }

@iris_error_string = private unnamed_addr constant [79 x i8] c"array_view.iris:5:12: Out-of-bounds view in 'Array_view.constant_array_view'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [86 x i8] c"array_view.iris:10:12: Out-of-bounds view in 'Array_view.fixed_capacity_array_view'!\0A\00"

; Function Attrs: convergent
define { ptr, i64 } @Array_view_constant_array_view(ptr noundef %"arguments[0].values", i64 noundef %"arguments[1].start", i64 noundef %"arguments[2].end") #0 {
entry:
  %values = alloca ptr, align 8
  %start = alloca i64, align 8
  %end = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %view = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store ptr %"arguments[0].values", ptr %values, align 8
  store i64 %"arguments[1].start", ptr %start, align 8
  store i64 %"arguments[2].end", ptr %end, align 8
  %1 = load ptr, ptr %values, align 8
  %data_pointer = getelementptr [4 x i32], ptr %1, i32 0, i32 0
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %data_pointer, ptr %2, align 8
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 4, ptr %3, align 8
  %4 = load i64, ptr %start, align 8
  %5 = load i64, ptr %end, align 8
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  %7 = load ptr, ptr %6, align 8
  %8 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  %9 = load i64, ptr %8, align 8
  %view_range_is_ordered = icmp ule i64 %4, %5
  %view_range_is_inside = icmp ule i64 %5, %9
  %view_range_in_bounds = and i1 %view_range_is_ordered, %view_range_is_inside
  br i1 %view_range_in_bounds, label %view_range_check_pass, label %view_range_check_fail

view_range_check_pass:                            ; preds = %entry
  %view_data = getelementptr i32, ptr %7, i64 %4
  %view_length = sub i64 %5, %4
  %10 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %view, i32 0, i32 0
  store ptr %view_data, ptr %10, align 8
  %11 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %view, i32 0, i32 1
  store i64 %view_length, ptr %11, align 8
  %12 = load { ptr, i64 }, ptr %view, align 8
  ret { ptr, i64 } %12

view_range_check_fail:                            ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %13 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %14 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define { ptr, i64 } @Array_view_fixed_capacity_array_view(ptr noundef %"arguments[0].values", i64 noundef %"arguments[1].start", i64 noundef %"arguments[2].end") #0 {
entry:
  %values = alloca ptr, align 8
  %start = alloca i64, align 8
  %end = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %view = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store ptr %"arguments[0].values", ptr %values, align 8
  store i64 %"arguments[1].start", ptr %start, align 8
  store i64 %"arguments[2].end", ptr %end, align 8
  %1 = load ptr, ptr %values, align 8
  %2 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %1, i32 0, i32 0
  %fixed_capacity_array_element_pointer = getelementptr [4 x i32], ptr %2, i32 0, i64 0
  %3 = getelementptr inbounds nuw %struct.iris_builtin_Fixed_capacity_array_Int32_4, ptr %1, i32 0, i32 1
  %4 = load i64, ptr %3, align 8
  %5 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %fixed_capacity_array_element_pointer, ptr %5, align 8
  %6 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 %4, ptr %6, align 8
  %7 = load i64, ptr %start, align 8
  %8 = load i64, ptr %end, align 8
  %9 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  %10 = load ptr, ptr %9, align 8
  %11 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  %12 = load i64, ptr %11, align 8
  %view_range_is_ordered = icmp ule i64 %7, %8
  %view_range_is_inside = icmp ule i64 %8, %12
  %view_range_in_bounds = and i1 %view_range_is_ordered, %view_range_is_inside
  br i1 %view_range_in_bounds, label %view_range_check_pass, label %view_range_check_fail

view_range_check_pass:                            ; preds = %entry
  %view_data = getelementptr i32, ptr %10, i64 %7
  %view_length = sub i64 %8, %7
  %13 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %view, i32 0, i32 0
  store ptr %view_data, ptr %13, align 8
  %14 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %view, i32 0, i32 1
  store i64 %view_length, ptr %14, align 8
  %15 = load { ptr, i64 }, ptr %view, align 8
  ret { ptr, i64 } %15

view_range_check_fail:                            ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %16 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %17 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  // Bounds checks are on, and still no check is emitted: the element type rules make every
  // reinterpretation correct for any source.
  TEST_CASE("Compile reinterpret_slice", "[LLVM_IR][Reinterpret_slice]")
  {
    char const* const input_file = "reinterpret_slice.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define { ptr, i64 } @Reinterpret_slice_to_bytes(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %reinterpret_slice = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  %2 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %4 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 1
  %5 = load i64, ptr %4, align 8
  %reinterpret_slice_length = mul i64 %5, 4
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 0
  store ptr %3, ptr %6, align 8
  %7 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 1
  store i64 %reinterpret_slice_length, ptr %7, align 8
  %8 = load { ptr, i64 }, ptr %reinterpret_slice, align 8
  ret { ptr, i64 } %8
}

; Function Attrs: convergent
define { ptr, i64 } @Reinterpret_slice_to_same_size(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %reinterpret_slice = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  %2 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %4 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 1
  %5 = load i64, ptr %4, align 8
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 0
  store ptr %3, ptr %6, align 8
  %7 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 1
  store i64 %5, ptr %7, align 8
  %8 = load { ptr, i64 }, ptr %reinterpret_slice, align 8
  ret { ptr, i64 } %8
}

; Function Attrs: convergent
define { ptr, i64 } @Reinterpret_slice_wide_to_bytes(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %reinterpret_slice = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  %2 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %4 = getelementptr inbounds nuw { ptr, i64 }, ptr %values, i32 0, i32 1
  %5 = load i64, ptr %4, align 8
  %reinterpret_slice_length = mul i64 %5, 8
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 0
  store ptr %3, ptr %6, align 8
  %7 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 1
  store i64 %reinterpret_slice_length, ptr %7, align 8
  %8 = load { ptr, i64 }, ptr %reinterpret_slice, align 8
  ret { ptr, i64 } %8
}

; Function Attrs: convergent
define { ptr, i64 } @Reinterpret_slice_array_to_bytes(ptr noundef %"arguments[0].values") #0 {
entry:
  %values = alloca ptr, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %reinterpret_slice = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store ptr %"arguments[0].values", ptr %values, align 8
  %1 = load ptr, ptr %values, align 8
  %data_pointer = getelementptr [3 x i16], ptr %1, i32 0, i32 0
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %data_pointer, ptr %2, align 8
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 3, ptr %3, align 8
  %4 = getelementptr inbounds nuw { ptr, i64 }, ptr %0, i32 0, i32 0
  %5 = load ptr, ptr %4, align 8
  %6 = getelementptr inbounds nuw { ptr, i64 }, ptr %0, i32 0, i32 1
  %7 = load i64, ptr %6, align 8
  %reinterpret_slice_length = mul i64 %7, 2
  %8 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 0
  store ptr %5, ptr %8, align 8
  %9 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %reinterpret_slice, i32 0, i32 1
  store i64 %reinterpret_slice_length, ptr %9, align 8
  %10 = load { ptr, i64 }, ptr %reinterpret_slice, align 8
  ret { ptr, i64 } %10
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  // Padding bytes have no defined value, so viewing them as other elements is rejected. The check
  // needs the target's data layout, so it is made when the code is generated.
  TEST_CASE("Compile reinterpret_slice of a padded struct is an error", "[LLVM_IR][Reinterpret_slice]")
  {
    char const* const input_file = "reinterpret_slice_padding.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    CHECK_THROWS_WITH(
      test_create_llvm_module(input_file, module_name_to_file_path_map, ""),
      Catch::Matchers::ContainsSubstring("reinterpret_slice: 'Padded' has padding bytes, which have no defined value.")
    );
  }

  // A U larger than T could leave a partial last element, depending on the source's length, which
  // is only known at run time. It is rejected so that no run-time check is needed.
  TEST_CASE("Compile reinterpret_slice to a larger element is an error", "[LLVM_IR][Reinterpret_slice]")
  {
    char const* const input_file = "reinterpret_slice_larger_element.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    CHECK_THROWS_WITH(
      test_create_llvm_module(input_file, module_name_to_file_path_map, ""),
      Catch::Matchers::ContainsSubstring("reinterpret_slice: the 4-byte size of 'Uint32' does not divide the 1-byte size of 'Uint8', so the result could end in a partial element. Copy the elements instead.")
    );
  }

  // Whether the source's data is aligned for U depends on its address, which is only known at run
  // time. A U that needs more alignment than T is rejected so that no run-time check is needed.
  TEST_CASE("Compile reinterpret_slice to a more aligned element is an error", "[LLVM_IR][Reinterpret_slice]")
  {
    char const* const input_file = "reinterpret_slice_alignment.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    CHECK_THROWS_WITH(
      test_create_llvm_module(input_file, module_name_to_file_path_map, ""),
      Catch::Matchers::ContainsSubstring("reinterpret_slice: 'Uint32' needs 4-byte alignment, but 'Constant_array::<Uint8, 4>' only guarantees 1. Copy the elements instead.")
    );
  }

  TEST_CASE("Compile Optional type", "[LLVM_IR]")
  {
    char const* const input_file = "optional_type_codegen.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.iris_builtin_Optional_Int32 = type {{ i32, i8 }}
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}

; Function Attrs: convergent
define i32 @Optional_type_codegen_use_value(i64 noundef %"arguments[0].a") #0 {{
entry:
  %0 = alloca %struct.iris_builtin_Optional_Int32, align 4
  %1 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %0, i32 0, i32 0
  store i64 %"arguments[0].a", ptr %1, align 4
  %2 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %0, i32 0, i32 1
  %3 = load i8, ptr %2, align 1
  %4 = trunc i8 %3 to i1
  br i1 %4, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  %5 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %0, i32 0, i32 0
  %6 = load i32, ptr %5, align 4
  ret i32 %6

if_s1_after:                                      ; preds = %entry
  ret i32 0
}}

; Function Attrs: convergent
define i1 @Optional_type_codegen_use_pointer(ptr noundef %"arguments[0].a") #0 {{
entry:
  %a = alloca ptr, align 8
  store ptr %"arguments[0].a", ptr %a, align 8
  %0 = load ptr, ptr %a, align 8
  %1 = icmp ne ptr %0, null
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  ret i1 %3
}}

; Function Attrs: convergent
define i64 @Optional_type_codegen_make() #0 {{
entry:
  %optional = alloca %struct.iris_builtin_Optional_Int32, align 4
  %0 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 0
  store i32 1, ptr %0, align 4
  %1 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 1
  store i8 1, ptr %1, align 1
  %2 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 0
  %3 = load i64, ptr %2, align 4
  ret i64 %3
}}

; Function Attrs: convergent
define i64 @Optional_type_codegen_make_empty() #0 {{
entry:
  %optional = alloca %struct.iris_builtin_Optional_Int32, align 4
  %0 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 1
  store i8 0, ptr %0, align 1
  %1 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 0
  %2 = load i64, ptr %1, align 4
  ret i64 %2
}}

; Function Attrs: convergent
define i32 @Optional_type_codegen_use_generic(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {{
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = alloca %struct.iris_builtin_Optional_Int32, align 4
  %found = alloca %struct.iris_builtin_Optional_Int32, align 4
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %1, align 8
  %2 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %2, align 8
  %3 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %5 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 1
  %6 = load i64, ptr %5, align 8
  %7 = call i64 @Optional_type_codegen__at__first__at__664968548327861497(ptr %4, i64 %6)
  %8 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %0, i32 0, i32 0
  store i64 %7, ptr %8, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %found, ptr align 4 %0, i64 8, i1 false)
  %9 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %found, i32 0, i32 1
  %10 = load i8, ptr %9, align 1
  %11 = trunc i8 %10 to i1
  br i1 %11, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  %12 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %found, i32 0, i32 0
  %13 = load i32, ptr %12, align 4
  ret i32 %13

if_s1_after:                                      ; preds = %entry
  ret i32 0
}}

; Function Attrs: convergent
define private i64 @Optional_type_codegen__at__first__at__664968548327861497(ptr %"arguments[0].values_0", i64 %"arguments[0].values_1") #0 {{
entry:
  %values = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %optional = alloca %struct.iris_builtin_Optional_Int32, align 4
  %optional1 = alloca %struct.iris_builtin_Optional_Int32, align 4
  %0 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 0
  store ptr %"arguments[0].values_0", ptr %0, align 8
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %values, i32 0, i32 1
  store i64 %"arguments[0].values_1", ptr %1, align 8
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 1
  %3 = load i64, ptr %2, align 8
  %4 = icmp eq i64 %3, 0
  %5 = zext i1 %4 to i8
  %6 = trunc i8 %5 to i1
  br i1 %6, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  %7 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 1
  store i8 0, ptr %7, align 1
  %8 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional, i32 0, i32 0
  %9 = load i64, ptr %8, align 4
  ret i64 %9

if_s1_after:                                      ; preds = %entry
  %10 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %values, i32 0, i32 0
  %11 = load ptr, ptr %10, align 8
  %array_slice_element_pointer = getelementptr i32, ptr %11, i32 0
  %12 = load i32, ptr %array_slice_element_pointer, align 4
  %13 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional1, i32 0, i32 0
  store i32 %12, ptr %13, align 4
  %14 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional1, i32 0, i32 1
  store i8 1, ptr %14, align 1
  %15 = getelementptr inbounds %struct.iris_builtin_Optional_Int32, ptr %optional1, i32 0, i32 0
  %16 = load i64, ptr %15, align 4
  ret i64 %16
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: readwrite) }}
)");

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // Inside `if x.has_value`, the `.value` check is skipped when nothing in the branch can empty x.
  TEST_CASE("Compile Optional value checks skips a check that has_value already made", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("optional_pointer_codegen.iris", {}, {});

    auto const get_function = [&](std::string_view const name) -> std::string
    {
      std::size_t const start = llvm_ir.find(std::format("@Optional_pointer_codegen_{}(", name));
      REQUIRE(start != std::string::npos);
      return llvm_ir.substr(start, llvm_ir.find("\n}", start) - start);
    };

    for (std::string_view const name : { "guarded", "guarded_by_both", "guarded_local" })
    {
      CAPTURE(name);
      CHECK(get_function(name).find("optional_value_check_fail") == std::string::npos);
    }

    for (std::string_view const name : { "unguarded", "guarded_by_either", "not_guarded_in_else", "guarded_mutable" })
    {
      CAPTURE(name);
      CHECK(get_function(name).find("optional_value_check_fail") != std::string::npos);
    }

    // Conversions between pointer Optionals and comparisons with null work on the bare pointer.
    CHECK(get_function("choose").find("phi ptr") != std::string::npos);
    CHECK(get_function("choose_text").find("phi ptr [ null") != std::string::npos);
    CHECK(get_function("narrow").find("ret ptr") != std::string::npos);
    CHECK(get_function("is_null").find("icmp eq ptr") != std::string::npos);
    CHECK(get_function("is_not_null").find("icmp ne ptr") != std::string::npos);
    CHECK(get_function("count_list").find("[2 x ptr]") != std::string::npos);
  }

  // The .value check on an empty Optional follows enable_optional_checks only: disabling function
  // contracts must leave it alone.
  TEST_CASE("Compile Optional value checks follow enable_optional_checks", "[LLVM_IR]")
  {
    auto const count_check_failures = [](std::string_view const llvm_ir) -> std::size_t
    {
      std::size_t count = 0;
      std::string_view const label = "optional_value_check_fail:";
      for (std::size_t position = llvm_ir.find(label); position != std::string_view::npos; position = llvm_ir.find(label, position + label.size()))
        ++count;
      return count;
    };

    for (iris::compiler::Contract_options const contract_options : { iris::compiler::Contract_options::Log_error_and_abort, iris::compiler::Contract_options::Disabled })
    {
      for (bool const enable_optional_checks : { false, true })
      {
        Test_options const test_options
        {
          .contract_options = contract_options,
          .enable_optional_checks = enable_optional_checks,
        };

        std::string const llvm_ir = create_llvm_ir_body("optional_value_checks.iris", {}, test_options);

        CAPTURE(contract_options == iris::compiler::Contract_options::Disabled, enable_optional_checks);
        // One check in read_value (builtin Optional struct), one in read_pointer (null-as-empty pointer).
        CHECK(count_check_failures(llvm_ir) == (enable_optional_checks ? 2u : 0u));
      }
    }
  }

  TEST_CASE("Compile checks of tagged unions follow enable_tagged_union_checks", "[LLVM_IR]")
  {
    for (bool const enable_tagged_union_checks : { false, true })
    {
      std::string const llvm_ir = create_llvm_ir_body("tagged_union_checks.iris", {}, { .enable_tagged_union_checks = enable_tagged_union_checks });

      CAPTURE(enable_tagged_union_checks);
      CHECK(llvm_ir.contains("Accessed '.circle' of a 'Shape' that does not hold 'circle' in 'Tagged_union_checks.read_member'!") == enable_tagged_union_checks);
      CHECK(llvm_ir.contains("Accessed '.circle' of a 'Shape' that does not hold 'circle' in 'Tagged_union_checks.write_member'!") == enable_tagged_union_checks);
      // Reading the tag needs no check.
      CHECK(!llvm_ir.contains("'Tagged_union_checks.read_tag'!"));
    }
  }

  // A case already knows the active member, so its variable needs no check. Only a switch without a default case can
  // meet a tag that is not a member.
  TEST_CASE("Compile switch over tagged unions", "[LLVM_IR]")
  {
    for (bool const enable_tagged_union_checks : { false, true })
    {
      std::string const llvm_ir = create_llvm_ir_body("tagged_union_switch.iris", {}, { .enable_tagged_union_checks = enable_tagged_union_checks });

      CAPTURE(enable_tagged_union_checks);
      CAPTURE(llvm_ir);
      CHECK(!llvm_ir.contains("that does not hold"));
      CHECK(llvm_ir.contains("The tag of a 'Shape' is not one of its members in 'Tagged_union_switch.get_radius'!") == enable_tagged_union_checks);
      CHECK(!llvm_ir.contains("in 'Tagged_union_switch.get_width'!"));
    }
  }

  // The type of a union is the type of its largest member. A value of that type does not have its padding,
  // which can be data of another member.
  TEST_CASE("Compile copies of unions with all their bytes", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("union_copies.iris", {});

    CAPTURE(llvm_ir);
    CHECK(!llvm_ir.contains("store %union.Union_copies_Data"));
    CHECK(!llvm_ir.contains("store %struct.Union_copies_Holder"));
    CHECK(!llvm_ir.contains("phi %union.Union_copies_Data"));
  }

  TEST_CASE("Compile Optional pointer assigned from null and from pointers", "[LLVM_IR]")
  {
    char const* const input_file = "optional_null_codegen.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Optional_null_codegen_My_struct = type { ptr }

; Function Attrs: convergent
define ptr @Optional_null_codegen_make_null() #0 {
entry:
  ret ptr null
}

; Function Attrs: convergent
define void @Optional_null_codegen_take(ptr noundef %"arguments[0].a") #0 {
entry:
  %a = alloca ptr, align 8
  store ptr %"arguments[0].a", ptr %a, align 8
  ret void
}

; Function Attrs: convergent
define void @Optional_null_codegen_pass_null() #0 {
entry:
  call void @Optional_null_codegen_take(ptr noundef null)
  ret void
}

; Function Attrs: convergent
define i1 @Optional_null_codegen_assign_null(ptr noundef %"arguments[0].a") #0 {
entry:
  %a = alloca ptr, align 8
  %b = alloca ptr, align 8
  store ptr %"arguments[0].a", ptr %a, align 8
  %0 = load ptr, ptr %a, align 8
  store ptr %0, ptr %b, align 8
  store ptr null, ptr %b, align 8
  %1 = load ptr, ptr %b, align 8
  %2 = icmp ne ptr %1, null
  %3 = zext i1 %2 to i8
  %4 = trunc i8 %3 to i1
  ret i1 %4
}

; Function Attrs: convergent
define ptr @Optional_null_codegen_from_pointer(ptr noundef %"arguments[0].p") #0 {
entry:
  %p = alloca ptr, align 8
  %a = alloca ptr, align 8
  %b = alloca %struct.Optional_null_codegen_My_struct, align 8
  store ptr %"arguments[0].p", ptr %p, align 8
  %0 = load ptr, ptr %p, align 8
  store ptr %0, ptr %a, align 8
  %1 = load ptr, ptr %p, align 8
  %2 = getelementptr inbounds %struct.Optional_null_codegen_My_struct, ptr %b, i32 0, i32 0
  store ptr %1, ptr %2, align 8
  %3 = load ptr, ptr %p, align 8
  call void @Optional_null_codegen_take(ptr noundef %3)
  %4 = load ptr, ptr %a, align 8
  ret ptr %4
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Array Slices", "[LLVM_IR]")
  {
    char const* const input_file = "array_slices.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}

; Function Attrs: convergent
define void @Array_slices_take(ptr %"arguments[0].integers_0", i64 %"arguments[0].integers_1") #0 !dbg !3 {{
entry:
  %integers = alloca %struct.iris_builtin_Generic_array_slice, align 8
    #dbg_declare(ptr %integers, !14, !DIExpression(), !19)
  %data = alloca ptr, align 8, !dbg !20
  %length = alloca i64, align 8, !dbg !21
  %v0 = alloca i32, align 4, !dbg !21
  %v1 = alloca i32, align 4, !dbg !22
  %v2 = alloca i32, align 4, !dbg !23
  %index = alloca i32, align 4, !dbg !24
  %v3 = alloca i32, align 4, !dbg !24
  %0 = getelementptr inbounds {{ ptr, i64 }}, ptr %integers, i32 0, i32 0
  store ptr %"arguments[0].integers_0", ptr %0, align 8
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %integers, i32 0, i32 1
  store i64 %"arguments[0].integers_1", ptr %1, align 8
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0, !dbg !20
  %3 = load ptr, ptr %2, align 8, !dbg !20
    #dbg_declare(ptr %data, !25, !DIExpression(), !26)
  store ptr %3, ptr %data, align 8, !dbg !26
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 1, !dbg !26
  %5 = load i64, ptr %4, align 8, !dbg !26
    #dbg_declare(ptr %length, !27, !DIExpression(), !21)
  store i64 %5, ptr %length, align 8, !dbg !21
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0, !dbg !21
  %7 = load ptr, ptr %6, align 8, !dbg !21
  %array_slice_element_pointer = getelementptr i32, ptr %7, i32 0, !dbg !21
  %8 = load i32, ptr %array_slice_element_pointer, align 4, !dbg !21
    #dbg_declare(ptr %v0, !28, !DIExpression(), !22)
  store i32 %8, ptr %v0, align 4, !dbg !22
  %9 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0, !dbg !22
  %10 = load ptr, ptr %9, align 8, !dbg !22
  %array_slice_element_pointer1 = getelementptr i32, ptr %10, i32 1, !dbg !22
  %11 = load i32, ptr %array_slice_element_pointer1, align 4, !dbg !22
    #dbg_declare(ptr %v1, !29, !DIExpression(), !23)
  store i32 %11, ptr %v1, align 4, !dbg !23
  %12 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0, !dbg !23
  %13 = load ptr, ptr %12, align 8, !dbg !23
  %array_slice_element_pointer2 = getelementptr i32, ptr %13, i32 2, !dbg !23
  %14 = load i32, ptr %array_slice_element_pointer2, align 4, !dbg !23
    #dbg_declare(ptr %v2, !30, !DIExpression(), !31)
  store i32 %14, ptr %v2, align 4, !dbg !31
    #dbg_declare(ptr %index, !32, !DIExpression(), !24)
  store i32 3, ptr %index, align 4, !dbg !24
  %15 = load i32, ptr %index, align 4, !dbg !24
  %16 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0, !dbg !24
  %17 = load ptr, ptr %16, align 8, !dbg !24
  %array_slice_element_pointer3 = getelementptr i32, ptr %17, i32 %15, !dbg !24
  %18 = load i32, ptr %array_slice_element_pointer3, align 4, !dbg !24
    #dbg_declare(ptr %v3, !33, !DIExpression(), !34)
  store i32 %18, ptr %v3, align 4, !dbg !34
  ret void, !dbg !34
}}

; Function Attrs: convergent
define void @Array_slices_run() #0 !dbg !35 {{
entry:
  %a = alloca [4 x i32], align 4, !dbg !39
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !39
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !40
  %array = alloca [1 x i32], align 4, !dbg !41
  %2 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !41
  %b = alloca i32, align 4, !dbg !42
  %c = alloca ptr, align 8, !dbg !42
  %3 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !43
  %d = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !44
  %f = alloca i32, align 4, !dbg !45
  %g = alloca ptr, align 8, !dbg !45
  %4 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !46
  %h = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !46
  %i = alloca ptr, align 8, !dbg !47
  %j = alloca ptr, align 8, !dbg !48
  %array_element_pointer = getelementptr [4 x i32], ptr %a, i32 0, i32 0, !dbg !39
  store i32 0, ptr %array_element_pointer, align 4, !dbg !39
  %array_element_pointer1 = getelementptr [4 x i32], ptr %a, i32 0, i32 1, !dbg !39
  store i32 1, ptr %array_element_pointer1, align 4, !dbg !39
  %array_element_pointer2 = getelementptr [4 x i32], ptr %a, i32 0, i32 2, !dbg !39
  store i32 2, ptr %array_element_pointer2, align 4, !dbg !39
  %array_element_pointer3 = getelementptr [4 x i32], ptr %a, i32 0, i32 3, !dbg !39
  store i32 3, ptr %array_element_pointer3, align 4, !dbg !39
    #dbg_declare(ptr %a, !49, !DIExpression(), !39)
  %data_pointer = getelementptr [4 x i32], ptr %a, i32 0, i32 0, !dbg !39
  %5 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0, !dbg !39
  store ptr %data_pointer, ptr %5, align 8, !dbg !39
  %6 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1, !dbg !39
  store i64 4, ptr %6, align 8, !dbg !39
  %7 = getelementptr inbounds {{ ptr, i64 }}, ptr %0, i32 0, i32 0, !dbg !40
  %8 = load ptr, ptr %7, align 8, !dbg !40
  %9 = getelementptr inbounds {{ ptr, i64 }}, ptr %0, i32 0, i32 1, !dbg !40
  %10 = load i64, ptr %9, align 8, !dbg !40
  call void @Array_slices_take(ptr %8, i64 %10), !dbg !40
  %11 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0, !dbg !40
  store ptr null, ptr %11, align 8, !dbg !40
  %12 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1, !dbg !40
  store i64 0, ptr %12, align 8, !dbg !40
  %13 = getelementptr inbounds {{ ptr, i64 }}, ptr %1, i32 0, i32 0, !dbg !41
  %14 = load ptr, ptr %13, align 8, !dbg !41
  %15 = getelementptr inbounds {{ ptr, i64 }}, ptr %1, i32 0, i32 1, !dbg !41
  %16 = load i64, ptr %15, align 8, !dbg !41
  call void @Array_slices_take(ptr %14, i64 %16), !dbg !41
  %array_element_pointer4 = getelementptr [1 x i32], ptr %array, i32 0, i32 0, !dbg !41
  store i32 4, ptr %array_element_pointer4, align 4, !dbg !41
  %data_pointer5 = getelementptr [1 x i32], ptr %array, i32 0, i32 0, !dbg !41
  %17 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %2, i32 0, i32 0, !dbg !41
  store ptr %data_pointer5, ptr %17, align 8, !dbg !41
  %18 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %2, i32 0, i32 1, !dbg !41
  store i64 1, ptr %18, align 8, !dbg !41
  %19 = getelementptr inbounds {{ ptr, i64 }}, ptr %2, i32 0, i32 0, !dbg !51
  %20 = load ptr, ptr %19, align 8, !dbg !51
  %21 = getelementptr inbounds {{ ptr, i64 }}, ptr %2, i32 0, i32 1, !dbg !51
  %22 = load i64, ptr %21, align 8, !dbg !51
  call void @Array_slices_take(ptr %20, i64 %22), !dbg !51
    #dbg_declare(ptr %b, !52, !DIExpression(), !42)
  store i32 0, ptr %b, align 4, !dbg !42
    #dbg_declare(ptr %c, !53, !DIExpression(), !43)
  store ptr %b, ptr %c, align 8, !dbg !43
  %23 = load ptr, ptr %c, align 8, !dbg !43
  %24 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %3, i32 0, i32 0, !dbg !43
  store ptr %23, ptr %24, align 8, !dbg !43
  %25 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %3, i32 0, i32 1, !dbg !43
  store i64 1, ptr %25, align 8, !dbg !43
    #dbg_declare(ptr %d, !54, !DIExpression(), !44)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %d, ptr align 8 %3, i64 16, i1 false), !dbg !44
  %26 = getelementptr inbounds {{ ptr, i64 }}, ptr %d, i32 0, i32 0, !dbg !59
  %27 = load ptr, ptr %26, align 8, !dbg !59
  %28 = getelementptr inbounds {{ ptr, i64 }}, ptr %d, i32 0, i32 1, !dbg !59
  %29 = load i64, ptr %28, align 8, !dbg !59
  call void @Array_slices_take(ptr %27, i64 %29), !dbg !59
    #dbg_declare(ptr %f, !60, !DIExpression(), !45)
  store i32 0, ptr %f, align 4, !dbg !45
    #dbg_declare(ptr %g, !61, !DIExpression(), !46)
  store ptr %f, ptr %g, align 8, !dbg !46
  %30 = load ptr, ptr %g, align 8, !dbg !46
  %31 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %4, i32 0, i32 0, !dbg !46
  store ptr %30, ptr %31, align 8, !dbg !46
  %32 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %4, i32 0, i32 1, !dbg !46
  store i64 1, ptr %32, align 8, !dbg !46
    #dbg_declare(ptr %h, !62, !DIExpression(), !47)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %h, ptr align 8 %4, i64 16, i1 false), !dbg !47
  %33 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %h, i32 0, i32 0, !dbg !47
  %34 = load ptr, ptr %33, align 8, !dbg !47
    #dbg_declare(ptr %i, !63, !DIExpression(), !48)
  store ptr %34, ptr %i, align 8, !dbg !48
  %35 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %h, i32 0, i32 0, !dbg !48
  %36 = load ptr, ptr %35, align 8, !dbg !48
  %array_element_pointer6 = getelementptr i32, ptr %36, i32 0, !dbg !48
    #dbg_declare(ptr %j, !64, !DIExpression(), !65)
  store ptr %array_element_pointer6, ptr %j, align 8, !dbg !65
  ret void, !dbg !65
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: readwrite) }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "array_slices.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "take", linkageName: "Array_slices_take", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !13)
!4 = !DISubroutineType(types: !5)
!5 = !{{null, !6}}
!6 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", size: 128, align: 64, elements: !7)
!7 = !{{!8, !11}}
!8 = !DIDerivedType(tag: DW_TAG_member, name: "data", baseType: !9, size: 64, align: 64)
!9 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !10, size: 64)
!10 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!11 = !DIDerivedType(tag: DW_TAG_member, name: "length", baseType: !12, size: 64, align: 64, offset: 64)
!12 = !DIBasicType(name: "uint64_t", size: 64, encoding: DW_ATE_unsigned)
!13 = !{{!14}}
!14 = !DILocalVariable(name: "integers", arg: 1, scope: !3, file: !2, line: 3, type: !15)
!15 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", scope: !3, size: 128, align: 64, elements: !16)
!16 = !{{!17, !18}}
!17 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !3, baseType: !9, size: 64, align: 64)
!18 = !DIDerivedType(tag: DW_TAG_member, name: "length", scope: !3, baseType: !12, size: 64, align: 64, offset: 64)
!19 = !DILocation(line: 3, column: 22, scope: !3)
!20 = !DILocation(line: 4, column: 1, scope: !3)
!21 = !DILocation(line: 6, column: 5, scope: !3)
!22 = !DILocation(line: 8, column: 5, scope: !3)
!23 = !DILocation(line: 9, column: 5, scope: !3)
!24 = !DILocation(line: 12, column: 5, scope: !3)
!25 = !DILocalVariable(name: "data", scope: !3, file: !2, line: 5, type: !9)
!26 = !DILocation(line: 5, column: 5, scope: !3)
!27 = !DILocalVariable(name: "length", scope: !3, file: !2, line: 6, type: !12)
!28 = !DILocalVariable(name: "v0", scope: !3, file: !2, line: 8, type: !10)
!29 = !DILocalVariable(name: "v1", scope: !3, file: !2, line: 9, type: !10)
!30 = !DILocalVariable(name: "v2", scope: !3, file: !2, line: 10, type: !10)
!31 = !DILocation(line: 10, column: 5, scope: !3)
!32 = !DILocalVariable(name: "index", scope: !3, file: !2, line: 12, type: !10)
)" R"(!33 = !DILocalVariable(name: "v3", scope: !3, file: !2, line: 13, type: !10)
!34 = !DILocation(line: 13, column: 5, scope: !3)
!35 = distinct !DISubprogram(name: "run", linkageName: "Array_slices_run", scope: null, file: !2, line: 16, type: !36, scopeLine: 17, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !38)
!36 = !DISubroutineType(types: !37)
!37 = !{{null}}
!38 = !{{}}
!39 = !DILocation(line: 18, column: 5, scope: !35)
!40 = !DILocation(line: 19, column: 5, scope: !35)
!41 = !DILocation(line: 20, column: 5, scope: !35)
!42 = !DILocation(line: 23, column: 5, scope: !35)
!43 = !DILocation(line: 24, column: 5, scope: !35)
!44 = !DILocation(line: 25, column: 5, scope: !35)
!45 = !DILocation(line: 28, column: 5, scope: !35)
!46 = !DILocation(line: 29, column: 5, scope: !35)
!47 = !DILocation(line: 30, column: 5, scope: !35)
!48 = !DILocation(line: 31, column: 5, scope: !35)
!49 = !DILocalVariable(name: "a", scope: !35, file: !2, line: 18, type: !50)
!50 = !DICompositeType(tag: DW_TAG_array_type, baseType: !10, size: 4)
!51 = !DILocation(line: 21, column: 5, scope: !35)
!52 = !DILocalVariable(name: "b", scope: !35, file: !2, line: 23, type: !10)
!53 = !DILocalVariable(name: "c", scope: !35, file: !2, line: 24, type: !9)
!54 = !DILocalVariable(name: "d", scope: !35, file: !2, line: 25, type: !55)
!55 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", scope: !35, size: 128, align: 64, elements: !56)
!56 = !{{!57, !58}}
!57 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !35, baseType: !9, size: 64, align: 64)
!58 = !DIDerivedType(tag: DW_TAG_member, name: "length", scope: !35, baseType: !12, size: 64, align: 64, offset: 64)
!59 = !DILocation(line: 26, column: 5, scope: !35)
!60 = !DILocalVariable(name: "f", scope: !35, file: !2, line: 28, type: !10)
!61 = !DILocalVariable(name: "g", scope: !35, file: !2, line: 29, type: !9)
!62 = !DILocalVariable(name: "h", scope: !35, file: !2, line: 30, type: !55)
!63 = !DILocalVariable(name: "i", scope: !35, file: !2, line: 31, type: !9)
!64 = !DILocalVariable(name: "j", scope: !35, file: !2, line: 32, type: !9)
!65 = !DILocation(line: 32, column: 5, scope: !35)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile String_view instantiate and constant arrays of instantiate expressions and addresses of slice rvalue elements", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("docs_bugs_regressions.iris", {});

    std::optional<std::string> const instantiate_string_view = get_function_definition(llvm_ir, "Docs_bugs_regressions_instantiate_string_view");
    std::optional<std::string> const constant_array_of_instantiate = get_function_definition(llvm_ir, "Docs_bugs_regressions_constant_array_of_instantiate");
    std::optional<std::string> const address_of_slice_rvalue_element = get_function_definition(llvm_ir, "Docs_bugs_regressions_address_of_slice_rvalue_element");

    REQUIRE(instantiate_string_view.has_value());
    REQUIRE(constant_array_of_instantiate.has_value());
    REQUIRE(address_of_slice_rvalue_element.has_value());

    auto const count_occurrences = [](std::string_view const text, std::string_view const pattern) -> std::size_t
    {
      std::size_t count = 0;
      for (std::size_t location = text.find(pattern); location != std::string_view::npos; location = text.find(pattern, location + pattern.size()))
        count += 1;
      return count;
    };

    // `{}` gives an empty view, { null, 0 }, both for the local and for the member default.
    CAPTURE(instantiate_string_view.value());
    CHECK(count_occurrences(instantiate_string_view.value(), "store ptr null, ptr") == 2);
    CHECK(count_occurrences(instantiate_string_view.value(), "store i64 0, ptr") == 2);

    // Each `{ ... }` element is built as a J and stored into the array.
    CAPTURE(constant_array_of_instantiate.value());
    CHECK(constant_array_of_instantiate->find("%jobs = alloca [2 x %struct.Docs_bugs_regressions_J]") != std::string::npos);
    CHECK(constant_array_of_instantiate->find("store i32 1, ptr") != std::string::npos);
    CHECK(constant_array_of_instantiate->find("store ptr null, ptr") != std::string::npos);
    CHECK(count_occurrences(constant_array_of_instantiate.value(), "store %struct.Docs_bugs_regressions_J ") == 2);

    // `&get_slice(s)[1]` is an address into the memory the returned slice points at.
    CAPTURE(address_of_slice_rvalue_element.value());
    CHECK(address_of_slice_rvalue_element->find("call { ptr, i64 } @Docs_bugs_regressions_get_slice(") != std::string::npos);
    CHECK(address_of_slice_rvalue_element->find("%array_slice_element_pointer = getelementptr i32, ptr ") != std::string::npos);
    CHECK(address_of_slice_rvalue_element->find("store ptr %array_slice_element_pointer, ptr %p") != std::string::npos);
  }

  TEST_CASE("Compile Array Slices Instantiate", "[LLVM_IR]")
  {
    char const* const input_file = "array_slices_instantiate.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.Array_slices_instantiate_My_struct = type {{ %struct.iris_builtin_Generic_array_slice }}
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}

; Function Attrs: convergent
define void @Array_slices_instantiate_run() #0 !dbg !3 {{
entry:
  %v0 = alloca %struct.Array_slices_instantiate_My_struct, align 8, !dbg !7
  %value = alloca i32, align 4, !dbg !8
  %s0 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !9
  %0 = getelementptr inbounds %struct.Array_slices_instantiate_My_struct, ptr %v0, i32 0, i32 0, !dbg !7
  %1 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0, !dbg !7
  store ptr null, ptr %1, align 8, !dbg !7
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1, !dbg !7
  store i64 0, ptr %2, align 8, !dbg !7
    #dbg_declare(ptr %v0, !10, !DIExpression(), !7)
    #dbg_declare(ptr %value, !21, !DIExpression(), !8)
  store i32 0, ptr %value, align 4, !dbg !8
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %s0, i32 0, i32 0, !dbg !9
  store ptr %value, ptr %3, align 8, !dbg !9
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %s0, i32 0, i32 1, !dbg !9
  store i64 1, ptr %4, align 8, !dbg !9
    #dbg_declare(ptr %s0, !22, !DIExpression(), !9)
  ret void, !dbg !9
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "array_slices_instantiate.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Array_slices_instantiate_run", scope: null, file: !2, line: 8, type: !4, scopeLine: 9, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{{null}}
!6 = !{{}}
!7 = !DILocation(line: 10, column: 5, scope: !3)
!8 = !DILocation(line: 12, column: 5, scope: !3)
!9 = !DILocation(line: 13, column: 5, scope: !3)
!10 = !DILocalVariable(name: "v0", scope: !3, file: !2, line: 10, type: !11)
!11 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slices_instantiate_My_struct", file: !2, line: 3, size: 128, align: 8, elements: !12)
!12 = !{{!13}}
!13 = !DIDerivedType(tag: DW_TAG_member, name: "slice", file: !2, line: 5, baseType: !14, size: 128, align: 64)
!14 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", size: 128, align: 64, elements: !15)
!15 = !{{!16, !19}}
!16 = !DIDerivedType(tag: DW_TAG_member, name: "data", baseType: !17, size: 64, align: 64)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !18, size: 64)
!18 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!19 = !DIDerivedType(tag: DW_TAG_member, name: "length", baseType: !20, size: 64, align: 64, offset: 64)
!20 = !DIBasicType(name: "uint64_t", size: 64, encoding: DW_ATE_unsigned)
!21 = !DILocalVariable(name: "value", scope: !3, file: !2, line: 12, type: !18)
!22 = !DILocalVariable(name: "s0", scope: !3, file: !2, line: 13, type: !23)
!23 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", scope: !3, size: 128, align: 64, elements: !24)
!24 = !{{!25, !26}}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !3, baseType: !17, size: 64, align: 64)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "length", scope: !3, baseType: !20, size: 64, align: 64, offset: 64)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Asserts", "[LLVM_IR]")
  {
    char const* const input_file = "assert_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@iris_error_string = private unnamed_addr constant [99 x i8] c"assert_expressions.iris:5:5: In function 'Assert_expressions.run' assert 'Value is not 0' failed!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [85 x i8] c"assert_expressions.iris:6:5: In function 'Assert_expressions.run' assert '' failed!\0A\00"

; Function Attrs: convergent
define void @Assert_expressions_run(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = icmp ne i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %4 = load i32, ptr %value, align 4
  %5 = icmp ne i32 %4, 1
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %condition_success1, label %condition_fail2

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %8 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %9 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success1:                               ; preds = %condition_success
  ret void

condition_fail2:                                  ; preds = %condition_success
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %10 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer3)
  %11 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Assignments", "[LLVM_IR]")
  {
    char const* const input_file = "assignment_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Assignment_expressions_integer_operations(i32 noundef %"arguments[0].other_signed_integer", i32 noundef %"arguments[1].other_unsigned_integer") #0 {
entry:
  %other_signed_integer = alloca i32, align 4
  %other_unsigned_integer = alloca i32, align 4
  %my_signed_integer = alloca i32, align 4
  %my_unsigned_integer = alloca i32, align 4
  store i32 %"arguments[0].other_signed_integer", ptr %other_signed_integer, align 4
  store i32 %"arguments[1].other_unsigned_integer", ptr %other_unsigned_integer, align 4
  store i32 1, ptr %my_signed_integer, align 4
  store i32 1, ptr %my_unsigned_integer, align 4
  store i32 2, ptr %my_signed_integer, align 4
  store i32 2, ptr %my_unsigned_integer, align 4
  %0 = load i32, ptr %my_signed_integer, align 4
  %1 = load i32, ptr %other_signed_integer, align 4
  %2 = add i32 %0, %1
  store i32 %2, ptr %my_signed_integer, align 4
  %3 = load i32, ptr %my_signed_integer, align 4
  %4 = load i32, ptr %other_signed_integer, align 4
  %5 = sub i32 %3, %4
  store i32 %5, ptr %my_signed_integer, align 4
  %6 = load i32, ptr %my_signed_integer, align 4
  %7 = load i32, ptr %other_signed_integer, align 4
  %8 = mul i32 %6, %7
  store i32 %8, ptr %my_signed_integer, align 4
  %9 = load i32, ptr %my_signed_integer, align 4
  %10 = load i32, ptr %other_signed_integer, align 4
  %11 = sdiv i32 %9, %10
  store i32 %11, ptr %my_signed_integer, align 4
  %12 = load i32, ptr %my_unsigned_integer, align 4
  %13 = load i32, ptr %other_unsigned_integer, align 4
  %14 = udiv i32 %12, %13
  store i32 %14, ptr %my_unsigned_integer, align 4
  %15 = load i32, ptr %my_signed_integer, align 4
  %16 = load i32, ptr %other_signed_integer, align 4
  %17 = srem i32 %15, %16
  store i32 %17, ptr %my_signed_integer, align 4
  %18 = load i32, ptr %my_unsigned_integer, align 4
  %19 = load i32, ptr %other_unsigned_integer, align 4
  %20 = urem i32 %18, %19
  store i32 %20, ptr %my_unsigned_integer, align 4
  %21 = load i32, ptr %my_signed_integer, align 4
  %22 = load i32, ptr %other_signed_integer, align 4
  %23 = and i32 %21, %22
  store i32 %23, ptr %my_signed_integer, align 4
  %24 = load i32, ptr %my_signed_integer, align 4
  %25 = load i32, ptr %other_signed_integer, align 4
  %26 = or i32 %24, %25
  store i32 %26, ptr %my_signed_integer, align 4
  %27 = load i32, ptr %my_signed_integer, align 4
  %28 = load i32, ptr %other_signed_integer, align 4
  %29 = xor i32 %27, %28
  store i32 %29, ptr %my_signed_integer, align 4
  %30 = load i32, ptr %my_signed_integer, align 4
  %31 = load i32, ptr %other_signed_integer, align 4
  %32 = shl i32 %30, %31
  store i32 %32, ptr %my_signed_integer, align 4
  %33 = load i32, ptr %my_signed_integer, align 4
  %34 = load i32, ptr %other_signed_integer, align 4
  %35 = ashr i32 %33, %34
  store i32 %35, ptr %my_signed_integer, align 4
  %36 = load i32, ptr %my_unsigned_integer, align 4
  %37 = load i32, ptr %other_unsigned_integer, align 4
  %38 = lshr i32 %36, %37
  store i32 %38, ptr %my_unsigned_integer, align 4
  ret void
}

; Function Attrs: convergent
define void @Assignment_expressions_float32_operations(float noundef %"arguments[0].other_float") #0 {
entry:
  %other_float = alloca float, align 4
  %my_float = alloca float, align 4
  store float %"arguments[0].other_float", ptr %other_float, align 4
  store float 1.000000e+00, ptr %my_float, align 4
  store float 2.000000e+00, ptr %my_float, align 4
  %0 = load float, ptr %my_float, align 4
  %1 = load float, ptr %other_float, align 4
  %2 = fadd float %0, %1
  store float %2, ptr %my_float, align 4
  %3 = load float, ptr %my_float, align 4
  %4 = load float, ptr %other_float, align 4
  %5 = fsub float %3, %4
  store float %5, ptr %my_float, align 4
  %6 = load float, ptr %my_float, align 4
  %7 = load float, ptr %other_float, align 4
  %8 = fmul float %6, %7
  store float %8, ptr %my_float, align 4
  %9 = load float, ptr %my_float, align 4
  %10 = load float, ptr %other_float, align 4
  %11 = fdiv float %9, %10
  store float %11, ptr %my_float, align 4
  %12 = load float, ptr %my_float, align 4
  %13 = load float, ptr %other_float, align 4
  %14 = frem float %12, %13
  store float %14, ptr %my_float, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Binary Expressions Precedence", "[LLVM_IR]")
  {
    char const* const input_file = "binary_expressions_precedence.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Binary_expressions_operator_precedence_foo(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", i32 noundef %"arguments[2].c") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i32, align 4
  %case_0 = alloca i32, align 4
  %case_1 = alloca i32, align 4
  %case_2 = alloca i32, align 4
  %case_3 = alloca i32, align 4
  %case_4 = alloca i32, align 4
  %pointer_a = alloca ptr, align 8
  %pointer_b = alloca ptr, align 8
  %case_7 = alloca i32, align 4
  %case_8 = alloca i32, align 4
  %case_9 = alloca i32, align 4
  %case_10 = alloca i8, align 1
  %case_11 = alloca i8, align 1
  %case_12 = alloca i8, align 1
  %case_13 = alloca i8, align 1
  %case_14 = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store i32 %"arguments[2].c", ptr %c, align 4
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = load i32, ptr %c, align 4
  %3 = mul i32 %1, %2
  %4 = add i32 %0, %3
  store i32 %4, ptr %case_0, align 4
  %5 = load i32, ptr %a, align 4
  %6 = load i32, ptr %b, align 4
  %7 = mul i32 %5, %6
  %8 = load i32, ptr %c, align 4
  %9 = add i32 %7, %8
  store i32 %9, ptr %case_1, align 4
  %10 = load i32, ptr %a, align 4
  %11 = load i32, ptr %b, align 4
  %12 = sdiv i32 %10, %11
  %13 = load i32, ptr %c, align 4
  %14 = mul i32 %12, %13
  store i32 %14, ptr %case_2, align 4
  %15 = load i32, ptr %a, align 4
  %16 = load i32, ptr %b, align 4
  %17 = mul i32 %15, %16
  %18 = load i32, ptr %c, align 4
  %19 = sdiv i32 %17, %18
  store i32 %19, ptr %case_3, align 4
  %20 = load i32, ptr %a, align 4
  %21 = call i32 @Binary_expressions_operator_precedence_other_function()
  %22 = mul i32 %20, %21
  %23 = load i32, ptr %b, align 4
  %24 = add i32 %22, %23
  store i32 %24, ptr %case_4, align 4
  store ptr %case_0, ptr %pointer_a, align 8
  store ptr %case_1, ptr %pointer_b, align 8
  %25 = load ptr, ptr %pointer_a, align 8
  %26 = load i32, ptr %25, align 4
  %27 = load ptr, ptr %pointer_b, align 8
  %28 = load i32, ptr %27, align 4
  %29 = mul i32 %26, %28
  store i32 %29, ptr %case_7, align 4
  %30 = load i32, ptr %a, align 4
  %31 = load i32, ptr %b, align 4
  %32 = add i32 %30, %31
  %33 = load i32, ptr %c, align 4
  %34 = mul i32 %32, %33
  store i32 %34, ptr %case_8, align 4
  %35 = load i32, ptr %a, align 4
  %36 = load i32, ptr %b, align 4
  %37 = load i32, ptr %c, align 4
  %38 = add i32 %36, %37
  %39 = mul i32 %35, %38
  store i32 %39, ptr %case_9, align 4
  %40 = load i32, ptr %a, align 4
  %41 = icmp eq i32 %40, 0
  %42 = zext i1 %41 to i8
  %43 = trunc i8 %42 to i1
  br i1 %43, label %logical_and_rhs, label %logical_and_end

logical_and_rhs:                                  ; preds = %entry
  %44 = load i32, ptr %b, align 4
  %45 = icmp eq i32 %44, 1
  %46 = zext i1 %45 to i8
  %47 = trunc i8 %46 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %48 = phi i1 [ false, %entry ], [ %47, %logical_and_rhs ]
  %49 = zext i1 %48 to i8
  store i8 %49, ptr %case_10, align 1
  %50 = load i32, ptr %a, align 4
  %51 = load i32, ptr %b, align 4
  %52 = and i32 %50, %51
  %53 = load i32, ptr %b, align 4
  %54 = load i32, ptr %a, align 4
  %55 = and i32 %53, %54
  %56 = icmp eq i32 %52, %55
  %57 = zext i1 %56 to i8
  store i8 %57, ptr %case_11, align 1
  %58 = load i32, ptr %a, align 4
  %59 = load i32, ptr %b, align 4
  %60 = icmp slt i32 %58, %59
  %61 = zext i1 %60 to i8
  %62 = trunc i8 %61 to i1
  br i1 %62, label %logical_and_rhs1, label %logical_and_end2

logical_and_rhs1:                                 ; preds = %logical_and_end
  %63 = load i32, ptr %b, align 4
  %64 = load i32, ptr %c, align 4
  %65 = icmp slt i32 %63, %64
  %66 = zext i1 %65 to i8
  %67 = trunc i8 %66 to i1
  br label %logical_and_end2

logical_and_end2:                                 ; preds = %logical_and_rhs1, %logical_and_end
  %68 = phi i1 [ false, %logical_and_end ], [ %67, %logical_and_rhs1 ]
  %69 = zext i1 %68 to i8
  store i8 %69, ptr %case_12, align 1
  %70 = load i32, ptr %a, align 4
  %71 = load i32, ptr %b, align 4
  %72 = add i32 %70, %71
  %73 = load i32, ptr %b, align 4
  %74 = load i32, ptr %c, align 4
  %75 = add i32 %73, %74
  %76 = icmp eq i32 %72, %75
  %77 = zext i1 %76 to i8
  store i8 %77, ptr %case_13, align 1
  %78 = load i32, ptr %a, align 4
  %79 = sub i32 0, %78
  %80 = load i32, ptr %b, align 4
  %81 = sub i32 0, %80
  %82 = add i32 %79, %81
  store i32 %82, ptr %case_14, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Binary_expressions_operator_precedence_other_function() #0 {
entry:
  ret i32 1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Binary Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "binary_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Binary_expressions_integer_operations(i32 noundef %"arguments[0].first_signed_integer", i32 noundef %"arguments[1].second_signed_integer", i32 noundef %"arguments[2].first_unsigned_integer", i32 noundef %"arguments[3].second_unsigned_integer") #0 {
entry:
  %first_signed_integer = alloca i32, align 4
  %second_signed_integer = alloca i32, align 4
  %first_unsigned_integer = alloca i32, align 4
  %second_unsigned_integer = alloca i32, align 4
  %add = alloca i32, align 4
  %subtract = alloca i32, align 4
  %multiply = alloca i32, align 4
  %signed_divide = alloca i32, align 4
  %unsigned_divide = alloca i32, align 4
  %signed_modulus = alloca i32, align 4
  %unsigned_modulus = alloca i32, align 4
  %equal = alloca i8, align 1
  %not_equal = alloca i8, align 1
  %signed_less_than = alloca i8, align 1
  %unsigned_less_than = alloca i8, align 1
  %signed_less_than_or_equal_to = alloca i8, align 1
  %unsigned_less_than_or_equal_to = alloca i8, align 1
  %signed_greater_than = alloca i8, align 1
  %unsigned_greater_than = alloca i8, align 1
  %signed_greater_than_or_equal_to = alloca i8, align 1
  %unsigned_greater_than_or_equal_to = alloca i8, align 1
  %bitwise_and = alloca i32, align 4
  %bitwise_or = alloca i32, align 4
  %bitwise_xor = alloca i32, align 4
  %bit_shift_left = alloca i32, align 4
  %signed_bit_shift_right = alloca i32, align 4
  %unsigned_bit_shift_right = alloca i32, align 4
  store i32 %"arguments[0].first_signed_integer", ptr %first_signed_integer, align 4
  store i32 %"arguments[1].second_signed_integer", ptr %second_signed_integer, align 4
  store i32 %"arguments[2].first_unsigned_integer", ptr %first_unsigned_integer, align 4
  store i32 %"arguments[3].second_unsigned_integer", ptr %second_unsigned_integer, align 4
  %0 = load i32, ptr %first_signed_integer, align 4
  %1 = load i32, ptr %second_signed_integer, align 4
  %2 = add i32 %0, %1
  store i32 %2, ptr %add, align 4
  %3 = load i32, ptr %first_signed_integer, align 4
  %4 = load i32, ptr %second_signed_integer, align 4
  %5 = sub i32 %3, %4
  store i32 %5, ptr %subtract, align 4
  %6 = load i32, ptr %first_signed_integer, align 4
  %7 = load i32, ptr %second_signed_integer, align 4
  %8 = mul i32 %6, %7
  store i32 %8, ptr %multiply, align 4
  %9 = load i32, ptr %first_signed_integer, align 4
  %10 = load i32, ptr %second_signed_integer, align 4
  %11 = sdiv i32 %9, %10
  store i32 %11, ptr %signed_divide, align 4
  %12 = load i32, ptr %first_unsigned_integer, align 4
  %13 = load i32, ptr %second_unsigned_integer, align 4
  %14 = udiv i32 %12, %13
  store i32 %14, ptr %unsigned_divide, align 4
  %15 = load i32, ptr %first_signed_integer, align 4
  %16 = load i32, ptr %second_signed_integer, align 4
  %17 = srem i32 %15, %16
  store i32 %17, ptr %signed_modulus, align 4
  %18 = load i32, ptr %first_unsigned_integer, align 4
  %19 = load i32, ptr %second_unsigned_integer, align 4
  %20 = urem i32 %18, %19
  store i32 %20, ptr %unsigned_modulus, align 4
  %21 = load i32, ptr %first_signed_integer, align 4
  %22 = load i32, ptr %second_signed_integer, align 4
  %23 = icmp eq i32 %21, %22
  %24 = zext i1 %23 to i8
  store i8 %24, ptr %equal, align 1
  %25 = load i32, ptr %first_signed_integer, align 4
  %26 = load i32, ptr %second_signed_integer, align 4
  %27 = icmp ne i32 %25, %26
  %28 = zext i1 %27 to i8
  store i8 %28, ptr %not_equal, align 1
  %29 = load i32, ptr %first_signed_integer, align 4
  %30 = load i32, ptr %second_signed_integer, align 4
  %31 = icmp slt i32 %29, %30
  %32 = zext i1 %31 to i8
  store i8 %32, ptr %signed_less_than, align 1
  %33 = load i32, ptr %first_unsigned_integer, align 4
  %34 = load i32, ptr %second_unsigned_integer, align 4
  %35 = icmp ult i32 %33, %34
  %36 = zext i1 %35 to i8
  store i8 %36, ptr %unsigned_less_than, align 1
  %37 = load i32, ptr %first_signed_integer, align 4
  %38 = load i32, ptr %second_signed_integer, align 4
  %39 = icmp sle i32 %37, %38
  %40 = zext i1 %39 to i8
  store i8 %40, ptr %signed_less_than_or_equal_to, align 1
  %41 = load i32, ptr %first_unsigned_integer, align 4
  %42 = load i32, ptr %second_unsigned_integer, align 4
  %43 = icmp ule i32 %41, %42
  %44 = zext i1 %43 to i8
  store i8 %44, ptr %unsigned_less_than_or_equal_to, align 1
  %45 = load i32, ptr %first_signed_integer, align 4
  %46 = load i32, ptr %second_signed_integer, align 4
  %47 = icmp sgt i32 %45, %46
  %48 = zext i1 %47 to i8
  store i8 %48, ptr %signed_greater_than, align 1
  %49 = load i32, ptr %first_unsigned_integer, align 4
  %50 = load i32, ptr %second_unsigned_integer, align 4
  %51 = icmp ugt i32 %49, %50
  %52 = zext i1 %51 to i8
  store i8 %52, ptr %unsigned_greater_than, align 1
  %53 = load i32, ptr %first_signed_integer, align 4
  %54 = load i32, ptr %second_signed_integer, align 4
  %55 = icmp sge i32 %53, %54
  %56 = zext i1 %55 to i8
  store i8 %56, ptr %signed_greater_than_or_equal_to, align 1
  %57 = load i32, ptr %first_unsigned_integer, align 4
  %58 = load i32, ptr %second_unsigned_integer, align 4
  %59 = icmp uge i32 %57, %58
  %60 = zext i1 %59 to i8
  store i8 %60, ptr %unsigned_greater_than_or_equal_to, align 1
  %61 = load i32, ptr %first_signed_integer, align 4
  %62 = load i32, ptr %second_signed_integer, align 4
  %63 = and i32 %61, %62
  store i32 %63, ptr %bitwise_and, align 4
  %64 = load i32, ptr %first_signed_integer, align 4
  %65 = load i32, ptr %second_signed_integer, align 4
  %66 = or i32 %64, %65
  store i32 %66, ptr %bitwise_or, align 4
  %67 = load i32, ptr %first_signed_integer, align 4
  %68 = load i32, ptr %second_signed_integer, align 4
  %69 = xor i32 %67, %68
  store i32 %69, ptr %bitwise_xor, align 4
  %70 = load i32, ptr %first_signed_integer, align 4
  %71 = load i32, ptr %second_signed_integer, align 4
  %72 = shl i32 %70, %71
  store i32 %72, ptr %bit_shift_left, align 4
  %73 = load i32, ptr %first_signed_integer, align 4
  %74 = load i32, ptr %second_signed_integer, align 4
  %75 = ashr i32 %73, %74
  store i32 %75, ptr %signed_bit_shift_right, align 4
  %76 = load i32, ptr %first_unsigned_integer, align 4
  %77 = load i32, ptr %second_unsigned_integer, align 4
  %78 = lshr i32 %76, %77
  store i32 %78, ptr %unsigned_bit_shift_right, align 4
  ret void
}

; Function Attrs: convergent
define void @Binary_expressions_boolean_operations(i1 noundef zeroext %"arguments[0].first_boolean", i1 noundef zeroext %"arguments[1].second_boolean") #0 {
entry:
  %first_boolean = alloca i8, align 1
  %second_boolean = alloca i8, align 1
  %equal = alloca i8, align 1
  %not_equal = alloca i8, align 1
  %logical_and = alloca i8, align 1
  %logical_or = alloca i8, align 1
  %mix = alloca i8, align 1
  %mix_0 = alloca i8, align 1
  %mix_1 = alloca i8, align 1
  %0 = zext i1 %"arguments[0].first_boolean" to i8
  store i8 %0, ptr %first_boolean, align 1
  %1 = zext i1 %"arguments[1].second_boolean" to i8
  store i8 %1, ptr %second_boolean, align 1
  %2 = load i8, ptr %first_boolean, align 1
  %3 = load i8, ptr %second_boolean, align 1
  %4 = icmp eq i8 %2, %3
  %5 = zext i1 %4 to i8
  store i8 %5, ptr %equal, align 1
  %6 = load i8, ptr %first_boolean, align 1
  %7 = load i8, ptr %second_boolean, align 1
  %8 = icmp ne i8 %6, %7
  %9 = zext i1 %8 to i8
  store i8 %9, ptr %not_equal, align 1
  %10 = load i8, ptr %first_boolean, align 1
  %11 = trunc i8 %10 to i1
  br i1 %11, label %logical_and_rhs, label %logical_and_end

logical_and_rhs:                                  ; preds = %entry
  %12 = load i8, ptr %second_boolean, align 1
  %13 = trunc i8 %12 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %14 = phi i1 [ false, %entry ], [ %13, %logical_and_rhs ]
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %logical_and, align 1
  %16 = load i8, ptr %first_boolean, align 1
  %17 = trunc i8 %16 to i1
  br i1 %17, label %logical_or_end, label %logical_or_rhs

logical_or_rhs:                                   ; preds = %logical_and_end
  %18 = load i8, ptr %second_boolean, align 1
  %19 = trunc i8 %18 to i1
  br label %logical_or_end

logical_or_end:                                   ; preds = %logical_or_rhs, %logical_and_end
  %20 = phi i1 [ true, %logical_and_end ], [ %19, %logical_or_rhs ]
  %21 = zext i1 %20 to i8
  store i8 %21, ptr %logical_or, align 1
  %22 = load i8, ptr %first_boolean, align 1
  %23 = trunc i8 %22 to i1
  br i1 %23, label %logical_and_rhs1, label %logical_and_end2

logical_and_rhs1:                                 ; preds = %logical_or_end
  %24 = load i8, ptr %first_boolean, align 1
  %25 = load i8, ptr %second_boolean, align 1
  %26 = icmp eq i8 %24, %25
  %27 = zext i1 %26 to i8
  %28 = trunc i8 %27 to i1
  br label %logical_and_end2

logical_and_end2:                                 ; preds = %logical_and_rhs1, %logical_or_end
  %29 = phi i1 [ false, %logical_or_end ], [ %28, %logical_and_rhs1 ]
  %30 = zext i1 %29 to i8
  store i8 %30, ptr %mix, align 1
  %31 = load i8, ptr %first_boolean, align 1
  %32 = trunc i8 %31 to i1
  br i1 %32, label %logical_or_end4, label %logical_or_rhs3

logical_or_rhs3:                                  ; preds = %logical_and_end2
  %33 = load i8, ptr %first_boolean, align 1
  %34 = load i8, ptr %second_boolean, align 1
  %35 = icmp ne i8 %33, %34
  %36 = zext i1 %35 to i8
  %37 = trunc i8 %36 to i1
  br label %logical_or_end4

logical_or_end4:                                  ; preds = %logical_or_rhs3, %logical_and_end2
  %38 = phi i1 [ true, %logical_and_end2 ], [ %37, %logical_or_rhs3 ]
  %39 = zext i1 %38 to i8
  store i8 %39, ptr %mix_0, align 1
  %40 = load i8, ptr %first_boolean, align 1
  %41 = load i8, ptr %second_boolean, align 1
  %42 = icmp eq i8 %40, %41
  %43 = zext i1 %42 to i8
  %44 = trunc i8 %43 to i1
  br i1 %44, label %logical_and_rhs5, label %logical_and_end6

logical_and_rhs5:                                 ; preds = %logical_or_end4
  %45 = load i8, ptr %first_boolean, align 1
  %46 = trunc i8 %45 to i1
  br label %logical_and_end6

logical_and_end6:                                 ; preds = %logical_and_rhs5, %logical_or_end4
  %47 = phi i1 [ false, %logical_or_end4 ], [ %46, %logical_and_rhs5 ]
  %48 = zext i1 %47 to i8
  store i8 %48, ptr %mix_1, align 1
  ret void
}

; Function Attrs: convergent
define void @Binary_expressions_float32_operations(float noundef %"arguments[0].first_float", float noundef %"arguments[1].second_float") #0 {
entry:
  %first_float = alloca float, align 4
  %second_float = alloca float, align 4
  %add = alloca float, align 4
  %subtract = alloca float, align 4
  %multiply = alloca float, align 4
  %divide = alloca float, align 4
  %modulus = alloca float, align 4
  %equal = alloca i8, align 1
  %not_equal = alloca i8, align 1
  %less_than = alloca i8, align 1
  %less_than_or_equal_to = alloca i8, align 1
  %greater_than = alloca i8, align 1
  %greater_than_or_equal_to = alloca i8, align 1
  store float %"arguments[0].first_float", ptr %first_float, align 4
  store float %"arguments[1].second_float", ptr %second_float, align 4
  %0 = load float, ptr %first_float, align 4
  %1 = load float, ptr %second_float, align 4
  %2 = fadd float %0, %1
  store float %2, ptr %add, align 4
  %3 = load float, ptr %first_float, align 4
  %4 = load float, ptr %second_float, align 4
  %5 = fsub float %3, %4
  store float %5, ptr %subtract, align 4
  %6 = load float, ptr %first_float, align 4
  %7 = load float, ptr %second_float, align 4
  %8 = fmul float %6, %7
  store float %8, ptr %multiply, align 4
  %9 = load float, ptr %first_float, align 4
  %10 = load float, ptr %second_float, align 4
  %11 = fdiv float %9, %10
  store float %11, ptr %divide, align 4
  %12 = load float, ptr %first_float, align 4
  %13 = load float, ptr %second_float, align 4
  %14 = frem float %12, %13
  store float %14, ptr %modulus, align 4
  %15 = load float, ptr %first_float, align 4
  %16 = load float, ptr %second_float, align 4
  %17 = fcmp oeq float %15, %16
  %18 = zext i1 %17 to i8
  store i8 %18, ptr %equal, align 1
  %19 = load float, ptr %first_float, align 4
  %20 = load float, ptr %second_float, align 4
  %21 = fcmp une float %19, %20
  %22 = zext i1 %21 to i8
  store i8 %22, ptr %not_equal, align 1
  %23 = load float, ptr %first_float, align 4
  %24 = load float, ptr %second_float, align 4
  %25 = fcmp olt float %23, %24
  %26 = zext i1 %25 to i8
  store i8 %26, ptr %less_than, align 1
  %27 = load float, ptr %first_float, align 4
  %28 = load float, ptr %second_float, align 4
  %29 = fcmp ole float %27, %28
  %30 = zext i1 %29 to i8
  store i8 %30, ptr %less_than_or_equal_to, align 1
  %31 = load float, ptr %first_float, align 4
  %32 = load float, ptr %second_float, align 4
  %33 = fcmp ogt float %31, %32
  %34 = zext i1 %33 to i8
  store i8 %34, ptr %greater_than, align 1
  %35 = load float, ptr %first_float, align 4
  %36 = load float, ptr %second_float, align 4
  %37 = fcmp oge float %35, %36
  %38 = zext i1 %37 to i8
  store i8 %38, ptr %greater_than_or_equal_to, align 1
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // A `Bool` has one representation, `i8`, whoever produced it. These are the expressions that
  // mix a `Bool` read from memory with one computed in a register: each used to reach LLVM with
  // mismatched operand types and abort the compiler inside `icmp` or `phi`.
  TEST_CASE("Compile Boolean Representation", "[LLVM_IR]")
  {
    char const* const input_file = "boolean_representation.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i1 @Boolean_representation_mixed_not_equal(i1 noundef zeroext %"arguments[0].flag", i32 noundef %"arguments[1].first", i32 noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i32 %"arguments[1].first", ptr %first, align 4
  store i32 %"arguments[2].second", ptr %second, align 4
  %1 = load i8, ptr %flag, align 1
  %2 = load i32, ptr %first, align 4
  %3 = load i32, ptr %second, align 4
  %4 = icmp eq i32 %2, %3
  %5 = zext i1 %4 to i8
  %6 = icmp ne i8 %1, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  ret i1 %8
}

; Function Attrs: convergent
define i1 @Boolean_representation_mixed_equal(i1 noundef zeroext %"arguments[0].flag", i32 noundef %"arguments[1].first", i32 noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i32 %"arguments[1].first", ptr %first, align 4
  store i32 %"arguments[2].second", ptr %second, align 4
  %1 = load i8, ptr %flag, align 1
  %2 = load i32, ptr %first, align 4
  %3 = load i32, ptr %second, align 4
  %4 = icmp eq i32 %2, %3
  %5 = zext i1 %4 to i8
  %6 = icmp eq i8 %1, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  ret i1 %8
}

; Function Attrs: convergent
define i1 @Boolean_representation_mixed_not_equal_reversed(i1 noundef zeroext %"arguments[0].flag", i32 noundef %"arguments[1].first", i32 noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i32 %"arguments[1].first", ptr %first, align 4
  store i32 %"arguments[2].second", ptr %second, align 4
  %1 = load i32, ptr %first, align 4
  %2 = load i32, ptr %second, align 4
  %3 = icmp eq i32 %1, %2
  %4 = zext i1 %3 to i8
  %5 = load i8, ptr %flag, align 1
  %6 = icmp ne i8 %4, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  ret i1 %8
}

; Function Attrs: convergent
define i1 @Boolean_representation_mixed_with_not(i1 noundef zeroext %"arguments[0].first_boolean", i1 noundef zeroext %"arguments[1].second_boolean") #0 {
entry:
  %first_boolean = alloca i8, align 1
  %second_boolean = alloca i8, align 1
  %0 = zext i1 %"arguments[0].first_boolean" to i8
  store i8 %0, ptr %first_boolean, align 1
  %1 = zext i1 %"arguments[1].second_boolean" to i8
  store i8 %1, ptr %second_boolean, align 1
  %2 = load i8, ptr %first_boolean, align 1
  %3 = load i8, ptr %second_boolean, align 1
  %4 = icmp eq i8 %3, 0
  %5 = zext i1 %4 to i8
  %6 = icmp ne i8 %2, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  ret i1 %8
}

; Function Attrs: convergent
define i1 @Boolean_representation_mixed_ternary(i1 noundef zeroext %"arguments[0].flag", i32 noundef %"arguments[1].first", i32 noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i32 %"arguments[1].first", ptr %first, align 4
  store i32 %"arguments[2].second", ptr %second, align 4
  %1 = load i8, ptr %flag, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %3 = load i32, ptr %first, align 4
  %4 = load i32, ptr %second, align 4
  %5 = icmp eq i32 %3, %4
  %6 = zext i1 %5 to i8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %7 = load i8, ptr %flag, align 1
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %8 = phi i8 [ %6, %ternary_condition_then ], [ %7, %ternary_condition_else ]
  %9 = trunc i8 %8 to i1
  ret i1 %9
}

; Function Attrs: convergent
define i32 @Boolean_representation_mixed_condition(i1 noundef zeroext %"arguments[0].flag", i32 noundef %"arguments[1].first", i32 noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i32 %"arguments[1].first", ptr %first, align 4
  store i32 %"arguments[2].second", ptr %second, align 4
  %1 = load i8, ptr %flag, align 1
  %2 = load i32, ptr %first, align 4
  %3 = load i32, ptr %second, align 4
  %4 = icmp eq i32 %2, %3
  %5 = zext i1 %4 to i8
  %6 = icmp ne i8 %1, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br i1 %8, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  ret i32 1

if_s1_after:                                      ; preds = %entry
  ret i32 0
}

; Function Attrs: convergent
define i1 @Boolean_representation_comparison_in_variable(i32 noundef %"arguments[0].first", i32 noundef %"arguments[1].second") #0 {
entry:
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %same = alloca i8, align 1
  store i32 %"arguments[0].first", ptr %first, align 4
  store i32 %"arguments[1].second", ptr %second, align 4
  %0 = load i32, ptr %first, align 4
  %1 = load i32, ptr %second, align 4
  %2 = icmp eq i32 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %same, align 1
  %4 = load i8, ptr %same, align 1
  %5 = trunc i8 %4 to i1
  ret i1 %5
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Binary Expressions Types", "[LLVM_IR]")
  {
    char const* const input_file = "binary_expressions_types.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Binary_expression_types_run() #0 {
entry:
  %p0 = alloca ptr, align 8
  %v0 = alloca i8, align 1
  store ptr null, ptr %p0, align 8
  %0 = load ptr, ptr %p0, align 8
  %1 = icmp eq ptr %0, null
  %2 = zext i1 %1 to i8
  store i8 %2, ptr %v0, align 1
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // Pointer mutability must not take part in the operand compatibility check: the address-of
  // operator produces a non-mutable pointer during code generation, so comparing it against a
  // mutable pointer used to be rejected as a type mismatch long after validation had accepted it.
  TEST_CASE("Compile Binary Expressions Pointer Mutability", "[LLVM_IR]")
  {
    char const* const input_file = "binary_expressions_pointer_mutability.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Binary_expression_pointer_mutability_run() #0 {
entry:
  %a = alloca i32, align 4
  %v0 = alloca i8, align 1
  store i32 0, ptr %a, align 4
  %0 = call ptr @Binary_expression_pointer_mutability_get_pointer(ptr noundef %a)
  %1 = icmp eq ptr %0, %a
  %2 = zext i1 %1 to i8
  store i8 %2, ptr %v0, align 1
  ret void
}

; Function Attrs: convergent
define private ptr @Binary_expression_pointer_mutability_get_pointer(ptr noundef %"arguments[0].p") #0 {
entry:
  %p = alloca ptr, align 8
  store ptr %"arguments[0].p", ptr %p, align 8
  %0 = load ptr, ptr %p, align 8
  ret ptr %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Bit Fields", "[LLVM_IR]")
  {
    char const* const input_file = "bit_fields.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.bit_fields_My_struct = type { i64 }

; Function Attrs: convergent
define private i64 @bit_fields_run(i64 noundef %"arguments[0].parameter") #0 {
entry:
  %0 = alloca %struct.bit_fields_My_struct, align 8
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i32, align 4
  %d = alloca i32, align 4
  %e = alloca i32, align 4
  %mutable_instance = alloca %struct.bit_fields_My_struct, align 8
  %instance = alloca %struct.bit_fields_My_struct, align 8
  %instance_2 = alloca %struct.bit_fields_My_struct, align 8
  %1 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  store i64 %"arguments[0].parameter", ptr %1, align 8
  %2 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  %3 = load i32, ptr %2, align 4
  %4 = lshr i32 %3, 0
  %5 = and i32 %4, 16777215
  store i32 %5, ptr %a, align 4
  %6 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  %7 = load i32, ptr %6, align 4
  %8 = lshr i32 %7, 24
  %9 = and i32 %8, 255
  store i32 %9, ptr %b, align 4
  %10 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  %11 = load i32, ptr %10, align 4
  %12 = lshr i32 %11, 32
  %13 = and i32 %12, 4095
  store i32 %13, ptr %c, align 4
  %14 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  %15 = load i32, ptr %14, align 4
  %16 = lshr i32 %15, 44
  %17 = and i32 %16, 255
  store i32 %17, ptr %d, align 4
  %18 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %0, i32 0, i32 0
  %19 = load i32, ptr %18, align 4
  %20 = lshr i32 %19, 52
  %21 = and i32 %20, 4095
  store i32 %21, ptr %e, align 4
  %22 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %23 = load i32, ptr %22, align 4
  %24 = and i32 %23, -16777216
  %25 = or i32 %24, 0
  store i32 %25, ptr %22, align 4
  %26 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %27 = load i32, ptr %26, align 4
  %28 = and i32 %27, 16777215
  %29 = or i32 %28, 0
  store i32 %29, ptr %26, align 4
  %30 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %31 = load i32, ptr %30, align 4
  %32 = and i32 %31, -4096
  %33 = or i32 %32, poison
  store i32 %33, ptr %30, align 4
  %34 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %35 = load i32, ptr %34, align 4
  %36 = and i32 %35, -1044481
  %37 = or i32 %36, poison
  store i32 %37, ptr %34, align 4
  %38 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %39 = load i32, ptr %38, align 4
  %40 = and i32 %39, 1048575
  %41 = or i32 %40, poison
  store i32 %41, ptr %38, align 4
  %42 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %43 = load i32, ptr %42, align 4
  %44 = lshr i32 %43, 0
  %45 = and i32 %44, 16777215
  %46 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %47 = load i32, ptr %46, align 4
  %48 = and i32 %47, -16777216
  %49 = or i32 %48, 1
  store i32 %49, ptr %46, align 4
  %50 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %51 = load i32, ptr %50, align 4
  %52 = lshr i32 %51, 24
  %53 = and i32 %52, 255
  %54 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %55 = load i32, ptr %54, align 4
  %56 = and i32 %55, 16777215
  %57 = or i32 %56, 33554432
  store i32 %57, ptr %54, align 4
  %58 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %59 = load i32, ptr %58, align 4
  %60 = lshr i32 %59, 32
  %61 = and i32 %60, 4095
  %62 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %mutable_instance, i32 0, i32 0
  %63 = load i32, ptr %62, align 4
  %64 = and i32 %63, -4096
  %65 = or i32 %64, poison
  store i32 %65, ptr %62, align 4
  %66 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %67 = load i32, ptr %66, align 4
  %68 = and i32 %67, -16777216
  %69 = or i32 %68, 1
  store i32 %69, ptr %66, align 4
  %70 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %71 = load i32, ptr %70, align 4
  %72 = and i32 %71, 16777215
  %73 = or i32 %72, 33554432
  store i32 %73, ptr %70, align 4
  %74 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %75 = load i32, ptr %74, align 4
  %76 = and i32 %75, -4096
  %77 = or i32 %76, poison
  store i32 %77, ptr %74, align 4
  %78 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %79 = load i32, ptr %78, align 4
  %80 = and i32 %79, -1044481
  %81 = or i32 %80, poison
  store i32 %81, ptr %78, align 4
  %82 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %83 = load i32, ptr %82, align 4
  %84 = and i32 %83, 1048575
  %85 = or i32 %84, poison
  store i32 %85, ptr %82, align 4
  %86 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance_2, i32 0, i32 0
  %87 = load i32, ptr %86, align 4
  %88 = and i32 %87, -16777216
  %89 = or i32 %88, 1
  store i32 %89, ptr %86, align 4
  %90 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance_2, i32 0, i32 0
  %91 = load i32, ptr %90, align 4
  %92 = and i32 %91, 16777215
  %93 = or i32 %92, 0
  store i32 %93, ptr %90, align 4
  %94 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance_2, i32 0, i32 0
  %95 = load i32, ptr %94, align 4
  %96 = and i32 %95, -4096
  %97 = or i32 %96, poison
  store i32 %97, ptr %94, align 4
  %98 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance_2, i32 0, i32 0
  %99 = load i32, ptr %98, align 4
  %100 = and i32 %99, -1044481
  %101 = or i32 %100, poison
  store i32 %101, ptr %98, align 4
  %102 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance_2, i32 0, i32 0
  %103 = load i32, ptr %102, align 4
  %104 = and i32 %103, 1048575
  %105 = or i32 %104, poison
  store i32 %105, ptr %102, align 4
  %106 = getelementptr inbounds %struct.bit_fields_My_struct, ptr %instance, i32 0, i32 0
  %107 = load i64, ptr %106, align 8
  ret i64 %107
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Block Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "block_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Block_expressions_run_blocks() #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %b1 = alloca i32, align 4
  store i32 0, ptr %a, align 4
  %0 = load i32, ptr %a, align 4
  store i32 %0, ptr %b, align 4
  %1 = load i32, ptr %a, align 4
  store i32 %1, ptr %b1, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Booleans", "[LLVM_IR]")
  {
    char const* const input_file = "booleans.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Booleans_foo() #0 {
entry:
  %my_true_boolean = alloca i8, align 1
  %my_false_boolean = alloca i8, align 1
  store i8 1, ptr %my_true_boolean, align 1
  store i8 0, ptr %my_false_boolean, align 1
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Break Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "break_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [3 x i8] c"%d\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @Break_expressions_run_breaks(i32 noundef %"arguments[0].size") #0 {
entry:
  %size = alloca i32, align 4
  %index = alloca i32, align 4
  %index1 = alloca i32, align 4
  %index_2 = alloca i32, align 4
  %index8 = alloca i32, align 4
  %index_213 = alloca i32, align 4
  store i32 %"arguments[0].size", ptr %size, align 4
  store i32 0, ptr %index, align 4
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %entry
  %0 = load i32, ptr %size, align 4
  %1 = load i32, ptr %index, align 4
  %2 = icmp slt i32 %1, %0
  %3 = zext i1 %2 to i8
  %4 = trunc i8 %3 to i1
  br i1 %4, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  %5 = load i32, ptr %index, align 4
  %6 = icmp sgt i32 %5, 4
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br i1 %8, label %if_s0_then, label %if_s1_after

for_loop_update_index:                            ; preds = %if_s1_after
  %9 = load i32, ptr %index, align 4
  %10 = add i32 %9, 1
  store i32 %10, ptr %index, align 4
  br label %for_loop_condition

for_loop_after:                                   ; preds = %if_s0_then, %for_loop_condition
  store i32 0, ptr %index1, align 4
  br label %for_loop_condition2

if_s0_then:                                       ; preds = %for_loop_then
  br label %for_loop_after

if_s1_after:                                      ; preds = %for_loop_then
  %11 = load i32, ptr %index, align 4
  call void @Break_expressions_print_integer(i32 noundef %11)
  br label %for_loop_update_index

for_loop_condition2:                              ; preds = %for_loop_update_index4, %for_loop_after
  %12 = load i32, ptr %size, align 4
  %13 = load i32, ptr %index1, align 4
  %14 = icmp slt i32 %13, %12
  %15 = zext i1 %14 to i8
  %16 = trunc i8 %15 to i1
  br i1 %16, label %for_loop_then3, label %for_loop_after5

for_loop_then3:                                   ; preds = %for_loop_condition2
  store i32 0, ptr %index_2, align 4
  br label %while_loop_condition

for_loop_update_index4:                           ; preds = %while_loop_after
  %17 = load i32, ptr %index1, align 4
  %18 = add i32 %17, 1
  store i32 %18, ptr %index1, align 4
  br label %for_loop_condition2

for_loop_after5:                                  ; preds = %for_loop_condition2
  store i32 0, ptr %index8, align 4
  br label %for_loop_condition9

while_loop_condition:                             ; preds = %if_s1_after7, %for_loop_then3
  %19 = load i32, ptr %index_2, align 4
  %20 = load i32, ptr %size, align 4
  %21 = icmp slt i32 %19, %20
  %22 = zext i1 %21 to i8
  %23 = trunc i8 %22 to i1
  br i1 %23, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  %24 = load i32, ptr %index1, align 4
  %25 = icmp sgt i32 %24, 3
  %26 = zext i1 %25 to i8
  %27 = trunc i8 %26 to i1
  br i1 %27, label %if_s0_then6, label %if_s1_after7

while_loop_after:                                 ; preds = %if_s0_then6, %while_loop_condition
  %28 = load i32, ptr %index1, align 4
  call void @Break_expressions_print_integer(i32 noundef %28)
  br label %for_loop_update_index4

if_s0_then6:                                      ; preds = %while_loop_then
  br label %while_loop_after

if_s1_after7:                                     ; preds = %while_loop_then
  %29 = load i32, ptr %index_2, align 4
  call void @Break_expressions_print_integer(i32 noundef %29)
  %30 = load i32, ptr %index1, align 4
  %31 = add i32 %30, 1
  store i32 %31, ptr %index1, align 4
  br label %while_loop_condition

for_loop_condition9:                              ; preds = %for_loop_update_index11, %for_loop_after5
  %32 = load i32, ptr %size, align 4
  %33 = load i32, ptr %index8, align 4
  %34 = icmp slt i32 %33, %32
  %35 = zext i1 %34 to i8
  %36 = trunc i8 %35 to i1
  br i1 %36, label %for_loop_then10, label %for_loop_after12

for_loop_then10:                                  ; preds = %for_loop_condition9
  store i32 0, ptr %index_213, align 4
  br label %while_loop_condition14

for_loop_update_index11:                          ; preds = %while_loop_after16
  %37 = load i32, ptr %index8, align 4
  %38 = add i32 %37, 1
  store i32 %38, ptr %index8, align 4
  br label %for_loop_condition9

for_loop_after12:                                 ; preds = %if_s0_then17, %for_loop_condition9
  ret void

while_loop_condition14:                           ; preds = %if_s1_after18, %for_loop_then10
  %39 = load i32, ptr %index_213, align 4
  %40 = load i32, ptr %size, align 4
  %41 = icmp slt i32 %39, %40
  %42 = zext i1 %41 to i8
  %43 = trunc i8 %42 to i1
  br i1 %43, label %while_loop_then15, label %while_loop_after16

while_loop_then15:                                ; preds = %while_loop_condition14
  %44 = load i32, ptr %index8, align 4
  %45 = icmp sgt i32 %44, 3
  %46 = zext i1 %45 to i8
  %47 = trunc i8 %46 to i1
  br i1 %47, label %if_s0_then17, label %if_s1_after18

while_loop_after16:                               ; preds = %while_loop_condition14
  %48 = load i32, ptr %index8, align 4
  call void @Break_expressions_print_integer(i32 noundef %48)
  br label %for_loop_update_index11

if_s0_then17:                                     ; preds = %while_loop_then15
  br label %for_loop_after12

if_s1_after18:                                    ; preds = %while_loop_then15
  %49 = load i32, ptr %index_213, align 4
  call void @Break_expressions_print_integer(i32 noundef %49)
  %50 = load i32, ptr %index8, align 4
  %51 = add i32 %50, 1
  store i32 %51, ptr %index8, align 4
  br label %while_loop_condition14
}

; Function Attrs: convergent
define private void @Break_expressions_print_integer(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = call i32 (ptr, ...) @printf(ptr noundef @global_0, i32 noundef %0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Cast Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "cast_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Cast_expressions_run(i32 noundef %"arguments[0].first", i32 noundef %"arguments[1].second", i32 noundef %"arguments[2].third") #0 {
entry:
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %third = alloca i32, align 4
  %a = alloca i32, align 4
  %b = alloca i8, align 1
  %c = alloca i32, align 4
  %d = alloca i32, align 4
  %e = alloca i32, align 4
  store i32 %"arguments[0].first", ptr %first, align 4
  store i32 %"arguments[1].second", ptr %second, align 4
  store i32 %"arguments[2].third", ptr %third, align 4
  store i32 1, ptr %a, align 4
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %first, align 4
  %2 = icmp eq i32 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %b, align 1
  %4 = load i32, ptr %second, align 4
  store i32 %4, ptr %c, align 4
  %5 = load i32, ptr %a, align 4
  store i32 %5, ptr %d, align 4
  %6 = load i32, ptr %third, align 4
  store i32 %6, ptr %e, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Comment Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "comment_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Comment_expressions_comment_expressions() #0 {
entry:
  %index = alloca i32, align 4
  br i1 true, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %entry
  store i32 0, ptr %index, align 4
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %if_s1_after
  %0 = load i32, ptr %index, align 4
  %1 = icmp slt i32 %0, 3
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %4 = load i32, ptr %index, align 4
  %5 = add i32 %4, 1
  store i32 %5, ptr %index, align 4
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  br label %while_loop_condition

while_loop_condition:                             ; preds = %while_loop_then, %for_loop_after
  br i1 false, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  br label %while_loop_condition

while_loop_after:                                 ; preds = %while_loop_condition
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Compile Time For", "[LLVM_IR]")
  {
    char const* const input_file = "compile_time_for.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @compile_time_for_foo(i64 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i64, align 8
  store i64 %"arguments[0].index", ptr %index, align 8
  ret void
}

; Function Attrs: convergent
define private void @compile_time_for_run() #0 {
entry:
  call void @compile_time_for_foo(i64 noundef 0)
  call void @compile_time_for_foo(i64 noundef 1)
  call void @compile_time_for_foo(i64 noundef 2)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Compile Time If", "[LLVM_IR]")
  {
    char const* const input_file = "compile_time_if.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@compile_time_if_g_debug = constant i8 1

; Function Attrs: convergent
define i32 @compile_time_if_run_0() #0 {
entry:
  ret i32 0
}

; Function Attrs: convergent
define i32 @compile_time_if_run_1() #0 {
entry:
  ret i32 3
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Constant Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "constant_expressions.iris";
    
    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "constant_expressions";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(

typedef unsigned long long My_flags;
static const My_flags g_global_0 = 0x800000000ULL;
const My_flags g_global_1 = 0x000000001ULL;
My_flags g_global_2 = 0x000000002ULL;
My_flags g_global_unused = 0x000000003ULL;
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "my_module", header_module_file_path }
    };

    char const* const expected_llvm_ir = R"(
@g_global_1 = external constant i64
@g_global_2 = external global i64
@Constant_expressions_g_global_0 = constant i32 0
@Constant_expressions_g_global_1 = global i32 0

; Function Attrs: convergent
define void @Constant_expressions_run() #0 {
entry:
  %v0 = alloca i64, align 8
  %v1 = alloca i64, align 8
  %v2 = alloca i64, align 8
  store i64 34359738368, ptr %v0, align 8
  %0 = load i64, ptr @g_global_1, align 8
  store i64 %0, ptr %v1, align 8
  %1 = load i64, ptr @g_global_2, align 8
  store i64 %1, ptr %v2, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Array Bounds Checks 0", "[LLVM_IR]")
  {
    char const* const input_file = "bounds_check_0.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

@iris_error_string = private unnamed_addr constant [95 x i8] c"bounds_check_0.iris:11:12: Out-of-bounds array slice access in 'Bounds_check_0.access_slice'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [104 x i8] c"bounds_check_0.iris:17:12: Out-of-bounds constant array access in 'Bounds_check_0.access_fixed_array'!\0A\00"

; Function Attrs: convergent
define i32 @Bounds_check_0_access_slice(ptr %"arguments[0].integers_0", i64 %"arguments[0].integers_1", i32 noundef %"arguments[1].index") #0 {
entry:
  %integers = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %index = alloca i32, align 4
  %0 = getelementptr inbounds { ptr, i64 }, ptr %integers, i32 0, i32 0
  store ptr %"arguments[0].integers_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %integers, i32 0, i32 1
  store i64 %"arguments[0].integers_1", ptr %1, align 8
  store i32 %"arguments[1].index", ptr %index, align 4
  %2 = load i32, ptr %index, align 4
  %3 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 1
  %4 = load i64, ptr %3, align 8
  %bounds_check_index = zext i32 %2 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, %4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %5 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %integers, i32 0, i32 0
  %6 = load ptr, ptr %5, align 8
  %array_slice_element_pointer = getelementptr i32, ptr %6, i32 %2
  %7 = load i32, ptr %array_slice_element_pointer, align 4
  ret i32 %7

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %8 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %9 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i32 @Bounds_check_0_access_fixed_array(i32 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i32, align 4
  %a = alloca [4 x i32], align 4
  store i32 %"arguments[0].index", ptr %index, align 4
  %array_element_pointer = getelementptr [4 x i32], ptr %a, i32 0, i32 0
  store i32 0, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [4 x i32], ptr %a, i32 0, i32 1
  store i32 1, ptr %array_element_pointer1, align 4
  %array_element_pointer2 = getelementptr [4 x i32], ptr %a, i32 0, i32 2
  store i32 2, ptr %array_element_pointer2, align 4
  %array_element_pointer3 = getelementptr [4 x i32], ptr %a, i32 0, i32 3
  store i32 3, ptr %array_element_pointer3, align 4
  %0 = load i32, ptr %index, align 4
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, 4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %array_element_pointer4 = getelementptr [4 x i32], ptr %a, i32 0, i32 %0
  %1 = load i32, ptr %array_element_pointer4, align 4
  ret i32 %1

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %2 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %3 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  // The MSVC runtime has no exported 'stderr' object, so the diagnostic path resolves it through
  // __acrt_iob_func(2) instead of loading a global. Windows is the primary target, so pin that here.
  TEST_CASE("Compile Array Bounds Checks 0 x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const input_file = "bounds_check_0.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

@iris_error_string = private unnamed_addr constant [95 x i8] c"bounds_check_0.iris:11:12: Out-of-bounds array slice access in 'Bounds_check_0.access_slice'!\0A\00"
@iris_error_string.1 = private unnamed_addr constant [104 x i8] c"bounds_check_0.iris:17:12: Out-of-bounds constant array access in 'Bounds_check_0.access_fixed_array'!\0A\00"

; Function Attrs: convergent
define i32 @Bounds_check_0_access_slice(ptr noundef %"arguments[0].integers", i32 noundef %"arguments[1].index") #0 {
entry:
  %index = alloca i32, align 4
  store i32 %"arguments[1].index", ptr %index, align 4
  %0 = load i32, ptr %index, align 4
  %1 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %"arguments[0].integers", i32 0, i32 1
  %2 = load i64, ptr %1, align 8
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, %2
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %3 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %"arguments[0].integers", i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %array_slice_element_pointer = getelementptr i32, ptr %4, i32 %0
  %5 = load i32, ptr %array_slice_element_pointer, align 4
  ret i32 %5

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = call ptr @__acrt_iob_func(i32 2)
  %6 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %7 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i32 @Bounds_check_0_access_fixed_array(i32 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i32, align 4
  %a = alloca [4 x i32], align 4
  store i32 %"arguments[0].index", ptr %index, align 4
  %array_element_pointer = getelementptr [4 x i32], ptr %a, i32 0, i32 0
  store i32 0, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [4 x i32], ptr %a, i32 0, i32 1
  store i32 1, ptr %array_element_pointer1, align 4
  %array_element_pointer2 = getelementptr [4 x i32], ptr %a, i32 0, i32 2
  store i32 2, ptr %array_element_pointer2, align 4
  %array_element_pointer3 = getelementptr [4 x i32], ptr %a, i32 0, i32 3
  store i32 3, ptr %array_element_pointer3, align 4
  %0 = load i32, ptr %index, align 4
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, 4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %array_element_pointer4 = getelementptr [4 x i32], ptr %a, i32 0, i32 %0
  %1 = load i32, ptr %array_element_pointer4, align 4
  ret i32 %1

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = call ptr @__acrt_iob_func(i32 2)
  %2 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %3 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare ptr @__acrt_iob_func(i32)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .target_triple = "x86_64-pc-windows-msvc", .enable_bounds_checks = true });
  }

  TEST_CASE("Compile Array Bounds Checks 1", "[LLVM_IR]")
  {
    char const* const input_file = "bounds_check_1.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%__hl_soa_array = type { ptr }
%struct.Bounds_check_1_Particle = type { float, float }

@iris_error_string = private unnamed_addr constant [105 x i8] c"bounds_check_1.iris:12:12: Out-of-bounds SOA array access in 'Bounds_check_1.access_soa_array_element'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [106 x i8] c"bounds_check_1.iris:18:12: Out-of-bounds SOA array access in 'Bounds_check_1.access_soa_array_member_x'!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [106 x i8] c"bounds_check_1.iris:24:12: Out-of-bounds SOA array access in 'Bounds_check_1.access_soa_array_member_y'!\0A\00"

; Function Attrs: convergent
define <2 x float> @Bounds_check_1_access_soa_array_element(i32 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i32, align 4
  %particles = alloca %__hl_soa_array, align 8
  %soa_array_storage = alloca [32 x i8], align 4
  %soa_element = alloca %struct.Bounds_check_1_Particle, align 4
  store i32 %"arguments[0].index", ptr %index, align 4
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0
  %0 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  store ptr %soa_array_data, ptr %0, align 8
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4
  %1 = load i32, ptr %index, align 4
  %bounds_check_index = zext i32 %1 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, 4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %2 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %soa_member_base_pointer15 = getelementptr i8, ptr %3, i64 0
  %soa_member_element_pointer16 = getelementptr float, ptr %soa_member_base_pointer15, i32 %1
  %4 = load float, ptr %soa_member_element_pointer16, align 4
  %5 = getelementptr inbounds %struct.Bounds_check_1_Particle, ptr %soa_element, i32 0, i32 0
  store float %4, ptr %5, align 4
  %soa_member_base_pointer17 = getelementptr i8, ptr %3, i64 16
  %soa_member_element_pointer18 = getelementptr float, ptr %soa_member_base_pointer17, i32 %1
  %6 = load float, ptr %soa_member_element_pointer18, align 4
  %7 = getelementptr inbounds %struct.Bounds_check_1_Particle, ptr %soa_element, i32 0, i32 1
  store float %6, ptr %7, align 4
  %8 = getelementptr inbounds %struct.Bounds_check_1_Particle, ptr %soa_element, i32 0, i32 0
  %9 = load <2 x float>, ptr %8, align 4
  ret <2 x float> %9

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %10 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %11 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define float @Bounds_check_1_access_soa_array_member_x(i32 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i32, align 4
  %particles = alloca %__hl_soa_array, align 8
  %soa_array_storage = alloca [32 x i8], align 4
  store i32 %"arguments[0].index", ptr %index, align 4
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0
  %0 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  store ptr %soa_array_data, ptr %0, align 8
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4
  %1 = load i32, ptr %index, align 4
  %2 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %bounds_check_index = zext i32 %1 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, 4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %soa_member_base_pointer15 = getelementptr i8, ptr %3, i64 0
  %soa_member_element_pointer16 = getelementptr float, ptr %soa_member_base_pointer15, i32 %1
  %4 = load float, ptr %soa_member_element_pointer16, align 4
  ret float %4

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %5 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %6 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define float @Bounds_check_1_access_soa_array_member_y(i32 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i32, align 4
  %particles = alloca %__hl_soa_array, align 8
  %soa_array_storage = alloca [32 x i8], align 4
  store i32 %"arguments[0].index", ptr %index, align 4
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0
  %0 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  store ptr %soa_array_data, ptr %0, align 8
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4
  %1 = load i32, ptr %index, align 4
  %2 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %bounds_check_index = zext i32 %1 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, 4
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %soa_member_base_pointer15 = getelementptr i8, ptr %3, i64 16
  %soa_member_element_pointer16 = getelementptr float, ptr %soa_member_base_pointer15, i32 %1
  %4 = load float, ptr %soa_member_element_pointer16, align 4
  ret float %4

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %5 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer)
  %6 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  TEST_CASE("Compile Array Bounds Checks 2", "[LLVM_IR]")
  {
    char const* const input_file = "bounds_check_2.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%__hl_soa_array_view = type { i64, i64, i64, ptr }
%struct.Bounds_check_2_Particle = type { float, float }

@iris_error_string = private unnamed_addr constant [115 x i8] c"bounds_check_2.iris:11:12: Out-of-bounds SOA array view access in 'Bounds_check_2.access_soa_array_view_element'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [116 x i8] c"bounds_check_2.iris:16:12: Out-of-bounds SOA array view access in 'Bounds_check_2.access_soa_array_view_member_x'!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [116 x i8] c"bounds_check_2.iris:21:12: Out-of-bounds SOA array view access in 'Bounds_check_2.access_soa_array_view_member_y'!\0A\00"

; Function Attrs: convergent
define <2 x float> @Bounds_check_2_access_soa_array_view_element(ptr noundef byval(%__hl_soa_array_view) align 8 %"arguments[0].view", i32 noundef %"arguments[1].index") #0 {
entry:
  %index = alloca i32, align 4
  %soa_element = alloca %struct.Bounds_check_2_Particle, align 4
  store i32 %"arguments[1].index", ptr %index, align 4
  %0 = load i32, ptr %index, align 4
  %1 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 3
  %2 = load ptr, ptr %1, align 8
  %3 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 2
  %4 = load i64, ptr %3, align 8
  %5 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %6 = load i64, ptr %5, align 8
  %7 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 1
  %8 = load i64, ptr %7, align 8
  %soa_view_length = sub i64 %8, %6
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, %soa_view_length
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %9 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %10 = load i64, ptr %9, align 8
  %soa_index_i64 = zext i32 %0 to i64
  %soa_adjusted_index = add i64 %10, %soa_index_i64
  %soa_member_base_pointer = getelementptr i8, ptr %2, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 %soa_adjusted_index
  %11 = load float, ptr %soa_member_element_pointer, align 4
  %12 = getelementptr inbounds %struct.Bounds_check_2_Particle, ptr %soa_element, i32 0, i32 0
  store float %11, ptr %12, align 4
  %soa_member_block_size = mul i64 %4, 4
  %soa_member_block_offset = add i64 0, %soa_member_block_size
  %soa_offset_adjusted = add i64 %soa_member_block_offset, 3
  %soa_offset_aligned = and i64 %soa_offset_adjusted, -4
  %soa_member_base_pointer1 = getelementptr i8, ptr %2, i64 %soa_offset_aligned
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 %soa_adjusted_index
  %13 = load float, ptr %soa_member_element_pointer2, align 4
  %14 = getelementptr inbounds %struct.Bounds_check_2_Particle, ptr %soa_element, i32 0, i32 1
  store float %13, ptr %14, align 4
  %15 = getelementptr inbounds %struct.Bounds_check_2_Particle, ptr %soa_element, i32 0, i32 0
  %16 = load <2 x float>, ptr %15, align 4
  ret <2 x float> %16

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %17 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %18 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define float @Bounds_check_2_access_soa_array_view_member_x(ptr noundef byval(%__hl_soa_array_view) align 8 %"arguments[0].view", i32 noundef %"arguments[1].index") #0 {
entry:
  %index = alloca i32, align 4
  store i32 %"arguments[1].index", ptr %index, align 4
  %0 = load i32, ptr %index, align 4
  %1 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 3
  %2 = load ptr, ptr %1, align 8
  %3 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 2
  %4 = load i64, ptr %3, align 8
  %5 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %6 = load i64, ptr %5, align 8
  %7 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 1
  %8 = load i64, ptr %7, align 8
  %soa_view_length = sub i64 %8, %6
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, %soa_view_length
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %9 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %10 = load i64, ptr %9, align 8
  %soa_index_i64 = zext i32 %0 to i64
  %soa_adjusted_index = add i64 %10, %soa_index_i64
  %soa_member_base_pointer = getelementptr i8, ptr %2, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 %soa_adjusted_index
  %11 = load float, ptr %soa_member_element_pointer, align 4
  ret float %11

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %12 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %13 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define float @Bounds_check_2_access_soa_array_view_member_y(ptr noundef byval(%__hl_soa_array_view) align 8 %"arguments[0].view", i32 noundef %"arguments[1].index") #0 {
entry:
  %index = alloca i32, align 4
  store i32 %"arguments[1].index", ptr %index, align 4
  %0 = load i32, ptr %index, align 4
  %1 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 3
  %2 = load ptr, ptr %1, align 8
  %3 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 2
  %4 = load i64, ptr %3, align 8
  %5 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %6 = load i64, ptr %5, align 8
  %7 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 1
  %8 = load i64, ptr %7, align 8
  %soa_view_length = sub i64 %8, %6
  %bounds_check_index = zext i32 %0 to i64
  %bounds_check_in_bounds = icmp ult i64 %bounds_check_index, %soa_view_length
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

bounds_check_pass:                                ; preds = %entry
  %9 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %"arguments[0].view", i32 0, i32 0
  %10 = load i64, ptr %9, align 8
  %soa_index_i64 = zext i32 %0 to i64
  %soa_adjusted_index = add i64 %10, %soa_index_i64
  %soa_member_block_size = mul i64 %4, 4
  %soa_member_block_offset = add i64 0, %soa_member_block_size
  %soa_offset_adjusted = add i64 %soa_member_block_offset, 3
  %soa_offset_aligned = and i64 %soa_offset_adjusted, -4
  %soa_member_base_pointer = getelementptr i8, ptr %2, i64 %soa_offset_aligned
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 %soa_adjusted_index
  %11 = load float, ptr %soa_member_element_pointer, align 4
  ret float %11

bounds_check_fail:                                ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %12 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer)
  %13 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  TEST_CASE("Compile instantiate expressions built in place", "[LLVM_IR]")
  {
    char const* const input_file = "instantiate_in_place.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    // Nested defaults are written straight into their final storage: neither the assignments nor the
    // declaration allocate a temporary to copy from.
    char const* const expected_llvm_ir = R"(
%struct.Instantiate_in_place_Outer = type { %struct.Instantiate_in_place_Inner, i32 }
%struct.Instantiate_in_place_Inner = type { [4 x i32], i32 }

; Function Attrs: convergent
define void @Instantiate_in_place_reset(ptr noundef %"arguments[0].target") #0 {
entry:
  %target = alloca ptr, align 8
  store ptr %"arguments[0].target", ptr %target, align 8
  %0 = load ptr, ptr %target, align 8
  %1 = getelementptr inbounds %struct.Instantiate_in_place_Outer, ptr %0, i32 0, i32 0
  %2 = getelementptr inbounds %struct.Instantiate_in_place_Inner, ptr %1, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 4 %2, i8 0, i64 16, i1 false)
  %3 = getelementptr inbounds %struct.Instantiate_in_place_Inner, ptr %1, i32 0, i32 1
  store i32 1, ptr %3, align 4
  %4 = getelementptr inbounds %struct.Instantiate_in_place_Outer, ptr %0, i32 0, i32 1
  store i32 2, ptr %4, align 4
  ret void
}

; Function Attrs: convergent
define void @Instantiate_in_place_clear(ptr noundef %"arguments[0].target") #0 {
entry:
  %target = alloca ptr, align 8
  store ptr %"arguments[0].target", ptr %target, align 8
  %0 = load ptr, ptr %target, align 8
  call void @llvm.memset.p0.i64(ptr align 4 %0, i8 0, i64 24, i1 false)
  ret void
}

; Function Attrs: convergent
define void @Instantiate_in_place_create() #0 {
entry:
  %outer = alloca %struct.Instantiate_in_place_Outer, align 4
  %0 = getelementptr inbounds %struct.Instantiate_in_place_Outer, ptr %outer, i32 0, i32 0
  %1 = getelementptr inbounds %struct.Instantiate_in_place_Inner, ptr %0, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 4 %1, i8 0, i64 16, i1 false)
  %2 = getelementptr inbounds %struct.Instantiate_in_place_Inner, ptr %0, i32 0, i32 1
  store i32 1, ptr %2, align 4
  %3 = getelementptr inbounds %struct.Instantiate_in_place_Outer, ptr %outer, i32 0, i32 1
  store i32 3, ptr %3, align 4
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Constant Arrays", "[LLVM_IR]")
  {
    char const* const input_file = "constant_array_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Constant_array_expressions_My_struct = type { [4 x i32] }

@Constant_array_expressions_g_empty_array = global [2 x i32] zeroinitializer
@Constant_array_expressions_g_empty_struct_array = constant [2 x %struct.Constant_array_expressions_My_struct] zeroinitializer
@Constant_array_expressions_g_filled_array = constant [3 x i32] [i32 1, i32 2, i32 3]

; Function Attrs: convergent
define void @Constant_array_expressions_foo() #0 {
entry:
  %a = alloca [0 x i32], align 4
  %b = alloca [0 x i32], align 4
  %c = alloca [4 x i32], align 4
  %d = alloca i32, align 4
  %instance = alloca %struct.Constant_array_expressions_My_struct, align 4
  %array = alloca [4 x i32], align 4
  %e = alloca i32, align 4
  %f = alloca [8 x i32], align 4
  %array_element_pointer = getelementptr [4 x i32], ptr %c, i32 0, i32 0
  store i32 0, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [4 x i32], ptr %c, i32 0, i32 1
  store i32 1, ptr %array_element_pointer1, align 4
  %array_element_pointer2 = getelementptr [4 x i32], ptr %c, i32 0, i32 2
  store i32 2, ptr %array_element_pointer2, align 4
  %array_element_pointer3 = getelementptr [4 x i32], ptr %c, i32 0, i32 3
  store i32 3, ptr %array_element_pointer3, align 4
  %array_element_pointer4 = getelementptr [4 x i32], ptr %c, i32 0, i32 0
  store i32 0, ptr %array_element_pointer4, align 4
  %array_element_pointer5 = getelementptr [4 x i32], ptr %c, i32 0, i32 1
  store i32 1, ptr %array_element_pointer5, align 4
  %array_element_pointer6 = getelementptr [4 x i32], ptr %c, i32 0, i32 3
  %0 = load i32, ptr %array_element_pointer6, align 4
  store i32 %0, ptr %d, align 4
  %array_element_pointer7 = getelementptr [4 x i32], ptr %array, i32 0, i32 0
  store i32 0, ptr %array_element_pointer7, align 4
  %array_element_pointer8 = getelementptr [4 x i32], ptr %array, i32 0, i32 1
  store i32 2, ptr %array_element_pointer8, align 4
  %array_element_pointer9 = getelementptr [4 x i32], ptr %array, i32 0, i32 2
  store i32 4, ptr %array_element_pointer9, align 4
  %array_element_pointer10 = getelementptr [4 x i32], ptr %array, i32 0, i32 3
  store i32 6, ptr %array_element_pointer10, align 4
  %1 = getelementptr inbounds %struct.Constant_array_expressions_My_struct, ptr %instance, i32 0, i32 0
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %1, ptr align 4 %array, i64 16, i1 false)
  %2 = getelementptr inbounds %struct.Constant_array_expressions_My_struct, ptr %instance, i32 0, i32 0
  %array_element_pointer11 = getelementptr [4 x i32], ptr %2, i32 0, i32 0
  %3 = load i32, ptr %array_element_pointer11, align 4
  store i32 %3, ptr %e, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %f, i8 0, i64 32, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #2

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Soa Array Type", "[LLVM_IR]")
  {
    char const* const input_file = "soa_array_type.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%__hl_soa_array = type { ptr }
%struct.soa_array_type_Particle = type { float, float }

; Function Attrs: convergent
define private void @soa_array_type_run() #0 {
entry:
  %particles = alloca %__hl_soa_array, align 8
  %soa_array_storage = alloca [32 x i8], align 4
  %soa_element = alloca %struct.soa_array_type_Particle, align 4
  %p1 = alloca %struct.soa_array_type_Particle, align 4
  %soa_element19 = alloca %struct.soa_array_type_Particle, align 4
  %0 = alloca %struct.soa_array_type_Particle, align 4
  %soa_assignment_struct = alloca %struct.soa_array_type_Particle, align 4
  %x2 = alloca float, align 4
  %y3 = alloca float, align 4
  %length = alloca i64, align 8
  %data = alloca ptr, align 8
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0
  %1 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  store ptr %soa_array_data, ptr %1, align 8
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4
  %2 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %soa_member_base_pointer15 = getelementptr i8, ptr %3, i64 0
  %soa_member_element_pointer16 = getelementptr float, ptr %soa_member_base_pointer15, i32 1
  %4 = load float, ptr %soa_member_element_pointer16, align 4
  %5 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_element, i32 0, i32 0
  store float %4, ptr %5, align 4
  %soa_member_base_pointer17 = getelementptr i8, ptr %3, i64 16
  %soa_member_element_pointer18 = getelementptr float, ptr %soa_member_base_pointer17, i32 1
  %6 = load float, ptr %soa_member_element_pointer18, align 4
  %7 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_element, i32 0, i32 1
  store float %6, ptr %7, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %p1, ptr align 4 %soa_element, i64 8, i1 false)
  %8 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %9 = load ptr, ptr %8, align 8
  %soa_member_base_pointer20 = getelementptr i8, ptr %9, i64 0
  %soa_member_element_pointer21 = getelementptr float, ptr %soa_member_base_pointer20, i32 1
  %10 = load float, ptr %soa_member_element_pointer21, align 4
  %11 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_element19, i32 0, i32 0
  store float %10, ptr %11, align 4
  %soa_member_base_pointer22 = getelementptr i8, ptr %9, i64 16
  %soa_member_element_pointer23 = getelementptr float, ptr %soa_member_base_pointer22, i32 1
  %12 = load float, ptr %soa_member_element_pointer23, align 4
  %13 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_element19, i32 0, i32 1
  store float %12, ptr %13, align 4
  %14 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %0, i32 0, i32 0
  store float 3.000000e+00, ptr %14, align 4
  %15 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %0, i32 0, i32 1
  store float 4.000000e+00, ptr %15, align 4
  %16 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %17 = load ptr, ptr %16, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %soa_assignment_struct, ptr align 4 %0, i64 8, i1 false)
  %18 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_assignment_struct, i32 0, i32 0
  %soa_member_base_pointer24 = getelementptr i8, ptr %17, i64 0
  %soa_member_element_pointer25 = getelementptr float, ptr %soa_member_base_pointer24, i32 1
  %19 = load float, ptr %18, align 4
  store float %19, ptr %soa_member_element_pointer25, align 4
  %20 = getelementptr inbounds %struct.soa_array_type_Particle, ptr %soa_assignment_struct, i32 0, i32 1
  %soa_member_base_pointer26 = getelementptr i8, ptr %17, i64 16
  %soa_member_element_pointer27 = getelementptr float, ptr %soa_member_base_pointer26, i32 1
  %21 = load float, ptr %20, align 4
  store float %21, ptr %soa_member_element_pointer27, align 4
  %22 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %23 = load ptr, ptr %22, align 8
  %soa_member_base_pointer28 = getelementptr i8, ptr %23, i64 0
  %soa_member_element_pointer29 = getelementptr float, ptr %soa_member_base_pointer28, i32 2
  %24 = load float, ptr %soa_member_element_pointer29, align 4
  store float %24, ptr %x2, align 4
  %25 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %26 = load ptr, ptr %25, align 8
  %soa_member_base_pointer30 = getelementptr i8, ptr %26, i64 0
  %soa_member_element_pointer31 = getelementptr float, ptr %soa_member_base_pointer30, i32 2
  store float 1.000000e+00, ptr %soa_member_element_pointer31, align 4
  %27 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %28 = load ptr, ptr %27, align 8
  %soa_member_base_pointer32 = getelementptr i8, ptr %28, i64 16
  %soa_member_element_pointer33 = getelementptr float, ptr %soa_member_base_pointer32, i32 3
  %29 = load float, ptr %soa_member_element_pointer33, align 4
  store float %29, ptr %y3, align 4
  %30 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %31 = load ptr, ptr %30, align 8
  %soa_member_base_pointer34 = getelementptr i8, ptr %31, i64 16
  %soa_member_element_pointer35 = getelementptr float, ptr %soa_member_base_pointer34, i32 3
  store float 2.000000e+00, ptr %soa_member_element_pointer35, align 4
  store i64 4, ptr %length, align 8
  %32 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %33 = load ptr, ptr %32, align 8
  store ptr %33, ptr %data, align 8
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Soa Array Type Debug Information", "[LLVM_IR]")
  {
    char const* const input_file = "soa_array_type_debug_information.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%__hl_soa_array = type {{ ptr }}

; Function Attrs: convergent
define private void @soa_array_type_debug_information_run() #0 !dbg !3 {{
entry:
  %particles = alloca %__hl_soa_array, align 8, !dbg !7
  %soa_array_storage = alloca [32 x i8], align 4, !dbg !7
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0, !dbg !7
  %0 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0, !dbg !7
  store ptr %soa_array_data, ptr %0, align 8, !dbg !7
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0, !dbg !7
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4, !dbg !7
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16, !dbg !7
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4, !dbg !7
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0, !dbg !7
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4, !dbg !7
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16, !dbg !7
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4, !dbg !7
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0, !dbg !7
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4, !dbg !7
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16, !dbg !7
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4, !dbg !7
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0, !dbg !7
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4, !dbg !7
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16, !dbg !7
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3, !dbg !7
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4, !dbg !7
    #dbg_declare(ptr %particles, !8, !DIExpression(), !7)
  ret void, !dbg !7
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "soa_array_type_debug_information.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "soa_array_type_debug_information_run", scope: null, file: !2, line: 9, type: !4, scopeLine: 10, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{{null}}
!6 = !{{}}
!7 = !DILocation(line: 11, column: 5, scope: !3)
!8 = !DILocalVariable(name: "particles", scope: !3, file: !2, line: 11, type: !9)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "Soa_array<2,soa_array_type_debug_information_Particle,4,x,float,y,float>", scope: !10, size: 64, align: 64, elements: !11)
!10 = !DINamespace(name: "h", scope: null)
!11 = !{{!12}}
!12 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !10, baseType: !13, size: 64, align: 64)
!13 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !14, size: 64)
!14 = !DIBasicType(name: "uint8_t", size: 8, encoding: DW_ATE_unsigned_char)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Soa Array View Type", "[LLVM_IR]")
  {
    char const* const input_file = "soa_array_view_type.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%__hl_soa_array = type { ptr }
%__hl_soa_array_view = type { i64, i64, i64, ptr }
%struct.soa_array_view_type_Particle = type { float, float }

; Function Attrs: convergent
define private void @soa_array_view_type_run() #0 {
entry:
  %particles = alloca %__hl_soa_array, align 8
  %soa_array_storage = alloca [32 x i8], align 4
  %soa_array_view = alloca %__hl_soa_array_view, align 8
  %view = alloca %__hl_soa_array_view, align 8
  %start_index = alloca i64, align 8
  %end_index = alloca i64, align 8
  %length = alloca i64, align 8
  %data = alloca ptr, align 8
  %soa_element = alloca %struct.soa_array_view_type_Particle, align 4
  %0 = alloca %struct.soa_array_view_type_Particle, align 4
  %soa_assignment_struct = alloca %struct.soa_array_view_type_Particle, align 4
  %soa_element39 = alloca %struct.soa_array_view_type_Particle, align 4
  %p_0 = alloca %struct.soa_array_view_type_Particle, align 4
  %x0 = alloca float, align 4
  %y1 = alloca float, align 4
  %soa_array_view58 = alloca %__hl_soa_array_view, align 8
  %full_view = alloca %__hl_soa_array_view, align 8
  %soa_array_data = getelementptr [32 x i8], ptr %soa_array_storage, i32 0, i32 0
  %1 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  store ptr %soa_array_data, ptr %1, align 8
  %soa_member_base_pointer = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer = getelementptr float, ptr %soa_member_base_pointer, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer, align 4
  %soa_member_base_pointer1 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer2 = getelementptr float, ptr %soa_member_base_pointer1, i64 0
  store float 0.000000e+00, ptr %soa_member_element_pointer2, align 4
  %soa_member_base_pointer3 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer4 = getelementptr float, ptr %soa_member_base_pointer3, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer4, align 4
  %soa_member_base_pointer5 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer6 = getelementptr float, ptr %soa_member_base_pointer5, i64 1
  store float 0.000000e+00, ptr %soa_member_element_pointer6, align 4
  %soa_member_base_pointer7 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer8 = getelementptr float, ptr %soa_member_base_pointer7, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer8, align 4
  %soa_member_base_pointer9 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer10 = getelementptr float, ptr %soa_member_base_pointer9, i64 2
  store float 0.000000e+00, ptr %soa_member_element_pointer10, align 4
  %soa_member_base_pointer11 = getelementptr i8, ptr %soa_array_data, i64 0
  %soa_member_element_pointer12 = getelementptr float, ptr %soa_member_base_pointer11, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer12, align 4
  %soa_member_base_pointer13 = getelementptr i8, ptr %soa_array_data, i64 16
  %soa_member_element_pointer14 = getelementptr float, ptr %soa_member_base_pointer13, i64 3
  store float 0.000000e+00, ptr %soa_member_element_pointer14, align 4
  %2 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %4 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 0
  store i64 1, ptr %4, align 8
  %5 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 1
  store i64 3, ptr %5, align 8
  %6 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 2
  store i64 4, ptr %6, align 8
  %7 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 3
  store ptr %3, ptr %7, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %view, ptr align 8 %soa_array_view, i64 32, i1 false)
  %8 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %9 = load i64, ptr %8, align 8
  store i64 %9, ptr %start_index, align 8
  %10 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 1
  %11 = load i64, ptr %10, align 8
  store i64 %11, ptr %end_index, align 8
  %12 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %13 = load i64, ptr %12, align 8
  %14 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 1
  %15 = load i64, ptr %14, align 8
  %soa_view_length = sub i64 %15, %13
  store i64 %soa_view_length, ptr %length, align 8
  %16 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %17 = load ptr, ptr %16, align 8
  store ptr %17, ptr %data, align 8
  %18 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %19 = load ptr, ptr %18, align 8
  %20 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %21 = load i64, ptr %20, align 8
  %22 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %23 = load i64, ptr %22, align 8
  %soa_adjusted_index = add i64 %23, 0
  %soa_member_base_pointer15 = getelementptr i8, ptr %19, i64 0
  %soa_member_element_pointer16 = getelementptr float, ptr %soa_member_base_pointer15, i64 %soa_adjusted_index
  %24 = load float, ptr %soa_member_element_pointer16, align 4
  %25 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_element, i32 0, i32 0
  store float %24, ptr %25, align 4
  %soa_member_block_size = mul i64 %21, 4
  %soa_member_block_offset = add i64 0, %soa_member_block_size
  %soa_offset_adjusted = add i64 %soa_member_block_offset, 3
  %soa_offset_aligned = and i64 %soa_offset_adjusted, -4
  %soa_member_base_pointer17 = getelementptr i8, ptr %19, i64 %soa_offset_aligned
  %soa_member_element_pointer18 = getelementptr float, ptr %soa_member_base_pointer17, i64 %soa_adjusted_index
  %26 = load float, ptr %soa_member_element_pointer18, align 4
  %27 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_element, i32 0, i32 1
  store float %26, ptr %27, align 4
  %28 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %0, i32 0, i32 0
  store float 3.000000e+00, ptr %28, align 4
  %29 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %0, i32 0, i32 1
  store float 4.000000e+00, ptr %29, align 4
  %30 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %31 = load ptr, ptr %30, align 8
  %32 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %33 = load i64, ptr %32, align 8
  %34 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %35 = load i64, ptr %34, align 8
  %soa_adjusted_index19 = add i64 %35, 0
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %soa_assignment_struct, ptr align 4 %0, i64 8, i1 false)
  %36 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_assignment_struct, i32 0, i32 0
  %soa_member_base_pointer20 = getelementptr i8, ptr %31, i64 0
  %soa_member_element_pointer21 = getelementptr float, ptr %soa_member_base_pointer20, i64 %soa_adjusted_index19
  %37 = load float, ptr %36, align 4
  store float %37, ptr %soa_member_element_pointer21, align 4
  %38 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_assignment_struct, i32 0, i32 1
  %soa_member_block_size22 = mul i64 %33, 4
  %soa_member_block_offset23 = add i64 0, %soa_member_block_size22
  %soa_offset_adjusted24 = add i64 %soa_member_block_offset23, 3
  %soa_offset_aligned25 = and i64 %soa_offset_adjusted24, -4
  %soa_member_base_pointer26 = getelementptr i8, ptr %31, i64 %soa_offset_aligned25
  %soa_member_element_pointer27 = getelementptr float, ptr %soa_member_base_pointer26, i64 %soa_adjusted_index19
  %39 = load float, ptr %38, align 4
  store float %39, ptr %soa_member_element_pointer27, align 4
  %40 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %41 = load ptr, ptr %40, align 8
  %42 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %43 = load i64, ptr %42, align 8
  %44 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %45 = load i64, ptr %44, align 8
  %soa_adjusted_index28 = add i64 %45, 0
  %soa_member_base_pointer29 = getelementptr i8, ptr %41, i64 0
  %soa_member_element_pointer30 = getelementptr float, ptr %soa_member_base_pointer29, i64 %soa_adjusted_index28
  store float 1.000000e+00, ptr %soa_member_element_pointer30, align 4
  %46 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %47 = load ptr, ptr %46, align 8
  %48 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %49 = load i64, ptr %48, align 8
  %50 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %51 = load i64, ptr %50, align 8
  %soa_adjusted_index31 = add i64 %51, 1
  %soa_member_block_size32 = mul i64 %49, 4
  %soa_member_block_offset33 = add i64 0, %soa_member_block_size32
  %soa_offset_adjusted34 = add i64 %soa_member_block_offset33, 3
  %soa_offset_aligned35 = and i64 %soa_offset_adjusted34, -4
  %soa_member_base_pointer36 = getelementptr i8, ptr %47, i64 %soa_offset_aligned35
  %soa_member_element_pointer37 = getelementptr float, ptr %soa_member_base_pointer36, i64 %soa_adjusted_index31
  store float 2.000000e+00, ptr %soa_member_element_pointer37, align 4
  %52 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %53 = load ptr, ptr %52, align 8
  %54 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %55 = load i64, ptr %54, align 8
  %56 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %57 = load i64, ptr %56, align 8
  %soa_adjusted_index38 = add i64 %57, 0
  %soa_member_base_pointer40 = getelementptr i8, ptr %53, i64 0
  %soa_member_element_pointer41 = getelementptr float, ptr %soa_member_base_pointer40, i64 %soa_adjusted_index38
  %58 = load float, ptr %soa_member_element_pointer41, align 4
  %59 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_element39, i32 0, i32 0
  store float %58, ptr %59, align 4
  %soa_member_block_size42 = mul i64 %55, 4
  %soa_member_block_offset43 = add i64 0, %soa_member_block_size42
  %soa_offset_adjusted44 = add i64 %soa_member_block_offset43, 3
  %soa_offset_aligned45 = and i64 %soa_offset_adjusted44, -4
  %soa_member_base_pointer46 = getelementptr i8, ptr %53, i64 %soa_offset_aligned45
  %soa_member_element_pointer47 = getelementptr float, ptr %soa_member_base_pointer46, i64 %soa_adjusted_index38
  %60 = load float, ptr %soa_member_element_pointer47, align 4
  %61 = getelementptr inbounds %struct.soa_array_view_type_Particle, ptr %soa_element39, i32 0, i32 1
  store float %60, ptr %61, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %p_0, ptr align 4 %soa_element39, i64 8, i1 false)
  %62 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %63 = load ptr, ptr %62, align 8
  %64 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %65 = load i64, ptr %64, align 8
  %66 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %67 = load i64, ptr %66, align 8
  %soa_adjusted_index48 = add i64 %67, 0
  %soa_member_base_pointer49 = getelementptr i8, ptr %63, i64 0
  %soa_member_element_pointer50 = getelementptr float, ptr %soa_member_base_pointer49, i64 %soa_adjusted_index48
  %68 = load float, ptr %soa_member_element_pointer50, align 4
  store float %68, ptr %x0, align 4
  %69 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 3
  %70 = load ptr, ptr %69, align 8
  %71 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 2
  %72 = load i64, ptr %71, align 8
  %73 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %view, i32 0, i32 0
  %74 = load i64, ptr %73, align 8
  %soa_adjusted_index51 = add i64 %74, 1
  %soa_member_block_size52 = mul i64 %72, 4
  %soa_member_block_offset53 = add i64 0, %soa_member_block_size52
  %soa_offset_adjusted54 = add i64 %soa_member_block_offset53, 3
  %soa_offset_aligned55 = and i64 %soa_offset_adjusted54, -4
  %soa_member_base_pointer56 = getelementptr i8, ptr %70, i64 %soa_offset_aligned55
  %soa_member_element_pointer57 = getelementptr float, ptr %soa_member_base_pointer56, i64 %soa_adjusted_index51
  %75 = load float, ptr %soa_member_element_pointer57, align 4
  store float %75, ptr %y1, align 4
  %76 = getelementptr inbounds nuw %__hl_soa_array, ptr %particles, i32 0, i32 0
  %77 = load ptr, ptr %76, align 8
  %78 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view58, i32 0, i32 0
  store i64 0, ptr %78, align 8
  %79 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view58, i32 0, i32 1
  store i64 4, ptr %79, align 8
  %80 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view58, i32 0, i32 2
  store i64 4, ptr %80, align 8
  %81 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view58, i32 0, i32 3
  store ptr %77, ptr %81, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %full_view, ptr align 8 %soa_array_view58, i64 32, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Soa Array View Type Debug Information", "[LLVM_IR]")
  {
    char const* const input_file = "soa_array_view_type_debug_information.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%__hl_soa_array_view = type {{ i64, i64, i64, ptr }}

; Function Attrs: convergent
define private void @soa_array_view_type_debug_information_run() #0 !dbg !3 {{
entry:
  %view = alloca %__hl_soa_array_view, align 8, !dbg !7
  call void @llvm.memset.p0.i64(ptr align 8 %view, i8 0, i64 32, i1 false), !dbg !7
    #dbg_declare(ptr %view, !8, !DIExpression(), !7)
  ret void, !dbg !7
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: write) }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "soa_array_view_type_debug_information.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "soa_array_view_type_debug_information_run", scope: null, file: !2, line: 9, type: !4, scopeLine: 10, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{{null}}
!6 = !{{}}
!7 = !DILocation(line: 11, column: 5, scope: !3)
!8 = !DILocalVariable(name: "view", scope: !3, file: !2, line: 11, type: !9)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "Soa_array_view<2,soa_array_view_type_debug_information_Particle,x,float,y,float>", scope: !10, size: 256, align: 64, elements: !11)
!10 = !DINamespace(name: "h", scope: null)
!11 = !{{!12, !14, !15, !16}}
!12 = !DIDerivedType(tag: DW_TAG_member, name: "start_index", scope: !10, baseType: !13, size: 64, align: 64)
!13 = !DIBasicType(name: "uint64_t", size: 64, encoding: DW_ATE_unsigned)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "end_index", scope: !10, baseType: !13, size: 64, align: 64, offset: 64)
!15 = !DIDerivedType(tag: DW_TAG_member, name: "length", scope: !10, baseType: !13, size: 64, align: 64, offset: 128)
!16 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !10, baseType: !17, size: 64, align: 64, offset: 192)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !18, size: 64)
!18 = !DIBasicType(name: "uint8_t", size: 8, encoding: DW_ATE_unsigned_char)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information C Headers", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_c_headers.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "debug_information_c_headers";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
struct Vector2i
{
    int x;
    int y;
};

Vector2i add(Vector2i lhs, Vector2i rhs);
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "vector2i.h", "vector2i.iris", "c.vector2i", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.vector2i", header_module_file_path }
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.Vector2i = type {{ i32, i32 }}

; Function Attrs: convergent
declare i64 @add(i64 noundef, i64 noundef) #0

; Function Attrs: convergent
define i32 @Debug_information_run() #0 !dbg !3 {{
entry:
  %a = alloca %struct.Vector2i, align 4, !dbg !8
  %b = alloca %struct.Vector2i, align 4, !dbg !9
  %0 = alloca %struct.Vector2i, align 4, !dbg !10
  %c = alloca %struct.Vector2i, align 4, !dbg !11
  %1 = getelementptr inbounds %struct.Vector2i, ptr %a, i32 0, i32 0, !dbg !8
  store i32 1, ptr %1, align 4, !dbg !8
  %2 = getelementptr inbounds %struct.Vector2i, ptr %a, i32 0, i32 1, !dbg !8
  store i32 -1, ptr %2, align 4, !dbg !8
    #dbg_declare(ptr %a, !12, !DIExpression(), !8)
  %3 = getelementptr inbounds %struct.Vector2i, ptr %b, i32 0, i32 0, !dbg !9
  store i32 2, ptr %3, align 4, !dbg !9
  %4 = getelementptr inbounds %struct.Vector2i, ptr %b, i32 0, i32 1, !dbg !9
  store i32 -2, ptr %4, align 4, !dbg !9
    #dbg_declare(ptr %b, !18, !DIExpression(), !9)
  %5 = getelementptr inbounds %struct.Vector2i, ptr %a, i32 0, i32 0, !dbg !10
  %6 = load i64, ptr %5, align 4, !dbg !10
  %7 = getelementptr inbounds %struct.Vector2i, ptr %b, i32 0, i32 0, !dbg !10
  %8 = load i64, ptr %7, align 4, !dbg !10
  %9 = call i64 @add(i64 noundef %6, i64 noundef %8), !dbg !10
  %10 = getelementptr inbounds %struct.Vector2i, ptr %0, i32 0, i32 0, !dbg !10
  store i64 %9, ptr %10, align 4, !dbg !10
    #dbg_declare(ptr %c, !19, !DIExpression(), !11)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %c, ptr align 4 %0, i64 8, i1 false), !dbg !11
  %11 = getelementptr inbounds %struct.Vector2i, ptr %c, i32 0, i32 0, !dbg !11
  %12 = load i32, ptr %11, align 4, !dbg !11
  %13 = getelementptr inbounds %struct.Vector2i, ptr %c, i32 0, i32 1, !dbg !11
  %14 = load i32, ptr %13, align 4, !dbg !11
  %15 = add i32 %12, %14, !dbg !11
  ret i32 %15, !dbg !20
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: readwrite) }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_c_headers.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 5, type: !4, scopeLine: 6, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 7, column: 5, scope: !3)
!9 = !DILocation(line: 8, column: 5, scope: !3)
!10 = !DILocation(line: 9, column: 13, scope: !3)
!11 = !DILocation(line: 9, column: 5, scope: !3)
!12 = !DILocalVariable(name: "a", scope: !3, file: !2, line: 7, type: !13)
!13 = !DICompositeType(tag: DW_TAG_structure_type, name: "Vector2i", file: !14, line: 2, size: 64, align: 8, elements: !15)
!14 = !DIFile(filename: "vector2i.h", directory: "{}")
!15 = !{{!16, !17}}
!16 = !DIDerivedType(tag: DW_TAG_member, name: "x", file: !14, line: 4, baseType: !6, size: 32, align: 32)
!17 = !DIDerivedType(tag: DW_TAG_member, name: "y", file: !14, line: 5, baseType: !6, size: 32, align: 32, offset: 32)
!18 = !DILocalVariable(name: "b", scope: !3, file: !2, line: 8, type: !13)
!19 = !DILocalVariable(name: "c", scope: !3, file: !2, line: 9, type: !13)
!20 = !DILocation(line: 10, column: 5, scope: !3)
)", g_test_source_files_path.generic_string(), root_directory_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Array Slices", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_array_slices.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "debug_information_c_headers";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
struct Vector2i
{
    int x;
    int y;
};

Vector2i add(Vector2i lhs, Vector2i rhs);
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "vector2i.h", "vector2i.iris", "c.vector2i", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.vector2i", header_module_file_path }
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}

; Function Attrs: convergent
define void @Debug_information_run(ptr noundef %"arguments[0].integers", ptr noundef %"arguments[1].vectors", i64 noundef %"arguments[2].length") #0 !dbg !3 {{
entry:
  %integers = alloca ptr, align 8
  %vectors = alloca ptr, align 8
  %length = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !20
  %a = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !20
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !21
  %b = alloca %struct.iris_builtin_Generic_array_slice, align 8, !dbg !21
  store ptr %"arguments[0].integers", ptr %integers, align 8
    #dbg_declare(ptr %integers, !17, !DIExpression(), !22)
  store ptr %"arguments[1].vectors", ptr %vectors, align 8
    #dbg_declare(ptr %vectors, !18, !DIExpression(), !23)
  store i64 %"arguments[2].length", ptr %length, align 8
    #dbg_declare(ptr %length, !19, !DIExpression(), !24)
  %2 = load ptr, ptr %integers, align 8, !dbg !20
  %3 = load i64, ptr %length, align 8, !dbg !20
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0, !dbg !20
  store ptr %2, ptr %4, align 8, !dbg !20
  %5 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1, !dbg !20
  store i64 %3, ptr %5, align 8, !dbg !20
    #dbg_declare(ptr %a, !25, !DIExpression(), !21)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %a, ptr align 8 %0, i64 16, i1 false), !dbg !21
  %6 = load ptr, ptr %vectors, align 8, !dbg !21
  %7 = load i64, ptr %length, align 8, !dbg !21
  %8 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0, !dbg !21
  store ptr %6, ptr %8, align 8, !dbg !21
  %9 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1, !dbg !21
  store i64 %7, ptr %9, align 8, !dbg !21
    #dbg_declare(ptr %b, !30, !DIExpression(), !34)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %b, ptr align 8 %1, i64 16, i1 false), !dbg !34
  ret void, !dbg !34
}}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: readwrite) }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_array_slices.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 5, type: !4, scopeLine: 6, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !16)
!4 = !DISubroutineType(types: !5)
!5 = !{{null, !6, !8, !15}}
!6 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !7, size: 64)
!7 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!8 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "Vector2i", file: !10, line: 2, size: 64, align: 8, elements: !11)
!10 = !DIFile(filename: "vector2i.h", directory: "{}")
!11 = !{{!12, !14}}
!12 = !DIDerivedType(tag: DW_TAG_member, name: "x", file: !10, line: 4, baseType: !13, size: 32, align: 32)
!13 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!14 = !DIDerivedType(tag: DW_TAG_member, name: "y", file: !10, line: 5, baseType: !13, size: 32, align: 32, offset: 32)
!15 = !DIBasicType(name: "uint64_t", size: 64, encoding: DW_ATE_unsigned)
!16 = !{{!17, !18, !19}}
!17 = !DILocalVariable(name: "integers", arg: 1, scope: !3, file: !2, line: 5, type: !6)
!18 = !DILocalVariable(name: "vectors", arg: 2, scope: !3, file: !2, line: 5, type: !8)
!19 = !DILocalVariable(name: "length", arg: 3, scope: !3, file: !2, line: 5, type: !15)
!20 = !DILocation(line: 6, column: 1, scope: !3)
!21 = !DILocation(line: 7, column: 5, scope: !3)
!22 = !DILocation(line: 5, column: 21, scope: !3)
!23 = !DILocation(line: 5, column: 39, scope: !3)
!24 = !DILocation(line: 5, column: 68, scope: !3)
!25 = !DILocalVariable(name: "a", scope: !3, file: !2, line: 7, type: !26)
!26 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<int32_t>", scope: !3, size: 128, align: 64, elements: !27)
!27 = !{{!28, !29}}
!28 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !3, baseType: !6, size: 64, align: 64)
!29 = !DIDerivedType(tag: DW_TAG_member, name: "length", scope: !3, baseType: !15, size: 64, align: 64, offset: 64)
!30 = !DILocalVariable(name: "b", scope: !3, file: !2, line: 8, type: !31)
!31 = !DICompositeType(tag: DW_TAG_structure_type, name: "Array_slice::<Vector2i>", scope: !3, size: 128, align: 64, elements: !32)
!32 = !{{!33, !29}}
!33 = !DIDerivedType(tag: DW_TAG_member, name: "data", scope: !3, baseType: !8, size: 64, align: 64)
!34 = !DILocation(line: 8, column: 5, scope: !3)
)", g_test_source_files_path.generic_string(), root_directory_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Bit Fields", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_bit_fields.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.Debug_information_My_struct = type {{ i32, i32 }}

; Function Attrs: convergent
define private i64 @Debug_information_instantiate() #0 !dbg !3 {{
entry:
  %instance = alloca %struct.Debug_information_My_struct, align 4, !dbg !13
  %0 = getelementptr inbounds %struct.Debug_information_My_struct, ptr %instance, i32 0, i32 0, !dbg !13
  store i32 1, ptr %0, align 4, !dbg !13
  %1 = getelementptr inbounds %struct.Debug_information_My_struct, ptr %instance, i32 0, i32 1, !dbg !13
  %2 = load i32, ptr %1, align 4, !dbg !13
  %3 = and i32 %2, -16777216, !dbg !13
  %4 = or i32 %3, 1, !dbg !13
  store i32 %4, ptr %1, align 4, !dbg !13
  %5 = getelementptr inbounds %struct.Debug_information_My_struct, ptr %instance, i32 0, i32 1, !dbg !13
  %6 = load i32, ptr %5, align 4, !dbg !13
  %7 = and i32 %6, 16777215, !dbg !13
  %8 = or i32 %7, 33554432, !dbg !13
  store i32 %8, ptr %5, align 4, !dbg !13
    #dbg_declare(ptr %instance, !14, !DIExpression(), !13)
  %9 = getelementptr inbounds %struct.Debug_information_My_struct, ptr %instance, i32 0, i32 0, !dbg !15
  %10 = load i64, ptr %9, align 4, !dbg !15
  ret i64 %10, !dbg !15
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_bit_fields.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "instantiate", linkageName: "Debug_information_instantiate", scope: null, file: !2, line: 10, type: !4, scopeLine: 11, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !12)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DICompositeType(tag: DW_TAG_structure_type, name: "Debug_information_My_struct", file: !2, line: 3, size: 64, align: 8, elements: !7)
!7 = !{{!8, !10, !11}}
!8 = !DIDerivedType(tag: DW_TAG_member, name: "a", file: !2, line: 5, baseType: !9, size: 32, align: 32)
!9 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!10 = !DIDerivedType(tag: DW_TAG_member, name: "b", file: !2, line: 6, baseType: !9, size: 24, align: 32, offset: 32, flags: DIFlagBitField)
!11 = !DIDerivedType(tag: DW_TAG_member, name: "c", file: !2, line: 7, baseType: !9, size: 8, align: 32, offset: 56, flags: DIFlagBitField)
!12 = !{{}}
!13 = !DILocation(line: 12, column: 5, scope: !3)
!14 = !DILocalVariable(name: "instance", scope: !3, file: !2, line: 12, type: !6)
!15 = !DILocation(line: 13, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information For Loop", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_for_loop.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Debug_information_run() #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4, !dbg !8
    #dbg_declare(ptr %value, !9, !DIExpression(), !8)
  %index = alloca i32, align 4, !dbg !10
  store i32 0, ptr %value, align 4, !dbg !8
    #dbg_declare(ptr %index, !12, !DIExpression(), !10)
  store i32 0, ptr %index, align 4, !dbg !10
  br label %for_loop_condition, !dbg !10

for_loop_condition:                               ; preds = %for_loop_update_index, %entry
  %0 = load i32, ptr %index, align 4, !dbg !10
  %1 = icmp slt i32 %0, 10, !dbg !10
  %2 = zext i1 %1 to i8, !dbg !10
  %3 = trunc i8 %2 to i1, !dbg !10
  br i1 %3, label %for_loop_then, label %for_loop_after, !dbg !10

for_loop_then:                                    ; preds = %for_loop_condition
  %4 = load i32, ptr %value, align 4, !dbg !10
  %5 = load i32, ptr %index, align 4, !dbg !10
  %6 = add i32 %4, %5, !dbg !10
  store i32 %6, ptr %value, align 4, !dbg !13
  br label %for_loop_update_index, !dbg !13

for_loop_update_index:                            ; preds = %for_loop_then
  %7 = load i32, ptr %index, align 4, !dbg !10
  %8 = add i32 %7, 1, !dbg !10
  store i32 %8, ptr %index, align 4, !dbg !10
  br label %for_loop_condition, !dbg !10

for_loop_after:                                   ; preds = %for_loop_condition
  %9 = load i32, ptr %value, align 4, !dbg !14
  ret i32 %9, !dbg !14
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_for_loop.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 5, column: 5, scope: !3)
!9 = !DILocalVariable(name: "value", scope: !3, file: !2, line: 5, type: !6)
!10 = !DILocation(line: 7, column: 5, scope: !11)
!11 = distinct !DILexicalBlock(scope: !3, file: !2, line: 7, column: 5)
!12 = !DILocalVariable(name: "index", scope: !11, file: !2, line: 7, type: !6)
!13 = !DILocation(line: 9, column: 9, scope: !11)
!14 = !DILocation(line: 12, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Function Call", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_function_call.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Debug_information_run() #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4, !dbg !8
  %0 = call i32 @Debug_information_add(i32 noundef 1, i32 noundef 2), !dbg !9
    #dbg_declare(ptr %value, !10, !DIExpression(), !8)
  store i32 %0, ptr %value, align 4, !dbg !8
  %1 = load i32, ptr %value, align 4, !dbg !11
  ret i32 %1, !dbg !11
}}

; Function Attrs: convergent
define private i32 @Debug_information_add(i32 noundef %"arguments[0].lhs", i32 noundef %"arguments[1].rhs") #0 !dbg !12 {{
entry:
  %lhs = alloca i32, align 4
  %rhs = alloca i32, align 4
  store i32 %"arguments[0].lhs", ptr %lhs, align 4
    #dbg_declare(ptr %lhs, !16, !DIExpression(), !18)
  store i32 %"arguments[1].rhs", ptr %rhs, align 4
    #dbg_declare(ptr %rhs, !17, !DIExpression(), !19)
  %0 = load i32, ptr %lhs, align 4, !dbg !20
  %1 = load i32, ptr %rhs, align 4, !dbg !20
  %2 = add i32 %0, %1, !dbg !20
  ret i32 %2, !dbg !21
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_function_call.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 8, type: !4, scopeLine: 9, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 10, column: 5, scope: !3)
!9 = !DILocation(line: 10, column: 17, scope: !3)
!10 = !DILocalVariable(name: "value", scope: !3, file: !2, line: 10, type: !6)
!11 = !DILocation(line: 11, column: 5, scope: !3)
!12 = distinct !DISubprogram(name: "add", linkageName: "Debug_information_add", scope: null, file: !2, line: 3, type: !13, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !15)
!13 = !DISubroutineType(types: !14)
!14 = !{{!6, !6, !6}}
!15 = !{{!16, !17}}
!16 = !DILocalVariable(name: "lhs", arg: 1, scope: !12, file: !2, line: 3, type: !6)
!17 = !DILocalVariable(name: "rhs", arg: 2, scope: !12, file: !2, line: 3, type: !6)
!18 = !DILocation(line: 3, column: 14, scope: !12)
!19 = !DILocation(line: 3, column: 26, scope: !12)
!20 = !DILocation(line: 4, column: 1, scope: !12)
!21 = !DILocation(line: 5, column: 5, scope: !12)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Imported Function Constructor", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_function_constructor_consumer.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Debug_information_function_constructor_provider", parse_and_get_file_path(g_test_source_files_path / "debug_information_function_constructor_provider.iris") },
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Debug_information_function_constructor_consumer_run() #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4, !dbg !8
  %0 = call i32 @Debug_information_function_constructor_provider__at__add__at__2834052215564097615(i32 noundef 1, i32 noundef 2), !dbg !9
    #dbg_declare(ptr %value, !10, !DIExpression(), !8)
  store i32 %0, ptr %value, align 4, !dbg !8
  %1 = load i32, ptr %value, align 4, !dbg !11
  ret i32 %1, !dbg !11
}}

; Function Attrs: convergent
define private i32 @Debug_information_function_constructor_provider__at__add__at__2834052215564097615(i32 noundef %"arguments[0].lhs", i32 noundef %"arguments[1].rhs") #0 !dbg !12 {{
entry:
  %lhs = alloca i32, align 4
  %rhs = alloca i32, align 4
  store i32 %"arguments[0].lhs", ptr %lhs, align 4
    #dbg_declare(ptr %lhs, !17, !DIExpression(), !19)
  store i32 %"arguments[1].rhs", ptr %rhs, align 4
    #dbg_declare(ptr %rhs, !18, !DIExpression(), !20)
  %0 = load i32, ptr %lhs, align 4, !dbg !21
  %1 = load i32, ptr %rhs, align 4, !dbg !21
  %2 = add i32 %0, %1, !dbg !21
  ret i32 %2, !dbg !22
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_function_constructor_consumer.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_function_constructor_consumer_run", scope: null, file: !2, line: 5, type: !4, scopeLine: 6, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 7, column: 5, scope: !3)
!9 = !DILocation(line: 7, column: 17, scope: !3)
!10 = !DILocalVariable(name: "value", scope: !3, file: !2, line: 7, type: !6)
!11 = !DILocation(line: 8, column: 5, scope: !3)
!12 = distinct !DISubprogram(name: "Debug_information_function_constructor_provider__at__add__at__2834052215564097615", linkageName: "Debug_information_function_constructor_provider__at__add__at__2834052215564097615", scope: null, file: !13, line: 5, type: !14, scopeLine: 5, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !16)
!13 = !DIFile(filename: "debug_information_function_constructor_provider.iris", directory: "{}")
!14 = !DISubroutineType(types: !15)
!15 = !{{!6, !6, !6}}
!16 = !{{!17, !18}}
!17 = !DILocalVariable(name: "lhs", arg: 1, scope: !12, file: !13, line: 5, type: !6)
!18 = !DILocalVariable(name: "rhs", arg: 2, scope: !12, file: !13, line: 5, type: !6)
!19 = !DILocation(line: 5, column: 22, scope: !12)
!20 = !DILocation(line: 5, column: 39, scope: !12)
!21 = !DILocation(line: 5, column: 12, scope: !12)
!22 = !DILocation(line: 7, column: 9, scope: !12)
)", g_test_source_files_path.generic_string(), g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information If", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_if.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define private i32 @Debug_information_run(i32 noundef %"arguments[0].value") #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
    #dbg_declare(ptr %value, !8, !DIExpression(), !9)
  %0 = load i32, ptr %value, align 4, !dbg !10
  %1 = icmp eq i32 %0, 0, !dbg !10
  %2 = zext i1 %1 to i8, !dbg !10
  %3 = trunc i8 %2 to i1, !dbg !10
  br i1 %3, label %if_s0_then, label %if_s1_else, !dbg !10

if_s0_then:                                       ; preds = %entry
  ret i32 1, !dbg !11

if_s1_else:                                       ; preds = %entry
  %4 = load i32, ptr %value, align 4, !dbg !13
  %5 = icmp eq i32 %4, 1, !dbg !13
  %6 = zext i1 %5 to i8, !dbg !13
  %7 = trunc i8 %6 to i1, !dbg !13
  br i1 %7, label %if_s2_then, label %if_s3_else, !dbg !13

if_s2_then:                                       ; preds = %if_s1_else
  ret i32 2, !dbg !14

if_s3_else:                                       ; preds = %if_s1_else
  ret i32 3, !dbg !16
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_if.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6, !6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{!8}}
!8 = !DILocalVariable(name: "value", arg: 1, scope: !3, file: !2, line: 3, type: !6)
!9 = !DILocation(line: 3, column: 14, scope: !3)
!10 = !DILocation(line: 5, column: 8, scope: !3)
!11 = !DILocation(line: 7, column: 9, scope: !12)
!12 = distinct !DILexicalBlock(scope: !3, file: !2, line: 6, column: 5)
!13 = !DILocation(line: 9, column: 13, scope: !3)
!14 = !DILocation(line: 11, column: 9, scope: !15)
!15 = distinct !DILexicalBlock(scope: !3, file: !2, line: 10, column: 5)
!16 = !DILocation(line: 15, column: 9, scope: !17)
!17 = distinct !DILexicalBlock(scope: !3, file: !2, line: 14, column: 5)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Struct", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_structs.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.Debug_information_Vector2i = type {{ i32, i32 }}

; Function Attrs: convergent
define private i64 @Debug_information_instantiate() #0 !dbg !3 {{
entry:
  %instance = alloca %struct.Debug_information_Vector2i, align 4, !dbg !12
  %0 = getelementptr inbounds %struct.Debug_information_Vector2i, ptr %instance, i32 0, i32 0, !dbg !12
  store i32 1, ptr %0, align 4, !dbg !12
  %1 = getelementptr inbounds %struct.Debug_information_Vector2i, ptr %instance, i32 0, i32 1, !dbg !12
  store i32 2, ptr %1, align 4, !dbg !12
    #dbg_declare(ptr %instance, !13, !DIExpression(), !12)
  %2 = getelementptr inbounds %struct.Debug_information_Vector2i, ptr %instance, i32 0, i32 0, !dbg !14
  %3 = load i64, ptr %2, align 4, !dbg !14
  ret i64 %3, !dbg !14
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_structs.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "instantiate", linkageName: "Debug_information_instantiate", scope: null, file: !2, line: 9, type: !4, scopeLine: 10, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !11)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DICompositeType(tag: DW_TAG_structure_type, name: "Debug_information_Vector2i", file: !2, line: 3, size: 64, align: 8, elements: !7)
!7 = !{{!8, !10}}
!8 = !DIDerivedType(tag: DW_TAG_member, name: "x", file: !2, line: 5, baseType: !9, size: 32, align: 32)
!9 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!10 = !DIDerivedType(tag: DW_TAG_member, name: "y", file: !2, line: 6, baseType: !9, size: 32, align: 32, offset: 32)
!11 = !{{}}
!12 = !DILocation(line: 11, column: 5, scope: !3)
!13 = !DILocalVariable(name: "instance", scope: !3, file: !2, line: 11, type: !6)
!14 = !DILocation(line: 12, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Switch", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_switch.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define private i32 @Debug_information_run(i32 noundef %"arguments[0].value") #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
    #dbg_declare(ptr %value, !8, !DIExpression(), !9)
  %0 = load i32, ptr %value, align 4, !dbg !10
  switch i32 %0, label %switch_case_default [
    i32 0, label %switch_case_i0_
    i32 1, label %switch_case_i1_
  ], !dbg !10

switch_after:                                     ; preds = %switch_case_default, %switch_case_i1_
  %1 = load i32, ptr %value, align 4, !dbg !11
  ret i32 %1, !dbg !11

switch_case_i0_:                                  ; preds = %entry
  ret i32 10, !dbg !12

switch_case_i1_:                                  ; preds = %entry
  br label %switch_after, !dbg !13

switch_case_default:                              ; preds = %entry
  br label %switch_after, !dbg !14
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_switch.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6, !6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{!8}}
!8 = !DILocalVariable(name: "value", arg: 1, scope: !3, file: !2, line: 3, type: !6)
!9 = !DILocation(line: 3, column: 14, scope: !3)
!10 = !DILocation(line: 5, column: 5, scope: !3)
!11 = !DILocation(line: 15, column: 5, scope: !3)
!12 = !DILocation(line: 8, column: 9, scope: !3)
!13 = !DILocation(line: 10, column: 9, scope: !3)
!14 = !DILocation(line: 12, column: 9, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Temporary Replacement", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_temporary_replacement.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%struct.Debug_information_temporary_replacement_My_struct = type {{ ptr, ptr }}

; Function Attrs: convergent
define private void @Debug_information_temporary_replacement_run() #0 !dbg !3 {{
entry:
  %instance = alloca %struct.Debug_information_temporary_replacement_My_struct, align 8, !dbg !7
  %0 = getelementptr inbounds %struct.Debug_information_temporary_replacement_My_struct, ptr %instance, i32 0, i32 0, !dbg !7
  store ptr null, ptr %0, align 8, !dbg !7
  %1 = getelementptr inbounds %struct.Debug_information_temporary_replacement_My_struct, ptr %instance, i32 0, i32 1, !dbg !7
  store ptr null, ptr %1, align 8, !dbg !7
    #dbg_declare(ptr %instance, !8, !DIExpression(), !7)
  ret void, !dbg !7
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_temporary_replacement.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_temporary_replacement_run", scope: null, file: !2, line: 10, type: !4, scopeLine: 11, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{{null}}
!6 = !{{}}
!7 = !DILocation(line: 12, column: 5, scope: !3)
!8 = !DILocalVariable(name: "instance", scope: !3, file: !2, line: 12, type: !9)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "Debug_information_temporary_replacement_My_struct", file: !2, line: 3, size: 128, align: 8, elements: !10)
!10 = !{{!11, !13}}
!11 = !DIDerivedType(tag: DW_TAG_member, name: "a", file: !2, line: 4, baseType: !12, size: 64, align: 64)
!12 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!13 = !DIDerivedType(tag: DW_TAG_member, name: "b", file: !2, line: 5, baseType: !14, size: 64, align: 64, offset: 64)
!14 = !DIDerivedType(tag: DW_TAG_typedef, name: "Debug_information_temporary_replacement_My_alias", file: !2, line: 8, baseType: !12)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Union", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_unions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
%union.Debug_information_My_int = type {{ i32 }}

; Function Attrs: convergent
define private i32 @Debug_information_instantiate() #0 !dbg !3 {{
entry:
  %instance = alloca %union.Debug_information_My_int, align 4, !dbg !13
  store i32 0, ptr %instance, align 4, !dbg !13
    #dbg_declare(ptr %instance, !14, !DIExpression(), !13)
  %0 = getelementptr inbounds %union.Debug_information_My_int, ptr %instance, i32 0, i32 0, !dbg !15
  %1 = load i32, ptr %0, align 4, !dbg !15
  ret i32 %1, !dbg !15
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_unions.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "instantiate", linkageName: "Debug_information_instantiate", scope: null, file: !2, line: 9, type: !4, scopeLine: 10, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !12)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DICompositeType(tag: DW_TAG_union_type, name: "Debug_information_My_int", file: !2, line: 3, size: 32, align: 8, elements: !7)
!7 = !{{!8, !10}}
!8 = !DIDerivedType(tag: DW_TAG_member, name: "x", file: !2, line: 5, baseType: !9, size: 32, align: 8)
!9 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!10 = !DIDerivedType(tag: DW_TAG_member, name: "y", file: !2, line: 6, baseType: !11, size: 32, align: 8)
!11 = !DIBasicType(name: "float", size: 32, encoding: DW_ATE_float)
!12 = !{{}}
!13 = !DILocation(line: 11, column: 5, scope: !3)
!14 = !DILocalVariable(name: "instance", scope: !3, file: !2, line: 11, type: !6)
!15 = !DILocation(line: 12, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information Variables", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_variables.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Debug_information_run() #0 !dbg !3 {{
entry:
  %i = alloca i32, align 4, !dbg !8
    #dbg_declare(ptr %i, !9, !DIExpression(), !8)
  store i32 0, ptr %i, align 4, !dbg !8
  store i32 2, ptr %i, align 4, !dbg !10
  %0 = load i32, ptr %i, align 4, !dbg !11
  ret i32 %0, !dbg !11
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_variables.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 5, column: 5, scope: !3)
!9 = !DILocalVariable(name: "i", scope: !3, file: !2, line: 5, type: !6)
!10 = !DILocation(line: 6, column: 5, scope: !3)
!11 = !DILocation(line: 7, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Debug Information While Loop", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_while_loop.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Debug_information_run() #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4, !dbg !8
    #dbg_declare(ptr %value, !9, !DIExpression(), !8)
  %index = alloca i32, align 4, !dbg !10
  store i32 0, ptr %value, align 4, !dbg !8
    #dbg_declare(ptr %index, !11, !DIExpression(), !10)
  store i32 0, ptr %index, align 4, !dbg !10
  br label %while_loop_condition, !dbg !10

while_loop_condition:                             ; preds = %while_loop_then, %entry
  %0 = load i32, ptr %index, align 4, !dbg !10
  %1 = icmp slt i32 %0, 10, !dbg !10
  %2 = zext i1 %1 to i8, !dbg !10
  %3 = trunc i8 %2 to i1, !dbg !10
  br i1 %3, label %while_loop_then, label %while_loop_after, !dbg !10

while_loop_then:                                  ; preds = %while_loop_condition
  %4 = load i32, ptr %value, align 4, !dbg !10
  %5 = load i32, ptr %index, align 4, !dbg !10
  %6 = add i32 %4, %5, !dbg !10
  store i32 %6, ptr %value, align 4, !dbg !12
  %7 = load i32, ptr %index, align 4, !dbg !12
  %8 = add i32 %7, 1, !dbg !12
  store i32 %8, ptr %index, align 4, !dbg !14
  br label %while_loop_condition, !dbg !15

while_loop_after:                                 ; preds = %while_loop_condition
  br label %while_loop_then1, !dbg !16

while_loop_then1:                                 ; preds = %if_s1_after, %while_loop_after
  %9 = load i32, ptr %index, align 4, !dbg !16
  %10 = add i32 %9, 1, !dbg !16
  store i32 %10, ptr %index, align 4, !dbg !17
  %11 = load i32, ptr %index, align 4, !dbg !19
  %12 = icmp sge i32 %11, 20, !dbg !19
  %13 = zext i1 %12 to i8, !dbg !19
  %14 = trunc i8 %13 to i1, !dbg !19
  br i1 %14, label %if_s0_then, label %if_s1_after, !dbg !19

while_loop_after2:                                ; preds = %if_s0_then
  %15 = load i32, ptr %value, align 4, !dbg !20
  ret i32 %15, !dbg !20

if_s0_then:                                       ; preds = %while_loop_then1
  br label %while_loop_after2, !dbg !21

if_s1_after:                                      ; preds = %while_loop_then1
  br label %while_loop_then1, !dbg !23
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_while_loop.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "run", linkageName: "Debug_information_run", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{}}
!8 = !DILocation(line: 5, column: 5, scope: !3)
!9 = !DILocalVariable(name: "value", scope: !3, file: !2, line: 5, type: !6)
!10 = !DILocation(line: 7, column: 5, scope: !3)
!11 = !DILocalVariable(name: "index", scope: !3, file: !2, line: 7, type: !6)
!12 = !DILocation(line: 10, column: 9, scope: !13)
!13 = distinct !DILexicalBlock(scope: !3, file: !2, line: 8, column: 5)
!14 = !DILocation(line: 11, column: 9, scope: !13)
!15 = !DILocation(line: 8, column: 11, scope: !13)
!16 = !DILocation(line: 14, column: 11, scope: !3)
!17 = !DILocation(line: 16, column: 9, scope: !18)
!18 = distinct !DILexicalBlock(scope: !3, file: !2, line: 14, column: 5)
!19 = !DILocation(line: 17, column: 12, scope: !18)
!20 = !DILocation(line: 23, column: 5, scope: !3)
!21 = !DILocation(line: 19, column: 13, scope: !22)
!22 = distinct !DILexicalBlock(scope: !18, file: !2, line: 18, column: 9)
!23 = !DILocation(line: 14, column: 11, scope: !18)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Decimal Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Decimal_expressions_decimal_constants() #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i64, align 8
  %d = alloca i32, align 4
  store i32 15, ptr %a, align 4
  store i32 15700, ptr %b, align 4
  store i64 1234567000, ptr %c, align 8
  store i32 10000, ptr %d, align 4
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_32_arithmetic(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %sum = alloca i32, align 4
  %diff = alloca i32, align 4
  %product = alloca i32, align 4
  %quotient = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = add i32 %0, %1
  store i32 %2, ptr %sum, align 4
  %3 = load i32, ptr %x, align 4
  %4 = load i32, ptr %y, align 4
  %5 = sub i32 %3, %4
  store i32 %5, ptr %diff, align 4
  %6 = load i32, ptr %x, align 4
  %7 = load i32, ptr %y, align 4
  %8 = sext i32 %6 to i64
  %9 = sext i32 %7 to i64
  %10 = mul i64 %8, %9
  %11 = sdiv i64 %10, 10000
  %12 = trunc i64 %11 to i32
  store i32 %12, ptr %product, align 4
  %13 = load i32, ptr %x, align 4
  %14 = load i32, ptr %y, align 4
  %15 = sext i32 %13 to i64
  %16 = sext i32 %14 to i64
  %17 = mul i64 %15, 10000
  %18 = sdiv i64 %17, %16
  %19 = trunc i64 %18 to i32
  store i32 %19, ptr %quotient, align 4
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_64_arithmetic(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  %sum = alloca i64, align 8
  %diff = alloca i64, align 8
  %product = alloca i64, align 8
  %quotient = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = add i64 %0, %1
  store i64 %2, ptr %sum, align 8
  %3 = load i64, ptr %x, align 8
  %4 = load i64, ptr %y, align 8
  %5 = sub i64 %3, %4
  store i64 %5, ptr %diff, align 8
  %6 = load i64, ptr %x, align 8
  %7 = load i64, ptr %y, align 8
  %8 = sext i64 %6 to i128
  %9 = sext i64 %7 to i128
  %10 = mul i128 %8, %9
  %11 = sdiv i128 %10, 10000000
  %12 = trunc i128 %11 to i64
  store i64 %12, ptr %product, align 8
  %13 = load i64, ptr %x, align 8
  %14 = load i64, ptr %y, align 8
  %15 = sext i64 %13 to i128
  %16 = sext i64 %14 to i128
  %17 = mul i128 %15, 10000000
  %18 = sdiv i128 %17, %16
  %19 = trunc i128 %18 to i64
  store i64 %19, ptr %quotient, align 8
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_32_comparisons(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %eq = alloca i8, align 1
  %neq = alloca i8, align 1
  %lt = alloca i8, align 1
  %le = alloca i8, align 1
  %gt = alloca i8, align 1
  %ge = alloca i8, align 1
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = icmp eq i32 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %eq, align 1
  %4 = load i32, ptr %x, align 4
  %5 = load i32, ptr %y, align 4
  %6 = icmp ne i32 %4, %5
  %7 = zext i1 %6 to i8
  store i8 %7, ptr %neq, align 1
  %8 = load i32, ptr %x, align 4
  %9 = load i32, ptr %y, align 4
  %10 = icmp slt i32 %8, %9
  %11 = zext i1 %10 to i8
  store i8 %11, ptr %lt, align 1
  %12 = load i32, ptr %x, align 4
  %13 = load i32, ptr %y, align 4
  %14 = icmp sle i32 %12, %13
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %le, align 1
  %16 = load i32, ptr %x, align 4
  %17 = load i32, ptr %y, align 4
  %18 = icmp sgt i32 %16, %17
  %19 = zext i1 %18 to i8
  store i8 %19, ptr %gt, align 1
  %20 = load i32, ptr %x, align 4
  %21 = load i32, ptr %y, align 4
  %22 = icmp sge i32 %20, %21
  %23 = zext i1 %22 to i8
  store i8 %23, ptr %ge, align 1
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_64_comparisons(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  %eq = alloca i8, align 1
  %neq = alloca i8, align 1
  %lt = alloca i8, align 1
  %le = alloca i8, align 1
  %gt = alloca i8, align 1
  %ge = alloca i8, align 1
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = icmp eq i64 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %eq, align 1
  %4 = load i64, ptr %x, align 8
  %5 = load i64, ptr %y, align 8
  %6 = icmp ne i64 %4, %5
  %7 = zext i1 %6 to i8
  store i8 %7, ptr %neq, align 1
  %8 = load i64, ptr %x, align 8
  %9 = load i64, ptr %y, align 8
  %10 = icmp slt i64 %8, %9
  %11 = zext i1 %10 to i8
  store i8 %11, ptr %lt, align 1
  %12 = load i64, ptr %x, align 8
  %13 = load i64, ptr %y, align 8
  %14 = icmp sle i64 %12, %13
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %le, align 1
  %16 = load i64, ptr %x, align 8
  %17 = load i64, ptr %y, align 8
  %18 = icmp sgt i64 %16, %17
  %19 = zext i1 %18 to i8
  store i8 %19, ptr %gt, align 1
  %20 = load i64, ptr %x, align 8
  %21 = load i64, ptr %y, align 8
  %22 = icmp sge i64 %20, %21
  %23 = zext i1 %22 to i8
  store i8 %23, ptr %ge, align 1
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_casts(i32 noundef %"arguments[0].i32_value", i64 noundef %"arguments[1].i64_value", float noundef %"arguments[2].f32_value", double noundef %"arguments[3].f64_value", i32 noundef %"arguments[4].d4_value", i64 noundef %"arguments[5].d7_value") #0 {
entry:
  %i32_value = alloca i32, align 4
  %i64_value = alloca i64, align 8
  %f32_value = alloca float, align 4
  %f64_value = alloca double, align 8
  %d4_value = alloca i32, align 4
  %d7_value = alloca i64, align 8
  %i32_to_d4 = alloca i32, align 4
  %i32_to_d7 = alloca i64, align 8
  %i64_to_d4 = alloca i32, align 4
  %i64_to_d7 = alloca i64, align 8
  %d4_to_i32 = alloca i32, align 4
  %d4_to_i64 = alloca i64, align 8
  %d7_to_i32 = alloca i32, align 4
  %d7_to_i64 = alloca i64, align 8
  %f32_to_d4 = alloca i32, align 4
  %f32_to_d7 = alloca i64, align 8
  %f64_to_d4 = alloca i32, align 4
  %f64_to_d7 = alloca i64, align 8
  %d4_to_f32 = alloca float, align 4
  %d4_to_f64 = alloca double, align 8
  %d7_to_f32 = alloca float, align 4
  %d7_to_f64 = alloca double, align 8
  %d4_to_d7 = alloca i64, align 8
  %d7_to_d4 = alloca i32, align 4
  %rounded_positive_i32 = alloca i32, align 4
  %rounded_negative_i32 = alloca i32, align 4
  %rounded_positive_i64 = alloca i64, align 8
  %rounded_negative_i64 = alloca i64, align 8
  %rounded_f32_positive_d4 = alloca i32, align 4
  %rounded_f32_negative_d4 = alloca i32, align 4
  %rounded_f64_positive_d7 = alloca i64, align 8
  %rounded_f64_negative_d7 = alloca i64, align 8
  store i32 %"arguments[0].i32_value", ptr %i32_value, align 4
  store i64 %"arguments[1].i64_value", ptr %i64_value, align 8
  store float %"arguments[2].f32_value", ptr %f32_value, align 4
  store double %"arguments[3].f64_value", ptr %f64_value, align 8
  store i32 %"arguments[4].d4_value", ptr %d4_value, align 4
  store i64 %"arguments[5].d7_value", ptr %d7_value, align 8
  %0 = load i32, ptr %i32_value, align 4
  %1 = mul i32 %0, 10000
  store i32 %1, ptr %i32_to_d4, align 4
  %2 = load i32, ptr %i32_value, align 4
  %3 = sext i32 %2 to i64
  %4 = mul i64 %3, 10000000
  store i64 %4, ptr %i32_to_d7, align 8
  %5 = load i64, ptr %i64_value, align 8
  %6 = trunc i64 %5 to i32
  %7 = mul i32 %6, 10000
  store i32 %7, ptr %i64_to_d4, align 4
  %8 = load i64, ptr %i64_value, align 8
  %9 = mul i64 %8, 10000000
  store i64 %9, ptr %i64_to_d7, align 8
  %10 = load i32, ptr %d4_value, align 4
  %11 = sext i32 %10 to i64
  %12 = icmp sge i64 %11, 0
  %13 = select i1 %12, i64 5000, i64 -5000
  %14 = add i64 %11, %13
  %15 = sdiv i64 %14, 10000
  %16 = trunc i64 %15 to i32
  store i32 %16, ptr %d4_to_i32, align 4
  %17 = load i32, ptr %d4_value, align 4
  %18 = sext i32 %17 to i64
  %19 = icmp sge i64 %18, 0
  %20 = select i1 %19, i64 5000, i64 -5000
  %21 = add i64 %18, %20
  %22 = sdiv i64 %21, 10000
  store i64 %22, ptr %d4_to_i64, align 8
  %23 = load i64, ptr %d7_value, align 8
  %24 = sext i64 %23 to i128
  %25 = icmp sge i128 %24, 0
  %26 = select i1 %25, i128 5000000, i128 -5000000
  %27 = add i128 %24, %26
  %28 = sdiv i128 %27, 10000000
  %29 = trunc i128 %28 to i32
  store i32 %29, ptr %d7_to_i32, align 4
  %30 = load i64, ptr %d7_value, align 8
  %31 = sext i64 %30 to i128
  %32 = icmp sge i128 %31, 0
  %33 = select i1 %32, i128 5000000, i128 -5000000
  %34 = add i128 %31, %33
  %35 = sdiv i128 %34, 10000000
  %36 = trunc i128 %35 to i64
  store i64 %36, ptr %d7_to_i64, align 8
  %37 = load float, ptr %f32_value, align 4
  %38 = fmul float %37, 1.000000e+04
  %39 = fcmp oge float %38, 0.000000e+00
  %40 = select i1 %39, float 5.000000e-01, float -5.000000e-01
  %41 = fadd float %38, %40
  %42 = fptosi float %41 to i32
  store i32 %42, ptr %f32_to_d4, align 4
  %43 = load float, ptr %f32_value, align 4
  %44 = fmul float %43, 1.000000e+07
  %45 = fcmp oge float %44, 0.000000e+00
  %46 = select i1 %45, float 5.000000e-01, float -5.000000e-01
  %47 = fadd float %44, %46
  %48 = fptosi float %47 to i64
  store i64 %48, ptr %f32_to_d7, align 8
  %49 = load double, ptr %f64_value, align 8
  %50 = fmul double %49, 1.000000e+04
  %51 = fcmp oge double %50, 0.000000e+00
  %52 = select i1 %51, double 5.000000e-01, double -5.000000e-01
  %53 = fadd double %50, %52
  %54 = fptosi double %53 to i32
  store i32 %54, ptr %f64_to_d4, align 4
  %55 = load double, ptr %f64_value, align 8
  %56 = fmul double %55, 1.000000e+07
  %57 = fcmp oge double %56, 0.000000e+00
  %58 = select i1 %57, double 5.000000e-01, double -5.000000e-01
  %59 = fadd double %56, %58
  %60 = fptosi double %59 to i64
  store i64 %60, ptr %f64_to_d7, align 8
  %61 = load i32, ptr %d4_value, align 4
  %62 = sitofp i32 %61 to float
  %63 = fdiv float %62, 1.000000e+04
  store float %63, ptr %d4_to_f32, align 4
  %64 = load i32, ptr %d4_value, align 4
  %65 = sitofp i32 %64 to double
  %66 = fdiv double %65, 1.000000e+04
  store double %66, ptr %d4_to_f64, align 8
  %67 = load i64, ptr %d7_value, align 8
  %68 = sitofp i64 %67 to float
  %69 = fdiv float %68, 1.000000e+07
  store float %69, ptr %d7_to_f32, align 4
  %70 = load i64, ptr %d7_value, align 8
  %71 = sitofp i64 %70 to double
  %72 = fdiv double %71, 1.000000e+07
  store double %72, ptr %d7_to_f64, align 8
  %73 = load i32, ptr %d4_value, align 4
  %74 = sext i32 %73 to i128
  %75 = mul i128 %74, 1000
  %76 = trunc i128 %75 to i64
  store i64 %76, ptr %d4_to_d7, align 8
  %77 = load i64, ptr %d7_value, align 8
  %78 = sext i64 %77 to i128
  %79 = sdiv i128 %78, 1000
  %80 = trunc i128 %79 to i32
  store i32 %80, ptr %d7_to_d4, align 4
  store i32 1, ptr %rounded_positive_i32, align 4
  store i32 -1, ptr %rounded_negative_i32, align 4
  store i64 1, ptr %rounded_positive_i64, align 8
  store i64 -1, ptr %rounded_negative_i64, align 8
  store i32 12346, ptr %rounded_f32_positive_d4, align 4
  store i32 -12346, ptr %rounded_f32_negative_d4, align 4
  store i64 25000001, ptr %rounded_f64_positive_d7, align 8
  store i64 -25000001, ptr %rounded_f64_negative_d7, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Decimal Casts From Unsigned Integers", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_unsigned_casts.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Decimal_unsigned_casts_decimal_unsigned_casts(i8 noundef zeroext %"arguments[0].u8_value", i32 noundef %"arguments[1].u32_value", i64 noundef %"arguments[2].u64_value") #0 {
entry:
  %u8_value = alloca i8, align 1
  %u32_value = alloca i32, align 4
  %u64_value = alloca i64, align 8
  %u8_to_d7 = alloca i64, align 8
  %u32_to_d4 = alloca i32, align 4
  %u32_to_d7 = alloca i64, align 8
  %u64_to_d7 = alloca i64, align 8
  store i8 %"arguments[0].u8_value", ptr %u8_value, align 1
  store i32 %"arguments[1].u32_value", ptr %u32_value, align 4
  store i64 %"arguments[2].u64_value", ptr %u64_value, align 8
  %0 = load i8, ptr %u8_value, align 1
  %1 = zext i8 %0 to i64
  %2 = mul i64 %1, 10000000
  store i64 %2, ptr %u8_to_d7, align 8
  %3 = load i32, ptr %u32_value, align 4
  %4 = mul i32 %3, 10000
  store i32 %4, ptr %u32_to_d4, align 4
  %5 = load i32, ptr %u32_value, align 4
  %6 = zext i32 %5 to i64
  %7 = mul i64 %6, 10000000
  store i64 %7, ptr %u32_to_d7, align 8
  %8 = load i64, ptr %u64_value, align 8
  %9 = mul i64 %8, 10000000
  store i64 %9, ptr %u64_to_d7, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Decimal Overflow Checks Disabled", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_overflow_checks.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_multiply(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = sext i32 %0 to i64
  %3 = sext i32 %1 to i64
  %4 = mul i64 %2, %3
  %5 = sdiv i64 %4, 10000
  %6 = trunc i64 %5 to i32
  ret i32 %6
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_checked_divide(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = sext i64 %0 to i128
  %3 = sext i64 %1 to i128
  %4 = mul i128 %2, 10000000
  %5 = sdiv i128 %4, %3
  %6 = trunc i128 %5 to i64
  ret i64 %6
}

; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_decimal_narrowing_cast(i64 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  %0 = load i64, ptr %x, align 8
  %1 = sext i64 %0 to i128
  %2 = sdiv i128 %1, 1000
  %3 = trunc i128 %2 to i32
  ret i32 %3
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_checked_decimal_widening_cast(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = sext i32 %0 to i128
  %2 = mul i128 %1, 1000
  %3 = trunc i128 %2 to i64
  ret i64 %3
}

; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_integer_cast(i64 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  %0 = load i64, ptr %x, align 8
  %1 = sext i64 %0 to i128
  %2 = icmp sge i128 %1, 0
  %3 = select i1 %2, i128 5000000, i128 -5000000
  %4 = add i128 %1, %3
  %5 = sdiv i128 %4, 10000000
  %6 = trunc i128 %5 to i32
  ret i32 %6
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_unchecked_integer_cast(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = sext i32 %0 to i64
  %2 = icmp sge i64 %1, 0
  %3 = select i1 %2, i64 5000, i64 -5000
  %4 = add i64 %1, %3
  %5 = sdiv i64 %4, 10000
  ret i64 %5
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Decimal Overflow Checks Enabled", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_overflow_checks.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@iris_error_string = private unnamed_addr constant [134 x i8] c"decimal_overflow_checks.iris:5:12: Decimal overflow in decimal multiplication in 'Decimal_overflow_checks.checked_multiply' at 5:12!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [128 x i8] c"decimal_overflow_checks.iris:10:12: Decimal overflow in decimal division in 'Decimal_overflow_checks.checked_divide' at 10:12!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [157 x i8] c"decimal_overflow_checks.iris:15:12: Decimal overflow in decimal to decimal conversion in 'Decimal_overflow_checks.checked_decimal_narrowing_cast' at 15:12!\0A\00"
@iris_error_string.3 = private unnamed_addr constant [156 x i8] c"decimal_overflow_checks.iris:20:12: Decimal overflow in decimal to decimal conversion in 'Decimal_overflow_checks.checked_decimal_widening_cast' at 20:12!\0A\00"
@iris_error_string.4 = private unnamed_addr constant [147 x i8] c"decimal_overflow_checks.iris:25:12: Decimal overflow in decimal to integer conversion in 'Decimal_overflow_checks.checked_integer_cast' at 25:12!\0A\00"

; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_multiply(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = sext i32 %0 to i64
  %3 = sext i32 %1 to i64
  %4 = mul i64 %2, %3
  %5 = sdiv i64 %4, 10000
  %decimal_overflow_check_at_least_minimum = icmp sge i64 %5, -2147483648
  %decimal_overflow_check_at_most_maximum = icmp sle i64 %5, 2147483647
  %decimal_overflow_check_in_range = and i1 %decimal_overflow_check_at_least_minimum, %decimal_overflow_check_at_most_maximum
  br i1 %decimal_overflow_check_in_range, label %decimal_overflow_check_pass, label %decimal_overflow_check_fail

decimal_overflow_check_pass:                      ; preds = %entry
  %6 = trunc i64 %5 to i32
  ret i32 %6

decimal_overflow_check_fail:                      ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %7 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %8 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_checked_divide(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = sext i64 %0 to i128
  %3 = sext i64 %1 to i128
  %4 = mul i128 %2, 10000000
  %5 = sdiv i128 %4, %3
  %decimal_overflow_check_at_least_minimum = icmp sge i128 %5, -9223372036854775808
  %decimal_overflow_check_at_most_maximum = icmp sle i128 %5, 9223372036854775807
  %decimal_overflow_check_in_range = and i1 %decimal_overflow_check_at_least_minimum, %decimal_overflow_check_at_most_maximum
  br i1 %decimal_overflow_check_in_range, label %decimal_overflow_check_pass, label %decimal_overflow_check_fail

decimal_overflow_check_pass:                      ; preds = %entry
  %6 = trunc i128 %5 to i64
  ret i64 %6

decimal_overflow_check_fail:                      ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %7 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer)
  %8 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_decimal_narrowing_cast(i64 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  %0 = load i64, ptr %x, align 8
  %1 = sext i64 %0 to i128
  %2 = sdiv i128 %1, 1000
  %decimal_overflow_check_at_least_minimum = icmp sge i128 %2, -2147483648
  %decimal_overflow_check_at_most_maximum = icmp sle i128 %2, 2147483647
  %decimal_overflow_check_in_range = and i1 %decimal_overflow_check_at_least_minimum, %decimal_overflow_check_at_most_maximum
  br i1 %decimal_overflow_check_in_range, label %decimal_overflow_check_pass, label %decimal_overflow_check_fail

decimal_overflow_check_pass:                      ; preds = %entry
  %3 = trunc i128 %2 to i32
  ret i32 %3

decimal_overflow_check_fail:                      ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %4 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer)
  %5 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_checked_decimal_widening_cast(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = sext i32 %0 to i128
  %2 = mul i128 %1, 1000
  %decimal_overflow_check_at_least_minimum = icmp sge i128 %2, -9223372036854775808
  %decimal_overflow_check_at_most_maximum = icmp sle i128 %2, 9223372036854775807
  %decimal_overflow_check_in_range = and i1 %decimal_overflow_check_at_least_minimum, %decimal_overflow_check_at_most_maximum
  br i1 %decimal_overflow_check_in_range, label %decimal_overflow_check_pass, label %decimal_overflow_check_fail

decimal_overflow_check_pass:                      ; preds = %entry
  %3 = trunc i128 %2 to i64
  ret i64 %3

decimal_overflow_check_fail:                      ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %4 = call i32 @fputs(ptr @iris_error_string.3, ptr %stderr_pointer)
  %5 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i32 @Decimal_overflow_checks_checked_integer_cast(i64 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  %0 = load i64, ptr %x, align 8
  %1 = sext i64 %0 to i128
  %2 = icmp sge i128 %1, 0
  %3 = select i1 %2, i128 5000000, i128 -5000000
  %4 = add i128 %1, %3
  %5 = sdiv i128 %4, 10000000
  %decimal_overflow_check_at_least_minimum = icmp sge i128 %5, -2147483648
  %decimal_overflow_check_at_most_maximum = icmp sle i128 %5, 2147483647
  %decimal_overflow_check_in_range = and i1 %decimal_overflow_check_at_least_minimum, %decimal_overflow_check_at_most_maximum
  br i1 %decimal_overflow_check_in_range, label %decimal_overflow_check_pass, label %decimal_overflow_check_fail

decimal_overflow_check_pass:                      ; preds = %entry
  %6 = trunc i128 %5 to i32
  ret i32 %6

decimal_overflow_check_fail:                      ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %7 = call i32 @fputs(ptr @iris_error_string.4, ptr %stderr_pointer)
  %8 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define i64 @Decimal_overflow_checks_unchecked_integer_cast(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = sext i32 %0 to i64
  %2 = icmp sge i64 %1, 0
  %3 = select i1 %2, i64 5000, i64 -5000
  %4 = add i64 %1, %3
  %5 = sdiv i64 %4, 10000
  ret i64 %5
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_decimal_overflow_checks = true });
  }

  // The runtime check cannot catch a folded constant -- there is nothing left to branch on -- so an
  // out-of-range constant result is rejected at compile time, in every configuration and regardless
  // of enable_decimal_overflow_checks. Note this test leaves that flag off.
  TEST_CASE("Compile Decimal Constant Overflow Is An Error", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_constant_overflow.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    CHECK_THROWS_WITH(
      test_create_llvm_module(input_file, module_name_to_file_path_map, ""),
      Catch::Matchers::ContainsSubstring("Result of decimal division does not fit the 32-bit backing integer")
        && Catch::Matchers::ContainsSubstring("4500000000")
    );
  }

  TEST_CASE("Compile Decimal Comparisons", "[LLVM_IR]")
  {
    char const* const input_file = "decimal_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Decimal_expressions_decimal_constants() #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i64, align 8
  %d = alloca i32, align 4
  store i32 15, ptr %a, align 4
  store i32 15700, ptr %b, align 4
  store i64 1234567000, ptr %c, align 8
  store i32 10000, ptr %d, align 4
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_32_arithmetic(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %sum = alloca i32, align 4
  %diff = alloca i32, align 4
  %product = alloca i32, align 4
  %quotient = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = add i32 %0, %1
  store i32 %2, ptr %sum, align 4
  %3 = load i32, ptr %x, align 4
  %4 = load i32, ptr %y, align 4
  %5 = sub i32 %3, %4
  store i32 %5, ptr %diff, align 4
  %6 = load i32, ptr %x, align 4
  %7 = load i32, ptr %y, align 4
  %8 = sext i32 %6 to i64
  %9 = sext i32 %7 to i64
  %10 = mul i64 %8, %9
  %11 = sdiv i64 %10, 10000
  %12 = trunc i64 %11 to i32
  store i32 %12, ptr %product, align 4
  %13 = load i32, ptr %x, align 4
  %14 = load i32, ptr %y, align 4
  %15 = sext i32 %13 to i64
  %16 = sext i32 %14 to i64
  %17 = mul i64 %15, 10000
  %18 = sdiv i64 %17, %16
  %19 = trunc i64 %18 to i32
  store i32 %19, ptr %quotient, align 4
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_64_arithmetic(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  %sum = alloca i64, align 8
  %diff = alloca i64, align 8
  %product = alloca i64, align 8
  %quotient = alloca i64, align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = add i64 %0, %1
  store i64 %2, ptr %sum, align 8
  %3 = load i64, ptr %x, align 8
  %4 = load i64, ptr %y, align 8
  %5 = sub i64 %3, %4
  store i64 %5, ptr %diff, align 8
  %6 = load i64, ptr %x, align 8
  %7 = load i64, ptr %y, align 8
  %8 = sext i64 %6 to i128
  %9 = sext i64 %7 to i128
  %10 = mul i128 %8, %9
  %11 = sdiv i128 %10, 10000000
  %12 = trunc i128 %11 to i64
  store i64 %12, ptr %product, align 8
  %13 = load i64, ptr %x, align 8
  %14 = load i64, ptr %y, align 8
  %15 = sext i64 %13 to i128
  %16 = sext i64 %14 to i128
  %17 = mul i128 %15, 10000000
  %18 = sdiv i128 %17, %16
  %19 = trunc i128 %18 to i64
  store i64 %19, ptr %quotient, align 8
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_32_comparisons(i32 noundef %"arguments[0].x", i32 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %eq = alloca i8, align 1
  %neq = alloca i8, align 1
  %lt = alloca i8, align 1
  %le = alloca i8, align 1
  %gt = alloca i8, align 1
  %ge = alloca i8, align 1
  store i32 %"arguments[0].x", ptr %x, align 4
  store i32 %"arguments[1].y", ptr %y, align 4
  %0 = load i32, ptr %x, align 4
  %1 = load i32, ptr %y, align 4
  %2 = icmp eq i32 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %eq, align 1
  %4 = load i32, ptr %x, align 4
  %5 = load i32, ptr %y, align 4
  %6 = icmp ne i32 %4, %5
  %7 = zext i1 %6 to i8
  store i8 %7, ptr %neq, align 1
  %8 = load i32, ptr %x, align 4
  %9 = load i32, ptr %y, align 4
  %10 = icmp slt i32 %8, %9
  %11 = zext i1 %10 to i8
  store i8 %11, ptr %lt, align 1
  %12 = load i32, ptr %x, align 4
  %13 = load i32, ptr %y, align 4
  %14 = icmp sle i32 %12, %13
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %le, align 1
  %16 = load i32, ptr %x, align 4
  %17 = load i32, ptr %y, align 4
  %18 = icmp sgt i32 %16, %17
  %19 = zext i1 %18 to i8
  store i8 %19, ptr %gt, align 1
  %20 = load i32, ptr %x, align 4
  %21 = load i32, ptr %y, align 4
  %22 = icmp sge i32 %20, %21
  %23 = zext i1 %22 to i8
  store i8 %23, ptr %ge, align 1
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_64_comparisons(i64 noundef %"arguments[0].x", i64 noundef %"arguments[1].y") #0 {
entry:
  %x = alloca i64, align 8
  %y = alloca i64, align 8
  %eq = alloca i8, align 1
  %neq = alloca i8, align 1
  %lt = alloca i8, align 1
  %le = alloca i8, align 1
  %gt = alloca i8, align 1
  %ge = alloca i8, align 1
  store i64 %"arguments[0].x", ptr %x, align 8
  store i64 %"arguments[1].y", ptr %y, align 8
  %0 = load i64, ptr %x, align 8
  %1 = load i64, ptr %y, align 8
  %2 = icmp eq i64 %0, %1
  %3 = zext i1 %2 to i8
  store i8 %3, ptr %eq, align 1
  %4 = load i64, ptr %x, align 8
  %5 = load i64, ptr %y, align 8
  %6 = icmp ne i64 %4, %5
  %7 = zext i1 %6 to i8
  store i8 %7, ptr %neq, align 1
  %8 = load i64, ptr %x, align 8
  %9 = load i64, ptr %y, align 8
  %10 = icmp slt i64 %8, %9
  %11 = zext i1 %10 to i8
  store i8 %11, ptr %lt, align 1
  %12 = load i64, ptr %x, align 8
  %13 = load i64, ptr %y, align 8
  %14 = icmp sle i64 %12, %13
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %le, align 1
  %16 = load i64, ptr %x, align 8
  %17 = load i64, ptr %y, align 8
  %18 = icmp sgt i64 %16, %17
  %19 = zext i1 %18 to i8
  store i8 %19, ptr %gt, align 1
  %20 = load i64, ptr %x, align 8
  %21 = load i64, ptr %y, align 8
  %22 = icmp sge i64 %20, %21
  %23 = zext i1 %22 to i8
  store i8 %23, ptr %ge, align 1
  ret void
}

; Function Attrs: convergent
define void @Decimal_expressions_decimal_casts(i32 noundef %"arguments[0].i32_value", i64 noundef %"arguments[1].i64_value", float noundef %"arguments[2].f32_value", double noundef %"arguments[3].f64_value", i32 noundef %"arguments[4].d4_value", i64 noundef %"arguments[5].d7_value") #0 {
entry:
  %i32_value = alloca i32, align 4
  %i64_value = alloca i64, align 8
  %f32_value = alloca float, align 4
  %f64_value = alloca double, align 8
  %d4_value = alloca i32, align 4
  %d7_value = alloca i64, align 8
  %i32_to_d4 = alloca i32, align 4
  %i32_to_d7 = alloca i64, align 8
  %i64_to_d4 = alloca i32, align 4
  %i64_to_d7 = alloca i64, align 8
  %d4_to_i32 = alloca i32, align 4
  %d4_to_i64 = alloca i64, align 8
  %d7_to_i32 = alloca i32, align 4
  %d7_to_i64 = alloca i64, align 8
  %f32_to_d4 = alloca i32, align 4
  %f32_to_d7 = alloca i64, align 8
  %f64_to_d4 = alloca i32, align 4
  %f64_to_d7 = alloca i64, align 8
  %d4_to_f32 = alloca float, align 4
  %d4_to_f64 = alloca double, align 8
  %d7_to_f32 = alloca float, align 4
  %d7_to_f64 = alloca double, align 8
  %d4_to_d7 = alloca i64, align 8
  %d7_to_d4 = alloca i32, align 4
  %rounded_positive_i32 = alloca i32, align 4
  %rounded_negative_i32 = alloca i32, align 4
  %rounded_positive_i64 = alloca i64, align 8
  %rounded_negative_i64 = alloca i64, align 8
  %rounded_f32_positive_d4 = alloca i32, align 4
  %rounded_f32_negative_d4 = alloca i32, align 4
  %rounded_f64_positive_d7 = alloca i64, align 8
  %rounded_f64_negative_d7 = alloca i64, align 8
  store i32 %"arguments[0].i32_value", ptr %i32_value, align 4
  store i64 %"arguments[1].i64_value", ptr %i64_value, align 8
  store float %"arguments[2].f32_value", ptr %f32_value, align 4
  store double %"arguments[3].f64_value", ptr %f64_value, align 8
  store i32 %"arguments[4].d4_value", ptr %d4_value, align 4
  store i64 %"arguments[5].d7_value", ptr %d7_value, align 8
  %0 = load i32, ptr %i32_value, align 4
  %1 = mul i32 %0, 10000
  store i32 %1, ptr %i32_to_d4, align 4
  %2 = load i32, ptr %i32_value, align 4
  %3 = sext i32 %2 to i64
  %4 = mul i64 %3, 10000000
  store i64 %4, ptr %i32_to_d7, align 8
  %5 = load i64, ptr %i64_value, align 8
  %6 = trunc i64 %5 to i32
  %7 = mul i32 %6, 10000
  store i32 %7, ptr %i64_to_d4, align 4
  %8 = load i64, ptr %i64_value, align 8
  %9 = mul i64 %8, 10000000
  store i64 %9, ptr %i64_to_d7, align 8
  %10 = load i32, ptr %d4_value, align 4
  %11 = sext i32 %10 to i64
  %12 = icmp sge i64 %11, 0
  %13 = select i1 %12, i64 5000, i64 -5000
  %14 = add i64 %11, %13
  %15 = sdiv i64 %14, 10000
  %16 = trunc i64 %15 to i32
  store i32 %16, ptr %d4_to_i32, align 4
  %17 = load i32, ptr %d4_value, align 4
  %18 = sext i32 %17 to i64
  %19 = icmp sge i64 %18, 0
  %20 = select i1 %19, i64 5000, i64 -5000
  %21 = add i64 %18, %20
  %22 = sdiv i64 %21, 10000
  store i64 %22, ptr %d4_to_i64, align 8
  %23 = load i64, ptr %d7_value, align 8
  %24 = sext i64 %23 to i128
  %25 = icmp sge i128 %24, 0
  %26 = select i1 %25, i128 5000000, i128 -5000000
  %27 = add i128 %24, %26
  %28 = sdiv i128 %27, 10000000
  %29 = trunc i128 %28 to i32
  store i32 %29, ptr %d7_to_i32, align 4
  %30 = load i64, ptr %d7_value, align 8
  %31 = sext i64 %30 to i128
  %32 = icmp sge i128 %31, 0
  %33 = select i1 %32, i128 5000000, i128 -5000000
  %34 = add i128 %31, %33
  %35 = sdiv i128 %34, 10000000
  %36 = trunc i128 %35 to i64
  store i64 %36, ptr %d7_to_i64, align 8
  %37 = load float, ptr %f32_value, align 4
  %38 = fmul float %37, 1.000000e+04
  %39 = fcmp oge float %38, 0.000000e+00
  %40 = select i1 %39, float 5.000000e-01, float -5.000000e-01
  %41 = fadd float %38, %40
  %42 = fptosi float %41 to i32
  store i32 %42, ptr %f32_to_d4, align 4
  %43 = load float, ptr %f32_value, align 4
  %44 = fmul float %43, 1.000000e+07
  %45 = fcmp oge float %44, 0.000000e+00
  %46 = select i1 %45, float 5.000000e-01, float -5.000000e-01
  %47 = fadd float %44, %46
  %48 = fptosi float %47 to i64
  store i64 %48, ptr %f32_to_d7, align 8
  %49 = load double, ptr %f64_value, align 8
  %50 = fmul double %49, 1.000000e+04
  %51 = fcmp oge double %50, 0.000000e+00
  %52 = select i1 %51, double 5.000000e-01, double -5.000000e-01
  %53 = fadd double %50, %52
  %54 = fptosi double %53 to i32
  store i32 %54, ptr %f64_to_d4, align 4
  %55 = load double, ptr %f64_value, align 8
  %56 = fmul double %55, 1.000000e+07
  %57 = fcmp oge double %56, 0.000000e+00
  %58 = select i1 %57, double 5.000000e-01, double -5.000000e-01
  %59 = fadd double %56, %58
  %60 = fptosi double %59 to i64
  store i64 %60, ptr %f64_to_d7, align 8
  %61 = load i32, ptr %d4_value, align 4
  %62 = sitofp i32 %61 to float
  %63 = fdiv float %62, 1.000000e+04
  store float %63, ptr %d4_to_f32, align 4
  %64 = load i32, ptr %d4_value, align 4
  %65 = sitofp i32 %64 to double
  %66 = fdiv double %65, 1.000000e+04
  store double %66, ptr %d4_to_f64, align 8
  %67 = load i64, ptr %d7_value, align 8
  %68 = sitofp i64 %67 to float
  %69 = fdiv float %68, 1.000000e+07
  store float %69, ptr %d7_to_f32, align 4
  %70 = load i64, ptr %d7_value, align 8
  %71 = sitofp i64 %70 to double
  %72 = fdiv double %71, 1.000000e+07
  store double %72, ptr %d7_to_f64, align 8
  %73 = load i32, ptr %d4_value, align 4
  %74 = sext i32 %73 to i128
  %75 = mul i128 %74, 1000
  %76 = trunc i128 %75 to i64
  store i64 %76, ptr %d4_to_d7, align 8
  %77 = load i64, ptr %d7_value, align 8
  %78 = sext i64 %77 to i128
  %79 = sdiv i128 %78, 1000
  %80 = trunc i128 %79 to i32
  store i32 %80, ptr %d7_to_d4, align 4
  store i32 1, ptr %rounded_positive_i32, align 4
  store i32 -1, ptr %rounded_negative_i32, align 4
  store i64 1, ptr %rounded_positive_i64, align 8
  store i64 -1, ptr %rounded_negative_i64, align 8
  store i32 12346, ptr %rounded_f32_positive_d4, align 4
  store i32 -12346, ptr %rounded_f32_negative_d4, align 4
  store i64 25000001, ptr %rounded_f64_positive_d7, align 8
  store i64 -25000001, ptr %rounded_f64_negative_d7, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Debug Information Decimal Types", "[LLVM_IR]")
  {
    char const* const input_file = "debug_information_decimal_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define void @Debug_information_decimal_expressions_decimal_constants() #0 !dbg !3 {{
entry:
  %a = alloca i32, align 4, !dbg !7
    #dbg_declare(ptr %a, !8, !DIExpression(), !14)
  %b = alloca i32, align 4, !dbg !14
  %c = alloca i64, align 8, !dbg !15
  %d = alloca i32, align 4, !dbg !16
  store i32 15, ptr %a, align 4, !dbg !14
    #dbg_declare(ptr %b, !17, !DIExpression(), !15)
  store i32 15700, ptr %b, align 4, !dbg !15
    #dbg_declare(ptr %c, !22, !DIExpression(), !16)
  store i64 1234567000, ptr %c, align 8, !dbg !16
    #dbg_declare(ptr %d, !27, !DIExpression(), !28)
  store i32 10000, ptr %d, align 4, !dbg !28
  ret void, !dbg !28
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug_information_decimal_expressions.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "decimal_constants", linkageName: "Debug_information_decimal_expressions_decimal_constants", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{{null}}
!6 = !{{}}
!7 = !DILocation(line: 4, column: 1, scope: !3)
!8 = !DILocalVariable(name: "a", scope: !3, file: !2, line: 5, type: !9)
!9 = !DICompositeType(tag: DW_TAG_structure_type, name: "iris::Decimal2", scope: !10, size: 32, align: 32, elements: !11)
!10 = !DINamespace(name: "h", scope: null)
!11 = !{{!12}}
!12 = !DIDerivedType(tag: DW_TAG_member, name: "raw", scope: !10, baseType: !13, size: 32, align: 32)
!13 = !DIBasicType(name: "iris::Decimal2_storage", size: 32, encoding: DW_ATE_signed)
!14 = !DILocation(line: 5, column: 5, scope: !3)
!15 = !DILocation(line: 6, column: 5, scope: !3)
!16 = !DILocation(line: 7, column: 5, scope: !3)
!17 = !DILocalVariable(name: "b", scope: !3, file: !2, line: 6, type: !18)
!18 = !DICompositeType(tag: DW_TAG_structure_type, name: "iris::Decimal4", scope: !10, size: 32, align: 32, elements: !19)
!19 = !{{!20}}
!20 = !DIDerivedType(tag: DW_TAG_member, name: "raw", scope: !10, baseType: !21, size: 32, align: 32)
!21 = !DIBasicType(name: "iris::Decimal4_storage", size: 32, encoding: DW_ATE_signed)
!22 = !DILocalVariable(name: "c", scope: !3, file: !2, line: 7, type: !23)
!23 = !DICompositeType(tag: DW_TAG_structure_type, name: "iris::Decimal7", scope: !10, size: 64, align: 64, elements: !24)
!24 = !{{!25}}
!25 = !DIDerivedType(tag: DW_TAG_member, name: "raw", scope: !10, baseType: !26, size: 64, align: 64)
!26 = !DIBasicType(name: "iris::Decimal7_storage", size: 64, encoding: DW_ATE_signed)
!27 = !DILocalVariable(name: "d", scope: !3, file: !2, line: 8, type: !9)
!28 = !DILocation(line: 8, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Defer Return Value", "[LLVM_IR]")
  {
    char const* const input_file = "defer_return_value.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Defer_return_value_Probe = type { i64, ptr }

; Function Attrs: convergent
define private void @Defer_return_value_clear(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  %1 = getelementptr inbounds %struct.Defer_return_value_Probe, ptr %0, i32 0, i32 0
  store i64 0, ptr %1, align 8
  ret void
}

; Function Attrs: convergent
define private ptr @Defer_return_value_find(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  ret ptr %0
}

; Function Attrs: convergent
define private i64 @Defer_return_value_read_field(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  %return_value = alloca i64, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  %1 = getelementptr inbounds %struct.Defer_return_value_Probe, ptr %0, i32 0, i32 0
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return_value, ptr align 8 %1, i64 8, i1 false)
  %2 = load ptr, ptr %probe, align 8
  call void @Defer_return_value_clear(ptr noundef %2)
  %3 = load i64, ptr %return_value, align 8
  ret i64 %3
}

; Function Attrs: convergent
define private { i64, ptr } @Defer_return_value_read_struct(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  %return_value = alloca %struct.Defer_return_value_Probe, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return_value, ptr align 8 %0, i64 16, i1 false)
  %1 = load ptr, ptr %probe, align 8
  call void @Defer_return_value_clear(ptr noundef %1)
  %2 = load { i64, ptr }, ptr %return_value, align 8
  ret { i64, ptr } %2
}

; Function Attrs: convergent
define private ptr @Defer_return_value_read_pointer_field(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  %return_value = alloca ptr, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  %1 = getelementptr inbounds %struct.Defer_return_value_Probe, ptr %0, i32 0, i32 1
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return_value, ptr align 8 %1, i64 8, i1 false)
  %2 = load ptr, ptr %probe, align 8
  call void @Defer_return_value_clear(ptr noundef %2)
  %3 = load ptr, ptr %return_value, align 8
  ret ptr %3
}

; Function Attrs: convergent
define private ptr @Defer_return_value_read_pointer_value(ptr noundef %"arguments[0].probe") #0 {
entry:
  %probe = alloca ptr, align 8
  store ptr %"arguments[0].probe", ptr %probe, align 8
  %0 = load ptr, ptr %probe, align 8
  %1 = call ptr @Defer_return_value_find(ptr noundef %0)
  %2 = load ptr, ptr %probe, align 8
  call void @Defer_return_value_clear(ptr noundef %2)
  ret ptr %1
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Defer Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "defer_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Defer_expressions_do_defer(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  ret void
}

; Function Attrs: convergent
define private void @Defer_expressions_run(i1 noundef zeroext %"arguments[0].condition", i32 noundef %"arguments[1].value") #0 {
entry:
  %condition = alloca i8, align 1
  %value = alloca i32, align 4
  %v2 = alloca i32, align 4
  %v3 = alloca i32, align 4
  %v4 = alloca i32, align 4
  %v5 = alloca i32, align 4
  %v6 = alloca i32, align 4
  %v7 = alloca i32, align 4
  %index = alloca i32, align 4
  %v8 = alloca i32, align 4
  %v9 = alloca i32, align 4
  %v10 = alloca i32, align 4
  %i = alloca i32, align 4
  %j = alloca i32, align 4
  %0 = zext i1 %"arguments[0].condition" to i8
  store i8 %0, ptr %condition, align 1
  store i32 %"arguments[1].value", ptr %value, align 4
  %1 = load i8, ptr %condition, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %if_s0_then, label %if_s1_else

if_s0_then:                                       ; preds = %entry
  store i32 2, ptr %v2, align 4
  %3 = load i32, ptr %v2, align 4
  call void @Defer_expressions_do_defer(i32 noundef %3)
  call void @Defer_expressions_do_defer(i32 noundef 2)
  br label %if_s4_after

if_s1_else:                                       ; preds = %entry
  %4 = load i32, ptr %value, align 4
  %5 = icmp eq i32 %4, 0
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %if_s2_then, label %if_s3_else

if_s2_then:                                       ; preds = %if_s1_else
  store i32 3, ptr %v3, align 4
  %8 = load i32, ptr %v3, align 4
  call void @Defer_expressions_do_defer(i32 noundef %8)
  call void @Defer_expressions_do_defer(i32 noundef 3)
  br label %if_s4_after

if_s3_else:                                       ; preds = %if_s1_else
  store i32 4, ptr %v4, align 4
  %9 = load i32, ptr %v4, align 4
  call void @Defer_expressions_do_defer(i32 noundef %9)
  call void @Defer_expressions_do_defer(i32 noundef 4)
  br label %if_s4_after

if_s4_after:                                      ; preds = %if_s3_else, %if_s2_then, %if_s0_then
  %10 = load i8, ptr %condition, align 1
  %11 = trunc i8 %10 to i1
  br i1 %11, label %if_s0_then1, label %if_s1_after

if_s0_then1:                                      ; preds = %if_s4_after
  call void @Defer_expressions_do_defer(i32 noundef 1)
  call void @Defer_expressions_do_defer(i32 noundef 0)
  ret void

if_s1_after:                                      ; preds = %if_s4_after
  br label %while_loop_condition

while_loop_condition:                             ; preds = %while_loop_then, %if_s1_after
  %12 = load i8, ptr %condition, align 1
  %13 = trunc i8 %12 to i1
  br i1 %13, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  store i32 5, ptr %v5, align 4
  %14 = load i32, ptr %v5, align 4
  call void @Defer_expressions_do_defer(i32 noundef %14)
  call void @Defer_expressions_do_defer(i32 noundef 5)
  br label %while_loop_condition

while_loop_after:                                 ; preds = %while_loop_condition
  br label %while_loop_condition2

while_loop_condition2:                            ; preds = %while_loop_then3, %while_loop_after
  %15 = load i8, ptr %condition, align 1
  %16 = trunc i8 %15 to i1
  br i1 %16, label %while_loop_then3, label %while_loop_after4

while_loop_then3:                                 ; preds = %while_loop_condition2
  store i32 6, ptr %v6, align 4
  call void @Defer_expressions_do_defer(i32 noundef 6)
  br label %while_loop_condition2

while_loop_after4:                                ; preds = %while_loop_condition2
  br label %while_loop_condition5

while_loop_condition5:                            ; preds = %while_loop_after4
  %17 = load i8, ptr %condition, align 1
  %18 = trunc i8 %17 to i1
  br i1 %18, label %while_loop_then6, label %while_loop_after7

while_loop_then6:                                 ; preds = %while_loop_condition5
  store i32 7, ptr %v7, align 4
  call void @Defer_expressions_do_defer(i32 noundef 7)
  br label %while_loop_after7

while_loop_after7:                                ; preds = %while_loop_then6, %while_loop_condition5
  store i32 0, ptr %index, align 4
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %while_loop_after7
  %19 = load i32, ptr %index, align 4
  %20 = icmp slt i32 %19, 10
  %21 = zext i1 %20 to i8
  %22 = trunc i8 %21 to i1
  br i1 %22, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  store i32 8, ptr %v8, align 4
  %23 = load i32, ptr %v8, align 4
  call void @Defer_expressions_do_defer(i32 noundef %23)
  call void @Defer_expressions_do_defer(i32 noundef 8)
  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %24 = load i32, ptr %index, align 4
  %25 = add i32 %24, 1
  store i32 %25, ptr %index, align 4
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  %26 = load i32, ptr %value, align 4
  switch i32 %26, label %switch_after [
    i32 0, label %switch_case_i0_
  ]

switch_after:                                     ; preds = %switch_case_i0_, %for_loop_after
  store i32 10, ptr %v10, align 4
  %27 = load i32, ptr %v10, align 4
  call void @Defer_expressions_do_defer(i32 noundef %27)
  call void @Defer_expressions_do_defer(i32 noundef 10)
  store i32 0, ptr %i, align 4
  br label %for_loop_condition8

switch_case_i0_:                                  ; preds = %for_loop_after
  store i32 9, ptr %v9, align 4
  %28 = load i32, ptr %v9, align 4
  call void @Defer_expressions_do_defer(i32 noundef %28)
  call void @Defer_expressions_do_defer(i32 noundef 9)
  br label %switch_after

for_loop_condition8:                              ; preds = %for_loop_update_index10, %switch_after
  %29 = load i32, ptr %i, align 4
  %30 = icmp slt i32 %29, 10
  %31 = zext i1 %30 to i8
  %32 = trunc i8 %31 to i1
  br i1 %32, label %for_loop_then9, label %for_loop_after11

for_loop_then9:                                   ; preds = %for_loop_condition8
  %33 = load i32, ptr %i, align 4
  %34 = srem i32 %33, 2
  %35 = icmp eq i32 %34, 0
  %36 = zext i1 %35 to i8
  %37 = trunc i8 %36 to i1
  br i1 %37, label %if_s0_then12, label %if_s1_after13

for_loop_update_index10:                          ; preds = %if_s1_after13
  %38 = load i32, ptr %i, align 4
  %39 = add i32 %38, 1
  store i32 %39, ptr %i, align 4
  br label %for_loop_condition8

for_loop_after11:                                 ; preds = %if_s0_then18, %for_loop_condition8
  call void @Defer_expressions_do_defer(i32 noundef 1)
  call void @Defer_expressions_do_defer(i32 noundef 0)
  ret void

if_s0_then12:                                     ; preds = %for_loop_then9
  store i32 0, ptr %j, align 4
  br label %for_loop_condition14

if_s1_after13:                                    ; preds = %for_loop_after17, %for_loop_then9
  call void @Defer_expressions_do_defer(i32 noundef 11)
  br label %for_loop_update_index10

for_loop_condition14:                             ; preds = %for_loop_update_index16, %if_s0_then12
  %40 = load i32, ptr %j, align 4
  %41 = icmp slt i32 %40, 10
  %42 = zext i1 %41 to i8
  %43 = trunc i8 %42 to i1
  br i1 %43, label %for_loop_then15, label %for_loop_after17

for_loop_then15:                                  ; preds = %for_loop_condition14
  %44 = load i32, ptr %j, align 4
  %45 = srem i32 %44, 2
  %46 = icmp eq i32 %45, 0
  %47 = zext i1 %46 to i8
  %48 = trunc i8 %47 to i1
  br i1 %48, label %if_s0_then18, label %if_s1_after19

for_loop_update_index16:                          ; preds = %if_s1_after19
  %49 = load i32, ptr %j, align 4
  %50 = add i32 %49, 1
  store i32 %50, ptr %j, align 4
  br label %for_loop_condition14

for_loop_after17:                                 ; preds = %for_loop_condition14
  call void @Defer_expressions_do_defer(i32 noundef 12)
  br label %if_s1_after13

if_s0_then18:                                     ; preds = %for_loop_then15
  call void @Defer_expressions_do_defer(i32 noundef 12)
  call void @Defer_expressions_do_defer(i32 noundef 11)
  br label %for_loop_after11

if_s1_after19:                                    ; preds = %for_loop_then15
  br label %for_loop_update_index16
}

; Function Attrs: convergent
define private void @Defer_expressions_run_defer_blocks(i1 noundef zeroext %"arguments[0].condition") #0 {
entry:
  %condition = alloca i8, align 1
  %v22 = alloca i32, align 4
  %0 = zext i1 %"arguments[0].condition" to i8
  store i8 %0, ptr %condition, align 1
  store i32 22, ptr %v22, align 4
  %1 = load i8, ptr %condition, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  call void @Defer_expressions_do_defer(i32 noundef 23)
  call void @Defer_expressions_do_defer(i32 noundef 24)
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %entry
  br label %while_loop_condition

while_loop_condition:                             ; preds = %if_s1_after
  %3 = load i8, ptr %condition, align 1
  %4 = trunc i8 %3 to i1
  br i1 %4, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  call void @Defer_expressions_do_defer(i32 noundef 25)
  br label %while_loop_after

while_loop_after:                                 ; preds = %while_loop_then, %while_loop_condition
  %5 = load i32, ptr %v22, align 4
  call void @Defer_expressions_do_defer(i32 noundef %5)
  call void @Defer_expressions_do_defer(i32 noundef 20)
  call void @Defer_expressions_do_defer(i32 noundef 21)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Dereference and Access Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "dereference_and_access_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Dereference_and_access_My_struct = type { i32 }

; Function Attrs: convergent
define void @Dereference_and_access_run() #0 {
entry:
  %instance = alloca %struct.Dereference_and_access_My_struct, align 4
  %pointer = alloca ptr, align 8
  %a = alloca i32, align 4
  %0 = getelementptr inbounds %struct.Dereference_and_access_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  store ptr %instance, ptr %pointer, align 8
  %1 = load ptr, ptr %pointer, align 8
  %2 = getelementptr inbounds %struct.Dereference_and_access_My_struct, ptr %1, i32 0, i32 0
  %3 = load i32, ptr %2, align 4
  store i32 %3, ptr %a, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Defer Expressions with Debug Information", "[LLVM_IR]")
  {
    char const* const input_file = "defer_expressions_with_debug_information.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define private void @Defer_expressions_with_debug_information_do_defer(i32 noundef %"arguments[0].value") #0 !dbg !3 {{
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
    #dbg_declare(ptr %value, !8, !DIExpression(), !9)
  ret void, !dbg !10
}}

; Function Attrs: convergent
define private void @Defer_expressions_with_debug_information_run(i1 noundef zeroext %"arguments[0].condition", i32 noundef %"arguments[1].value") #0 !dbg !11 {{
entry:
  %condition = alloca i8, align 1
  %value = alloca i32, align 4
  %value_2 = alloca i32, align 4, !dbg !18
  %0 = zext i1 %"arguments[0].condition" to i8
  store i8 %0, ptr %condition, align 1
    #dbg_declare(ptr %condition, !16, !DIExpression(), !19)
  store i32 %"arguments[1].value", ptr %value, align 4
    #dbg_declare(ptr %value, !17, !DIExpression(), !20)
    #dbg_declare(ptr %value_2, !21, !DIExpression(), !18)
  store i32 0, ptr %value_2, align 4, !dbg !18
  call void @Defer_expressions_with_debug_information_do_defer(i32 noundef 1), !dbg !22
  call void @Defer_expressions_with_debug_information_do_defer(i32 noundef 0), !dbg !23
  ret void, !dbg !24
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "defer_expressions_with_debug_information.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "do_defer", linkageName: "Defer_expressions_with_debug_information_do_defer", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !7)
!4 = !DISubroutineType(types: !5)
!5 = !{{null, !6}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !{{!8}}
!8 = !DILocalVariable(name: "value", arg: 1, scope: !3, file: !2, line: 3, type: !6)
!9 = !DILocation(line: 3, column: 19, scope: !3)
!10 = !DILocation(line: 4, column: 1, scope: !3)
!11 = distinct !DISubprogram(name: "run", linkageName: "Defer_expressions_with_debug_information_run", scope: null, file: !2, line: 7, type: !12, scopeLine: 8, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !15)
!12 = !DISubroutineType(types: !13)
!13 = !{{null, !14, !6}}
!14 = !DIBasicType(name: "bool", size: 1, encoding: DW_ATE_boolean)
!15 = !{{!16, !17}}
!16 = !DILocalVariable(name: "condition", arg: 1, scope: !11, file: !2, line: 7, type: !14)
!17 = !DILocalVariable(name: "value", arg: 2, scope: !11, file: !2, line: 7, type: !6)
!18 = !DILocation(line: 10, column: 5, scope: !11)
!19 = !DILocation(line: 7, column: 14, scope: !11)
!20 = !DILocation(line: 7, column: 31, scope: !11)
!21 = !DILocalVariable(name: "value_2", scope: !11, file: !2, line: 10, type: !6)
!22 = !DILocation(line: 11, column: 11, scope: !11)
!23 = !DILocation(line: 9, column: 11, scope: !11)
!24 = !DILocation(line: 12, column: 5, scope: !11)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Dynamic Array", "[LLVM_IR]")
  {
    char const* const input_file = "dynamic_array.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"()";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Dynamic Array Usage", "[LLVM_IR]")
  {
    char const* const input_file = "dynamic_array_usage.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "dynamic_array", parse_and_get_file_path(g_test_source_files_path / "dynamic_array.iris") },
    };

    char const* const expected_llvm_ir = R"(
%struct.dynamic_array_Allocator = type { ptr, ptr }
%struct.dynamic_array__at__Dynamic_array__at__7430847874973399898 = type { ptr, i64, i64, %struct.dynamic_array_Allocator }

@iris_error_string = private unnamed_addr constant [136 x i8] c"In function 'dynamic_array_usage.dynamic_array__at__create__at__9435930352103716202' precondition 'allocator.allocate != null' failed!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [138 x i8] c"In function 'dynamic_array_usage.dynamic_array__at__create__at__9435930352103716202' precondition 'allocator.deallocate != null' failed!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [129 x i8] c"In function 'dynamic_array_usage.dynamic_array__at__push_back__at__1509216844805279606' precondition 'instance != null' failed!\0A\00"
@iris_error_string.3 = private unnamed_addr constant [162 x i8] c"dynamic_array_usage.iris:47:13: In function 'dynamic_array_usage.dynamic_array__at__push_back__at__1509216844805279606' assert 'Allocation did not fail' failed!\0A\00"
@iris_error_string.4 = private unnamed_addr constant [124 x i8] c"In function 'dynamic_array_usage.dynamic_array__at__get__at__16027583573935281112' precondition 'instance != null' failed!\0A\00"
@iris_error_string.5 = private unnamed_addr constant [132 x i8] c"In function 'dynamic_array_usage.dynamic_array__at__get__at__16027583573935281112' precondition 'index < instance->length' failed!\0A\00"

; Function Attrs: convergent
define private void @dynamic_array_usage_run() #0 {
entry:
  %allocator = alloca %struct.dynamic_array_Allocator, align 8
  %0 = alloca %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, align 8
  %instance = alloca %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, align 8
  %element = alloca i32, align 4
  %1 = getelementptr inbounds %struct.dynamic_array_Allocator, ptr %allocator, i32 0, i32 0
  store ptr null, ptr %1, align 8
  %2 = getelementptr inbounds %struct.dynamic_array_Allocator, ptr %allocator, i32 0, i32 1
  store ptr null, ptr %2, align 8
  %3 = getelementptr inbounds { ptr, ptr }, ptr %allocator, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %5 = getelementptr inbounds { ptr, ptr }, ptr %allocator, i32 0, i32 1
  %6 = load ptr, ptr %5, align 8
  call void @dynamic_array__at__create__at__9435930352103716202(ptr dead_on_unwind noalias writable sret(%struct.dynamic_array__at__Dynamic_array__at__7430847874973399898) align 8 %0, ptr %4, ptr %6)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %instance, ptr align 8 %0, i64 40, i1 false)
  call void @dynamic_array__at__push_back__at__1509216844805279606(ptr noundef %instance, i32 noundef 1)
  %7 = call i32 @dynamic_array__at__get__at__16027583573935281112(ptr noundef %instance, i64 noundef 0)
  store i32 %7, ptr %element, align 4
  ret void
}

; Function Attrs: convergent
define private void @dynamic_array__at__create__at__9435930352103716202(ptr dead_on_unwind noalias writable sret(%struct.dynamic_array__at__Dynamic_array__at__7430847874973399898) align 8 %return.instance, ptr %"arguments[0].allocator_0", ptr %"arguments[0].allocator_1") #0 {
entry:
  %allocator = alloca %struct.dynamic_array_Allocator, align 8
  %0 = alloca %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, align 8
  %1 = getelementptr inbounds { ptr, ptr }, ptr %allocator, i32 0, i32 0
  store ptr %"arguments[0].allocator_0", ptr %1, align 8
  %2 = getelementptr inbounds { ptr, ptr }, ptr %allocator, i32 0, i32 1
  store ptr %"arguments[0].allocator_1", ptr %2, align 8
  %3 = getelementptr inbounds %struct.dynamic_array_Allocator, ptr %allocator, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %5 = icmp ne ptr %4, null
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %8 = getelementptr inbounds %struct.dynamic_array_Allocator, ptr %allocator, i32 0, i32 1
  %9 = load ptr, ptr %8, align 8
  %10 = icmp ne ptr %9, null
  %11 = zext i1 %10 to i8
  %12 = trunc i8 %11 to i1
  br i1 %12, label %condition_success1, label %condition_fail2

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %13 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %14 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success1:                               ; preds = %condition_success
  %15 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %0, i32 0, i32 0
  store ptr null, ptr %15, align 8
  %16 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %0, i32 0, i32 1
  store i64 0, ptr %16, align 8
  %17 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %0, i32 0, i32 2
  store i64 0, ptr %17, align 8
  %18 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %0, i32 0, i32 3
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %18, ptr align 8 %allocator, i64 16, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return.instance, ptr align 8 %0, i64 40, i1 false)
  ret void

condition_fail2:                                  ; preds = %condition_success
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %19 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer3)
  %20 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define private void @dynamic_array__at__push_back__at__1509216844805279606(ptr noundef %"arguments[0].instance", i32 noundef %"arguments[1].element") #0 {
entry:
  %instance = alloca ptr, align 8
  %element = alloca i32, align 4
  %new_capacity = alloca i64, align 8
  %allocation_size_in_bytes = alloca i64, align 8
  %allocation = alloca ptr, align 8
  %index = alloca i64, align 8
  store ptr %"arguments[0].instance", ptr %instance, align 8
  store i32 %"arguments[1].element", ptr %element, align 4
  %0 = load ptr, ptr %instance, align 8
  %1 = icmp ne ptr %0, null
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %4 = load ptr, ptr %instance, align 8
  %5 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %4, i32 0, i32 1
  %6 = load i64, ptr %5, align 8
  %7 = load ptr, ptr %instance, align 8
  %8 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %7, i32 0, i32 2
  %9 = load i64, ptr %8, align 8
  %10 = icmp eq i64 %6, %9
  %11 = zext i1 %10 to i8
  %12 = trunc i8 %11 to i1
  br i1 %12, label %if_s0_then, label %if_s1_after

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %13 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer)
  %14 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

if_s0_then:                                       ; preds = %condition_success
  %15 = load ptr, ptr %instance, align 8
  %16 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %15, i32 0, i32 2
  %17 = load i64, ptr %16, align 8
  %18 = add i64 %17, 1
  %19 = mul i64 2, %18
  store i64 %19, ptr %new_capacity, align 8
  %20 = load i64, ptr %new_capacity, align 8
  %21 = mul i64 %20, 4
  store i64 %21, ptr %allocation_size_in_bytes, align 8
  %22 = load ptr, ptr %instance, align 8
  %23 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %22, i32 0, i32 3
  %24 = getelementptr inbounds %struct.dynamic_array_Allocator, ptr %23, i32 0, i32 0
  %25 = load ptr, ptr %24, align 8
  %26 = load i64, ptr %allocation_size_in_bytes, align 8
  %27 = call ptr %25(i64 noundef %26, i64 noundef 4)
  store ptr %27, ptr %allocation, align 8
  %28 = load ptr, ptr %allocation, align 8
  %29 = icmp ne ptr %28, null
  %30 = zext i1 %29 to i8
  %31 = trunc i8 %30 to i1
  br i1 %31, label %condition_success1, label %condition_fail2

if_s1_after:                                      ; preds = %condition_success1, %condition_success
  %32 = load ptr, ptr %instance, align 8
  %33 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %32, i32 0, i32 1
  %34 = load i64, ptr %33, align 8
  store i64 %34, ptr %index, align 8
  %35 = load i64, ptr %index, align 8
  %36 = load ptr, ptr %instance, align 8
  %37 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %36, i32 0, i32 0
  %38 = load ptr, ptr %37, align 8
  %array_element_pointer = getelementptr i32, ptr %38, i64 %35
  %39 = load i32, ptr %element, align 4
  store i32 %39, ptr %array_element_pointer, align 4
  %40 = load ptr, ptr %instance, align 8
  %41 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %40, i32 0, i32 1
  %42 = load ptr, ptr %instance, align 8
  %43 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %42, i32 0, i32 1
  %44 = load i64, ptr %43, align 8
  %45 = add i64 %44, 1
  store i64 %45, ptr %41, align 8
  ret void

condition_success1:                               ; preds = %if_s0_then
  %46 = load ptr, ptr %instance, align 8
  %47 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %46, i32 0, i32 0
  %48 = load ptr, ptr %allocation, align 8
  store ptr %48, ptr %47, align 8
  %49 = load ptr, ptr %instance, align 8
  %50 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %49, i32 0, i32 2
  %51 = load i64, ptr %new_capacity, align 8
  store i64 %51, ptr %50, align 8
  br label %if_s1_after

condition_fail2:                                  ; preds = %if_s0_then
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %52 = call i32 @fputs(ptr @iris_error_string.3, ptr %stderr_pointer3)
  %53 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define private i32 @dynamic_array__at__get__at__16027583573935281112(ptr noundef %"arguments[0].instance", i64 noundef %"arguments[1].index") #0 {
entry:
  %instance = alloca ptr, align 8
  %index = alloca i64, align 8
  store ptr %"arguments[0].instance", ptr %instance, align 8
  store i64 %"arguments[1].index", ptr %index, align 8
  %0 = load ptr, ptr %instance, align 8
  %1 = icmp ne ptr %0, null
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %4 = load i64, ptr %index, align 8
  %5 = load ptr, ptr %instance, align 8
  %6 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %5, i32 0, i32 1
  %7 = load i64, ptr %6, align 8
  %8 = icmp ult i64 %4, %7
  %9 = zext i1 %8 to i8
  %10 = trunc i8 %9 to i1
  br i1 %10, label %condition_success1, label %condition_fail2

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %11 = call i32 @fputs(ptr @iris_error_string.4, ptr %stderr_pointer)
  %12 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success1:                               ; preds = %condition_success
  %13 = load i64, ptr %index, align 8
  %14 = load ptr, ptr %instance, align 8
  %15 = getelementptr inbounds %struct.dynamic_array__at__Dynamic_array__at__7430847874973399898, ptr %14, i32 0, i32 0
  %16 = load ptr, ptr %15, align 8
  %array_element_pointer = getelementptr i32, ptr %16, i64 %13
  %17 = load i32, ptr %array_element_pointer, align 4
  ret i32 %17

condition_fail2:                                  ; preds = %condition_success
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %18 = call i32 @fputs(ptr @iris_error_string.5, ptr %stderr_pointer3)
  %19 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Empty Return Expression", "[LLVM_IR]")
  {
    char const* const input_file = "empty_return_expression.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Empty_return_expression_run() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile skips statements after a block that returns", "[LLVM_IR]")
  {
    char const* const input_file = "unreachable_after_return.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i32 @Unreachable_after_return_run(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  ret i32 %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile does not return twice from a void function whose block returns", "[LLVM_IR]")
  {
    char const* const input_file = "void_return_in_block.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Void_return_in_block_run() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile For Loop Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "for_loop_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [3 x i8] c"%d\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @For_loop_expressions_run_for_loops() #0 {
entry:
  %index = alloca i32, align 4
  %index1 = alloca i32, align 4
  %index6 = alloca i32, align 4
  %index11 = alloca i32, align 4
  store i32 0, ptr %index, align 4
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %entry
  %0 = load i32, ptr %index, align 4
  %1 = icmp slt i32 %0, 3
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  %4 = load i32, ptr %index, align 4
  call void @For_loop_expressions_print_integer(i32 noundef %4)
  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %5 = load i32, ptr %index, align 4
  %6 = add i32 %5, 1
  store i32 %6, ptr %index, align 4
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  store i32 0, ptr %index1, align 4
  br label %for_loop_condition2

for_loop_condition2:                              ; preds = %for_loop_update_index4, %for_loop_after
  %7 = load i32, ptr %index1, align 4
  %8 = icmp slt i32 %7, 4
  %9 = zext i1 %8 to i8
  %10 = trunc i8 %9 to i1
  br i1 %10, label %for_loop_then3, label %for_loop_after5

for_loop_then3:                                   ; preds = %for_loop_condition2
  %11 = load i32, ptr %index1, align 4
  call void @For_loop_expressions_print_integer(i32 noundef %11)
  br label %for_loop_update_index4

for_loop_update_index4:                           ; preds = %for_loop_then3
  %12 = load i32, ptr %index1, align 4
  %13 = add i32 %12, 1
  store i32 %13, ptr %index1, align 4
  br label %for_loop_condition2

for_loop_after5:                                  ; preds = %for_loop_condition2
  store i32 4, ptr %index6, align 4
  br label %for_loop_condition7

for_loop_condition7:                              ; preds = %for_loop_update_index9, %for_loop_after5
  %14 = load i32, ptr %index6, align 4
  %15 = icmp sgt i32 %14, 0
  %16 = zext i1 %15 to i8
  %17 = trunc i8 %16 to i1
  br i1 %17, label %for_loop_then8, label %for_loop_after10

for_loop_then8:                                   ; preds = %for_loop_condition7
  %18 = load i32, ptr %index6, align 4
  call void @For_loop_expressions_print_integer(i32 noundef %18)
  br label %for_loop_update_index9

for_loop_update_index9:                           ; preds = %for_loop_then8
  %19 = load i32, ptr %index6, align 4
  %20 = add i32 %19, -1
  store i32 %20, ptr %index6, align 4
  br label %for_loop_condition7

for_loop_after10:                                 ; preds = %for_loop_condition7
  store i32 4, ptr %index11, align 4
  br label %for_loop_condition12

for_loop_condition12:                             ; preds = %for_loop_update_index14, %for_loop_after10
  %21 = load i32, ptr %index11, align 4
  %22 = icmp sgt i32 %21, 0
  %23 = zext i1 %22 to i8
  %24 = trunc i8 %23 to i1
  br i1 %24, label %for_loop_then13, label %for_loop_after15

for_loop_then13:                                  ; preds = %for_loop_condition12
  %25 = load i32, ptr %index11, align 4
  call void @For_loop_expressions_print_integer(i32 noundef %25)
  br label %for_loop_update_index14

for_loop_update_index14:                          ; preds = %for_loop_then13
  %26 = load i32, ptr %index11, align 4
  %27 = add i32 %26, -1
  store i32 %27, ptr %index11, align 4
  br label %for_loop_condition12

for_loop_after15:                                 ; preds = %for_loop_condition12
  ret void
}

; Function Attrs: convergent
define private void @For_loop_expressions_print_integer(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = call i32 (ptr, ...) @printf(ptr noundef @global_0, i32 noundef %0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Function Pointers", "[LLVM_IR]")
  {
    char const* const input_file = "function_pointers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Function_pointers_My_struct = type { ptr, ptr }

; Function Attrs: convergent
define void @Function_pointers_run() #0 {
entry:
  %a = alloca ptr, align 8
  %r0 = alloca i32, align 4
  %b = alloca %struct.Function_pointers_My_struct, align 8
  %r1 = alloca i32, align 4
  store ptr @Function_pointers_add, ptr %a, align 8
  %0 = load ptr, ptr %a, align 8
  %1 = call i32 %0(i32 noundef 1, i32 noundef 2)
  store i32 %1, ptr %r0, align 4
  %2 = getelementptr inbounds %struct.Function_pointers_My_struct, ptr %b, i32 0, i32 0
  store ptr @Function_pointers_add, ptr %2, align 8
  %3 = getelementptr inbounds %struct.Function_pointers_My_struct, ptr %b, i32 0, i32 1
  store ptr null, ptr %3, align 8
  %4 = getelementptr inbounds %struct.Function_pointers_My_struct, ptr %b, i32 0, i32 0
  %5 = load ptr, ptr %4, align 8
  %6 = call i32 %5(i32 noundef 3, i32 noundef 4)
  store i32 %6, ptr %r1, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Function_pointers_add(i32 noundef %"arguments[0].lhs", i32 noundef %"arguments[1].rhs") #0 {
entry:
  %lhs = alloca i32, align 4
  %rhs = alloca i32, align 4
  store i32 %"arguments[0].lhs", ptr %lhs, align 4
  store i32 %"arguments[1].rhs", ptr %rhs, align 4
  %0 = load i32, ptr %lhs, align 4
  %1 = load i32, ptr %rhs, align 4
  %2 = add i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Function Pointers through Alias", "[LLVM_IR]")
  {
    char const* const input_file = "function_pointer_through_alias.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Function_pointer_through_alias_run() #0 {
entry:
  %system = alloca ptr, align 8
  store ptr @Function_pointer_through_alias_foo, ptr %system, align 8
  %0 = load ptr, ptr %system, align 8
  call void %0()
  ret void
}

; Function Attrs: convergent
define private void @Function_pointer_through_alias_foo() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Function Pointers through Globals", "[LLVM_IR]")
  {
    char const* const input_file = "function_pointer_through_global.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.function_pointer_through_global__at__Holder__at__14305604589136276772 = type { ptr }

@function_pointer_through_global_identity_hash_u64 = constant ptr @function_pointer_through_global__at__identity_hash__at__10897834896415719597
@function_pointer_through_global_make_holder_u64 = constant ptr @function_pointer_through_global__at__make_holder__at__9296601953994732259

; Function Attrs: convergent
define private i64 @function_pointer_through_global__at__identity_hash__at__10897834896415719597(ptr noundef %"arguments[0].key") #0 {
entry:
  %key = alloca ptr, align 8
  store ptr %"arguments[0].key", ptr %key, align 8
  ret i64 0
}

; Function Attrs: convergent
define private ptr @function_pointer_through_global__at__make_holder__at__9296601953994732259(ptr noundef %"arguments[0].hash_fn") #0 {
entry:
  %hash_fn = alloca ptr, align 8
  %0 = alloca %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, align 8
  store ptr %"arguments[0].hash_fn", ptr %hash_fn, align 8
  %1 = load ptr, ptr %hash_fn, align 8
  %2 = getelementptr inbounds %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, ptr %0, i32 0, i32 0
  store ptr %1, ptr %2, align 8
  %3 = getelementptr inbounds %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, ptr %0, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  ret ptr %4
}

; Function Attrs: convergent
define private void @function_pointer_through_global_test_function_pointer_global_passthrough_abi() #0 {
entry:
  %0 = alloca %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, align 8
  %holder = alloca %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, align 8
  %x = alloca i64, align 8
  %f = alloca ptr, align 8
  %result = alloca i64, align 8
  %1 = load ptr, ptr @function_pointer_through_global_make_holder_u64, align 8
  %2 = load ptr, ptr @function_pointer_through_global_identity_hash_u64, align 8
  %3 = call ptr %1(ptr noundef %2)
  %4 = getelementptr inbounds %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, ptr %0, i32 0, i32 0
  store ptr %3, ptr %4, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %holder, ptr align 8 %0, i64 8, i1 false)
  store i64 1, ptr %x, align 8
  %5 = getelementptr inbounds %struct.function_pointer_through_global__at__Holder__at__14305604589136276772, ptr %holder, i32 0, i32 0
  %6 = load ptr, ptr %5, align 8
  store ptr %6, ptr %f, align 8
  %7 = load ptr, ptr %f, align 8
  %8 = call i64 %7(ptr noundef %x)
  store i64 %8, ptr %result, align 8
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // Char literals use the string literal escapes, including \0 and \".
  TEST_CASE("Compile Char Escapes", "[LLVM_IR]")
  {
    char const* const input_file = "char_escapes.iris";

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i8 @Char_escapes_null_character() #0 {
entry:
  ret i8 0
}

; Function Attrs: convergent
define i8 @Char_escapes_double_quote() #0 {
entry:
  ret i8 34
}

; Function Attrs: convergent
define i8 @Char_escapes_newline() #0 {
entry:
  ret i8 10
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, {}, expected_llvm_ir);
  }

  TEST_CASE("Compile hello world!", "[LLVM_IR]")
  {
    char const* const input_file = "hello_world.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [13 x i8] c"Hello world!\00"

; Function Attrs: convergent
declare i32 @puts(ptr noundef) #0

; Function Attrs: convergent
define i32 @hello_world_main() #0 {
entry:
  %0 = call i32 @puts(ptr noundef @global_0)
  ret i32 0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile If Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "if_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [4 x i8] c"%s\0A\00"
@global_1 = internal constant [5 x i8] c"zero\00"
@global_2 = internal constant [9 x i8] c"negative\00"
@global_3 = internal constant [13 x i8] c"non-negative\00"
@global_4 = internal constant [9 x i8] c"negative\00"
@global_5 = internal constant [9 x i8] c"positive\00"
@global_6 = internal constant [9 x i8] c"negative\00"
@global_7 = internal constant [9 x i8] c"positive\00"
@global_8 = internal constant [5 x i8] c"zero\00"
@global_9 = internal constant [5 x i8] c"true\00"
@global_10 = internal constant [6 x i8] c"false\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @If_expressions_run_ifs(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  %c_boolean = alloca i8, align 1
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = icmp eq i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  call void @If_expressions_print_message(ptr noundef @global_1)
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %entry
  %4 = load i32, ptr %value, align 4
  %5 = icmp slt i32 %4, 0
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %if_s0_then1, label %if_s1_else

if_s0_then1:                                      ; preds = %if_s1_after
  call void @If_expressions_print_message(ptr noundef @global_2)
  br label %if_s2_after

if_s1_else:                                       ; preds = %if_s1_after
  call void @If_expressions_print_message(ptr noundef @global_3)
  br label %if_s2_after

if_s2_after:                                      ; preds = %if_s1_else, %if_s0_then1
  %8 = load i32, ptr %value, align 4
  %9 = icmp slt i32 %8, 0
  %10 = zext i1 %9 to i8
  %11 = trunc i8 %10 to i1
  br i1 %11, label %if_s0_then2, label %if_s1_else3

if_s0_then2:                                      ; preds = %if_s2_after
  call void @If_expressions_print_message(ptr noundef @global_4)
  br label %if_s3_after

if_s1_else3:                                      ; preds = %if_s2_after
  %12 = load i32, ptr %value, align 4
  %13 = icmp sgt i32 %12, 0
  %14 = zext i1 %13 to i8
  %15 = trunc i8 %14 to i1
  br i1 %15, label %if_s2_then, label %if_s3_after

if_s2_then:                                       ; preds = %if_s1_else3
  call void @If_expressions_print_message(ptr noundef @global_5)
  br label %if_s3_after

if_s3_after:                                      ; preds = %if_s2_then, %if_s1_else3, %if_s0_then2
  %16 = load i32, ptr %value, align 4
  %17 = icmp slt i32 %16, 0
  %18 = zext i1 %17 to i8
  %19 = trunc i8 %18 to i1
  br i1 %19, label %if_s0_then4, label %if_s1_else5

if_s0_then4:                                      ; preds = %if_s3_after
  call void @If_expressions_print_message(ptr noundef @global_6)
  br label %if_s4_after

if_s1_else5:                                      ; preds = %if_s3_after
  %20 = load i32, ptr %value, align 4
  %21 = icmp sgt i32 %20, 0
  %22 = zext i1 %21 to i8
  %23 = trunc i8 %22 to i1
  br i1 %23, label %if_s2_then6, label %if_s3_else

if_s2_then6:                                      ; preds = %if_s1_else5
  call void @If_expressions_print_message(ptr noundef @global_7)
  br label %if_s4_after

if_s3_else:                                       ; preds = %if_s1_else5
  call void @If_expressions_print_message(ptr noundef @global_8)
  br label %if_s4_after

if_s4_after:                                      ; preds = %if_s3_else, %if_s2_then6, %if_s0_then4
  store i8 1, ptr %c_boolean, align 1
  %24 = load i8, ptr %c_boolean, align 1
  %25 = trunc i8 %24 to i1
  br i1 %25, label %if_s0_then7, label %if_s1_after8

if_s0_then7:                                      ; preds = %if_s4_after
  call void @If_expressions_print_message(ptr noundef @global_9)
  br label %if_s1_after8

if_s1_after8:                                     ; preds = %if_s0_then7, %if_s4_after
  %26 = load i8, ptr %c_boolean, align 1
  %27 = icmp eq i8 %26, 0
  %28 = zext i1 %27 to i8
  %29 = trunc i8 %28 to i1
  br i1 %29, label %if_s0_then9, label %if_s1_after10

if_s0_then9:                                      ; preds = %if_s1_after8
  call void @If_expressions_print_message(ptr noundef @global_10)
  br label %if_s1_after10

if_s1_after10:                                    ; preds = %if_s0_then9, %if_s1_after8
  ret void
}

; Function Attrs: convergent
define private void @If_expressions_print_message(ptr noundef %"arguments[0].message") #0 {
entry:
  %message = alloca ptr, align 8
  store ptr %"arguments[0].message", ptr %message, align 8
  %0 = load ptr, ptr %message, align 8
  %1 = call i32 (ptr, ...) @printf(ptr noundef @global_0, ptr noundef %0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile If Expressions 2", "[LLVM_IR]")
  {
    char const* const input_file = "if_expressions_2.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.If_expressions_2_Container = type { %struct.iris_builtin_Generic_array_slice }
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

@iris_error_string = private unnamed_addr constant [96 x i8] c"if_expressions_2.iris:12:16: Out-of-bounds array slice access in 'If_expressions_2.get_value'!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [96 x i8] c"if_expressions_2.iris:16:16: Out-of-bounds array slice access in 'If_expressions_2.get_value'!\0A\00"

; Function Attrs: convergent
define private i64 @If_expressions_2_get_value(i64 noundef %"arguments[0].id", ptr noundef %"arguments[1].container") #0 {
entry:
  %id = alloca i64, align 8
  %container = alloca ptr, align 8
  store i64 %"arguments[0].id", ptr %id, align 8
  store ptr %"arguments[1].container", ptr %container, align 8
  %0 = load i64, ptr %id, align 8
  %1 = icmp eq i64 %0, 1
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %if_s0_then, label %if_s1_else

if_s0_then:                                       ; preds = %entry
  %4 = load ptr, ptr %container, align 8
  %5 = getelementptr inbounds %struct.If_expressions_2_Container, ptr %4, i32 0, i32 0
  %6 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %5, i32 0, i32 1
  %7 = load i64, ptr %6, align 8
  %bounds_check_in_bounds = icmp ult i64 0, %7
  br i1 %bounds_check_in_bounds, label %bounds_check_pass, label %bounds_check_fail

if_s1_else:                                       ; preds = %entry
  %8 = load ptr, ptr %container, align 8
  %9 = getelementptr inbounds %struct.If_expressions_2_Container, ptr %8, i32 0, i32 0
  %10 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %9, i32 0, i32 1
  %11 = load i64, ptr %10, align 8
  %bounds_check_in_bounds1 = icmp ult i64 1, %11
  br i1 %bounds_check_in_bounds1, label %bounds_check_pass2, label %bounds_check_fail3

bounds_check_pass:                                ; preds = %if_s0_then
  %12 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %5, i32 0, i32 0
  %13 = load ptr, ptr %12, align 8
  %array_slice_element_pointer = getelementptr i64, ptr %13, i64 0
  %14 = load i64, ptr %array_slice_element_pointer, align 8
  ret i64 %14

bounds_check_fail:                                ; preds = %if_s0_then
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %15 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %16 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

bounds_check_pass2:                               ; preds = %if_s1_else
  %17 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %9, i32 0, i32 0
  %18 = load ptr, ptr %17, align 8
  %array_slice_element_pointer5 = getelementptr i64, ptr %18, i64 1
  %19 = load i64, ptr %array_slice_element_pointer5, align 8
  ret i64 %19

bounds_check_fail3:                               ; preds = %if_s1_else
  %stderr_pointer4 = load ptr, ptr @stderr, align 8
  %20 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer4)
  %21 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .enable_bounds_checks = true });
  }

  TEST_CASE("Compile If Return Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "if_return_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i32 @If_return_expressions_run(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = icmp eq i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %if_s0_then, label %if_s1_else

if_s0_then:                                       ; preds = %entry
  ret i32 1

if_s1_else:                                       ; preds = %entry
  ret i32 2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Input Output Macros", "[LLVM_IR]")
  {
    char const* const input_file = "input_output_macros.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [4 x i8] c"%s\0A\00"
@global_1 = internal constant [13 x i8] c"Hello world!\00"
@global_2 = internal constant [4 x i8] c"%s\0A\00"
@global_3 = internal constant [13 x i8] c"Hello error!\00"

; Function Attrs: convergent
declare i32 @fprintf(ptr noundef, ptr noundef, ...) #0

; Function Attrs: convergent
define private void @Input_output_macros_run() #0 {
entry:
  %0 = call ptr @__acrt_iob_func(i32 noundef 1)
  %1 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef @global_0, ptr noundef @global_1)
  %2 = call ptr @__acrt_iob_func(i32 noundef 2)
  %3 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %2, ptr noundef @global_2, ptr noundef @global_3)
  ret void
}

; Function Attrs: convergent
declare ptr @__acrt_iob_func(i32 noundef) #0

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Implicit Arguments", "[LLVM_IR]")
  {
    char const* const input_file = "implicit_arguments.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Implicit_arguments_My_struct = type { i32, i32 }

; Function Attrs: convergent
define i32 @Implicit_arguments_get_v0(ptr noundef %"arguments[0].instance") #0 {
entry:
  %instance = alloca ptr, align 8
  store ptr %"arguments[0].instance", ptr %instance, align 8
  %0 = load ptr, ptr %instance, align 8
  %1 = getelementptr inbounds %struct.Implicit_arguments_My_struct, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 4
  ret i32 %2
}

; Function Attrs: convergent
define private void @Implicit_arguments_run() #0 {
entry:
  %instance = alloca %struct.Implicit_arguments_My_struct, align 4
  %a = alloca i32, align 4
  %instance_pointer = alloca ptr, align 8
  %b = alloca i32, align 4
  %0 = getelementptr inbounds %struct.Implicit_arguments_My_struct, ptr %instance, i32 0, i32 0
  store i32 1, ptr %0, align 4
  %1 = getelementptr inbounds %struct.Implicit_arguments_My_struct, ptr %instance, i32 0, i32 1
  store i32 2, ptr %1, align 4
  %2 = call i32 @Implicit_arguments_get_v0(ptr noundef %instance)
  store i32 %2, ptr %a, align 4
  store ptr %instance, ptr %instance_pointer, align 8
  %3 = load ptr, ptr %instance_pointer, align 8
  %4 = call i32 @Implicit_arguments_get_v0(ptr noundef %3)
  store i32 %4, ptr %b, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Implicit Arguments External", "[LLVM_IR]")
  {
    char const* const input_file = "implicit_arguments_external.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Implicit_arguments", parse_and_get_file_path(g_test_source_files_path / "implicit_arguments.iris") },
    };

    char const* const expected_llvm_ir = R"(
%struct.Implicit_arguments_My_struct = type { i32, i32 }

; Function Attrs: convergent
declare i32 @Implicit_arguments_get_v0(ptr noundef) #0

; Function Attrs: convergent
define private void @Implicit_arguments_external_run() #0 {
entry:
  %instance = alloca %struct.Implicit_arguments_My_struct, align 4
  %a = alloca i32, align 4
  %instance_pointer = alloca ptr, align 8
  %b = alloca i32, align 4
  %0 = getelementptr inbounds %struct.Implicit_arguments_My_struct, ptr %instance, i32 0, i32 0
  store i32 1, ptr %0, align 4
  %1 = getelementptr inbounds %struct.Implicit_arguments_My_struct, ptr %instance, i32 0, i32 1
  store i32 2, ptr %1, align 4
  %2 = call i32 @Implicit_arguments_get_v0(ptr noundef %instance)
  store i32 %2, ptr %a, align 4
  store ptr %instance, ptr %instance_pointer, align 8
  %3 = load ptr, ptr %instance_pointer, align 8
  %4 = call i32 @Implicit_arguments_get_v0(ptr noundef %3)
  store i32 %4, ptr %b, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Instantiate Struct with Enum from Module", "[LLVM_IR]")
  {
    char const* const input_file = "instantiate_struct_with_enum_from_module.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Instantiate_struct_with_enum", parse_and_get_file_path(g_test_source_files_path / "instantiate_struct_with_enum.iris") },
    };

    char const* const expected_llvm_ir = R"(
%struct.Instantiate_struct_with_enum_My_struct = type { i32 }

; Function Attrs: convergent
define private void @Instantiate_struct_with_enum_from_module_run() #0 {
entry:
  %instance = alloca %struct.Instantiate_struct_with_enum_My_struct, align 4
  %0 = getelementptr inbounds %struct.Instantiate_struct_with_enum_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

   TEST_CASE("Compile Instantiate Uninitialized", "[LLVM_IR]")
  {
    char const* const input_file = "instantiate_uninitialized.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Instantiate_uninitialized_My_struct = type { i32, i32 }

; Function Attrs: convergent
define private void @Instantiate_uninitialized_run() #0 {
entry:
  %instance = alloca %struct.Instantiate_uninitialized_My_struct, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Instantiate Zero Initialized", "[LLVM_IR]")
  {
    char const* const input_file = "instantiate_zero_initialized.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Instantiate_zero_initialized_My_struct = type { i32, i32 }

; Function Attrs: convergent
define private void @Instantiate_zero_initialized_run() #0 {
entry:
  %instance = alloca %struct.Instantiate_zero_initialized_My_struct, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %instance, i8 0, i64 8, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Primitive Instantiate", "[LLVM_IR]")
  {
    char const* const input_file = "primitive_instantiate.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Primitive_instantiate_run() #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca float, align 4
  %c = alloca i8, align 1
  %d = alloca ptr, align 8
  %e = alloca i32, align 4
  %f = alloca [4 x i32], align 4
  store i32 0, ptr %a, align 4
  store float 0.000000e+00, ptr %b, align 4
  store i8 0, ptr %c, align 1
  store ptr null, ptr %d, align 8
  store i32 0, ptr %e, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %f, i8 0, i64 16, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Load Pointers", "[LLVM_IR]")
  {
    char const* const input_file = "load_pointers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Load_pointers_My_struct = type { ptr }

; Function Attrs: convergent
define private void @Load_pointers_run(ptr noundef %"arguments[0].instance") #0 {
entry:
  %instance = alloca ptr, align 8
  %p0 = alloca ptr, align 8
  %v0 = alloca %struct.Load_pointers_My_struct, align 8
  %n = alloca ptr, align 8
  store ptr %"arguments[0].instance", ptr %instance, align 8
  %0 = load ptr, ptr %instance, align 8
  %1 = getelementptr inbounds %struct.Load_pointers_My_struct, ptr %0, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  %3 = icmp ne ptr %2, null
  %4 = zext i1 %3 to i8
  %5 = trunc i8 %4 to i1
  br i1 %5, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %entry
  %6 = load ptr, ptr %instance, align 8
  %array_element_pointer = getelementptr %struct.Load_pointers_My_struct, ptr %6, i32 0
  store ptr %array_element_pointer, ptr %p0, align 8
  %7 = load ptr, ptr %instance, align 8
  %array_element_pointer1 = getelementptr %struct.Load_pointers_My_struct, ptr %7, i32 0
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %v0, ptr align 8 %array_element_pointer1, i64 8, i1 false)
  store ptr null, ptr %n, align 8
  %8 = load ptr, ptr %p0, align 8
  %9 = load ptr, ptr %n, align 8
  %10 = icmp eq ptr %8, %9
  %11 = zext i1 %10 to i8
  %12 = trunc i8 %11 to i1
  br i1 %12, label %if_s0_then2, label %if_s1_after3

if_s0_then2:                                      ; preds = %if_s1_after
  br label %if_s1_after3

if_s1_after3:                                     ; preds = %if_s0_then2, %if_s1_after
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Merge Functions", "[LLVM_IR]")
  {
    char const* const input_file = "merge_functions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Merge_functions_run(ptr noundef %"arguments[0].external_pointer") #0 {
entry:
  %external_pointer = alloca ptr, align 8
  %p0 = alloca ptr, align 8
  %p1 = alloca ptr, align 8
  store ptr %"arguments[0].external_pointer", ptr %external_pointer, align 8
  %0 = load ptr, ptr %external_pointer, align 8
  %1 = call ptr @Merge_functions__at__cast__at__15354926537351983944(ptr noundef %0)
  store ptr %1, ptr %p0, align 8
  %2 = load ptr, ptr %external_pointer, align 8
  %3 = call ptr @Merge_functions__at__cast__at__15354926537351983944(ptr noundef %2)
  store ptr %3, ptr %p1, align 8
  ret void
}

; Function Attrs: convergent
define private ptr @Merge_functions__at__cast__at__15354926537351983944(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = load ptr, ptr %value, align 8
  ret ptr %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Module with Dots", "[LLVM_IR]")
  {
    char const* const input_file = "module_with_dots.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @name_with_dots_function_name(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  call void @name_with_dots_other_function_name()
  ret void
}

; Function Attrs: convergent
define void @name_with_dots_other_function_name() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }


  TEST_CASE("Compile Multiple Modules", "[LLVM_IR]")
  {
    char const* const input_file = "multiple_modules_a.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "MB", parse_and_get_file_path(g_test_source_files_path / "multiple_modules_b.iris") },
      { "MC", parse_and_get_file_path(g_test_source_files_path / "multiple_modules_c.iris") },
    };

    char const* const expected_llvm_ir = R"(
%struct.MC_Struct_c = type { %struct.MC_Private_struct_c }
%struct.MC_Private_struct_c = type { i32 }
%struct.MA_Struct_a = type { %struct.MB_Struct_b }
%struct.MB_Struct_b = type { %struct.MC_Struct_c }
%struct.MA_Private_struct_a = type { %struct.MB_Private_struct_b }
%struct.MB_Private_struct_b = type { %struct.MC_Private_struct_c }

; Function Attrs: convergent
define void @MA_run(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", i32 noundef %"arguments[2].c", i32 noundef %"arguments[3].d") #0 {
entry:
  %0 = alloca %struct.MC_Struct_c, align 4
  %1 = alloca %struct.MC_Private_struct_c, align 4
  %2 = alloca %struct.MA_Struct_a, align 4
  %3 = alloca %struct.MA_Private_struct_a, align 4
  %4 = getelementptr inbounds %struct.MC_Struct_c, ptr %0, i32 0, i32 0
  store i32 %"arguments[0].a", ptr %4, align 4
  %5 = getelementptr inbounds %struct.MC_Private_struct_c, ptr %1, i32 0, i32 0
  store i32 %"arguments[1].b", ptr %5, align 4
  %6 = getelementptr inbounds %struct.MA_Struct_a, ptr %2, i32 0, i32 0
  store i32 %"arguments[2].c", ptr %6, align 4
  %7 = getelementptr inbounds %struct.MA_Private_struct_a, ptr %3, i32 0, i32 0
  store i32 %"arguments[3].d", ptr %7, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Null Pointers", "[LLVM_IR]")
  {
    char const* const input_file = "null_pointers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    std::string const expected_llvm_ir = std::format(R"(
; Function Attrs: convergent
define i32 @Null_pointers_pointers(ptr noundef %"arguments[0].parameter") #0 !dbg !3 {{
entry:
  %parameter = alloca ptr, align 8
  %x = alloca ptr, align 8, !dbg !10
  store ptr %"arguments[0].parameter", ptr %parameter, align 8
    #dbg_declare(ptr %parameter, !9, !DIExpression(), !11)
  %0 = load ptr, ptr %parameter, align 8, !dbg !12
  %1 = icmp eq ptr %0, null, !dbg !12
  %2 = zext i1 %1 to i8, !dbg !12
  %3 = trunc i8 %2 to i1, !dbg !12
  br i1 %3, label %if_s0_then, label %if_s1_after, !dbg !12

if_s0_then:                                       ; preds = %entry
  ret i32 -1, !dbg !13

if_s1_after:                                      ; preds = %entry
  %4 = load ptr, ptr %parameter, align 8, !dbg !15
  %5 = icmp ne ptr %4, null, !dbg !15
  %6 = zext i1 %5 to i8, !dbg !15
  %7 = trunc i8 %6 to i1, !dbg !15
  br i1 %7, label %if_s0_then1, label %if_s1_after2, !dbg !15

if_s0_then1:                                      ; preds = %if_s1_after
  ret i32 1, !dbg !16

if_s1_after2:                                     ; preds = %if_s1_after
    #dbg_declare(ptr %x, !18, !DIExpression(), !10)
  store ptr null, ptr %x, align 8, !dbg !10
  ret i32 0, !dbg !21
}}

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}

!llvm.module.flags = !{{!0}}
!llvm.dbg.cu = !{{!1}}

!0 = !{{i32 2, !"Debug Info Version", i32 3}}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2, producer: "Iris Compiler", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "null_pointers.iris", directory: "{}")
!3 = distinct !DISubprogram(name: "pointers", linkageName: "Null_pointers_pointers", scope: null, file: !2, line: 3, type: !4, scopeLine: 4, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !1, retainedNodes: !8)
!4 = !DISubroutineType(types: !5)
!5 = !{{!6, !7}}
!6 = !DIBasicType(name: "int32_t", size: 32, encoding: DW_ATE_signed)
!7 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !6, size: 64)
!8 = !{{!9}}
!9 = !DILocalVariable(name: "parameter", arg: 1, scope: !3, file: !2, line: 3, type: !7)
!10 = !DILocation(line: 15, column: 5, scope: !3)
!11 = !DILocation(line: 3, column: 26, scope: !3)
!12 = !DILocation(line: 5, column: 8, scope: !3)
!13 = !DILocation(line: 7, column: 9, scope: !14)
!14 = distinct !DILexicalBlock(scope: !3, file: !2, line: 6, column: 5)
!15 = !DILocation(line: 10, column: 8, scope: !3)
!16 = !DILocation(line: 12, column: 9, scope: !17)
!17 = distinct !DILexicalBlock(scope: !3, file: !2, line: 11, column: 5)
!18 = !DILocalVariable(name: "x", scope: !3, file: !2, line: 15, type: !19)
!19 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !20, size: 64)
!20 = !DIBasicType(name: "void", encoding: DW_ATE_unsigned)
!21 = !DILocation(line: 17, column: 5, scope: !3)
)", g_test_source_files_path.generic_string());

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .debug = true });
  }

  TEST_CASE("Compile Hexadecimal Numbers", "[LLVM_IR]")
  {
    char const* const input_file = "hexadecimal_numbers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Hexadecimal_numbers_get_uint32() #0 {
entry:
  ret i32 1065353216
}

; Function Attrs: convergent
define i32 @Hexadecimal_numbers_get_int32() #0 {
entry:
  ret i32 31
}

; Function Attrs: convergent
define i32 @Hexadecimal_numbers_get_int32_with_digits_that_look_like_a_suffix() #0 {
entry:
  ret i32 7986
}

; Function Attrs: convergent
define i64 @Hexadecimal_numbers_get_uint64() #0 {
entry:
  ret i64 -1
}

; Function Attrs: convergent
define i32 @Hexadecimal_numbers_get_first(ptr noundef %"arguments[0].values") #0 {
entry:
  %values = alloca ptr, align 8
  store ptr %"arguments[0].values", ptr %values, align 8
  %0 = load ptr, ptr %values, align 8
  %array_element_pointer = getelementptr [10 x i32], ptr %0, i32 0, i32 9
  %1 = load i32, ptr %array_element_pointer, align 4
  ret i32 %1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Numbers", "[LLVM_IR]")
  {
    char const* const input_file = "numbers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Numbers_main() #0 {
entry:
  %my_int8 = alloca i8, align 1
  %my_int16 = alloca i16, align 2
  %my_int32 = alloca i32, align 4
  %my_int64 = alloca i64, align 8
  %my_uint8 = alloca i8, align 1
  %my_uint16 = alloca i16, align 2
  %my_uint32 = alloca i32, align 4
  %my_uint64 = alloca i64, align 8
  %my_float16 = alloca half, align 2
  %my_float32 = alloca float, align 4
  %my_float64 = alloca double, align 8
  %my_c_char = alloca i8, align 1
  %my_c_short = alloca i16, align 2
  %my_c_int = alloca i32, align 4
  %my_c_long = alloca i32, align 4
  %my_c_long_long = alloca i64, align 8
  %my_c_unsigned_char = alloca i8, align 1
  %my_c_unsigned_short = alloca i16, align 2
  %my_c_unsigned_int = alloca i32, align 4
  %my_c_unsigned_long = alloca i32, align 4
  %my_c_unsigned_long_long = alloca i64, align 8
  store i8 1, ptr %my_int8, align 1
  store i16 1, ptr %my_int16, align 2
  store i32 1, ptr %my_int32, align 4
  store i64 1, ptr %my_int64, align 8
  store i8 1, ptr %my_uint8, align 1
  store i16 1, ptr %my_uint16, align 2
  store i32 1, ptr %my_uint32, align 4
  store i64 1, ptr %my_uint64, align 8
  store half 0xH3C00, ptr %my_float16, align 2
  store float 1.000000e+00, ptr %my_float32, align 4
  store double 1.000000e+00, ptr %my_float64, align 8
  store i8 97, ptr %my_c_char, align 1
  store i16 1, ptr %my_c_short, align 2
  store i32 1, ptr %my_c_int, align 4
  store i32 1, ptr %my_c_long, align 4
  store i64 1, ptr %my_c_long_long, align 8
  store i8 1, ptr %my_c_unsigned_char, align 1
  store i16 1, ptr %my_c_unsigned_short, align 2
  store i32 1, ptr %my_c_unsigned_int, align 4
  store i32 1, ptr %my_c_unsigned_long, align 4
  store i64 1, ptr %my_c_unsigned_long_long, align 8
  ret i32 0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Numeric_casts", "[LLVM_IR]")
  {
    char const* const input_file = "numeric_casts.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Numeric_casts_do_casts(i32 noundef %"arguments[0].uint32_argument", i64 noundef %"arguments[1].uint64_argument", i32 noundef %"arguments[2].int32_argument", i64 noundef %"arguments[3].int64_argument", half noundef %"arguments[4].float16_argument", float noundef %"arguments[5].float32_argument", double noundef %"arguments[6].float64_argument") #0 {
entry:
  %uint32_argument = alloca i32, align 4
  %uint64_argument = alloca i64, align 8
  %int32_argument = alloca i32, align 4
  %int64_argument = alloca i64, align 8
  %float16_argument = alloca half, align 2
  %float32_argument = alloca float, align 4
  %float64_argument = alloca double, align 8
  %u64_to_u32 = alloca i32, align 4
  %u64_to_i32 = alloca i32, align 4
  %i64_to_u32 = alloca i32, align 4
  %i64_to_i32 = alloca i32, align 4
  %u32_to_u64 = alloca i64, align 8
  %u32_to_i64 = alloca i64, align 8
  %i32_to_u64 = alloca i64, align 8
  %i32_to_i64 = alloca i64, align 8
  %u32_to_f32 = alloca float, align 4
  %i32_to_f32 = alloca float, align 4
  %f32_to_u32 = alloca i32, align 4
  %f32_to_i32 = alloca i32, align 4
  %f16_to_f32 = alloca float, align 4
  %f32_to_f64 = alloca double, align 8
  %f64_to_f32 = alloca float, align 4
  %f32_to_f16 = alloca half, align 2
  store i32 %"arguments[0].uint32_argument", ptr %uint32_argument, align 4
  store i64 %"arguments[1].uint64_argument", ptr %uint64_argument, align 8
  store i32 %"arguments[2].int32_argument", ptr %int32_argument, align 4
  store i64 %"arguments[3].int64_argument", ptr %int64_argument, align 8
  store half %"arguments[4].float16_argument", ptr %float16_argument, align 2
  store float %"arguments[5].float32_argument", ptr %float32_argument, align 4
  store double %"arguments[6].float64_argument", ptr %float64_argument, align 8
  %0 = load i64, ptr %uint64_argument, align 8
  %1 = trunc i64 %0 to i32
  store i32 %1, ptr %u64_to_u32, align 4
  %2 = load i64, ptr %uint64_argument, align 8
  %3 = trunc i64 %2 to i32
  store i32 %3, ptr %u64_to_i32, align 4
  %4 = load i64, ptr %int64_argument, align 8
  %5 = trunc i64 %4 to i32
  store i32 %5, ptr %i64_to_u32, align 4
  %6 = load i64, ptr %int64_argument, align 8
  %7 = trunc i64 %6 to i32
  store i32 %7, ptr %i64_to_i32, align 4
  %8 = load i32, ptr %uint32_argument, align 4
  %9 = zext i32 %8 to i64
  store i64 %9, ptr %u32_to_u64, align 8
  %10 = load i32, ptr %uint32_argument, align 4
  %11 = zext i32 %10 to i64
  store i64 %11, ptr %u32_to_i64, align 8
  %12 = load i32, ptr %int32_argument, align 4
  %13 = zext i32 %12 to i64
  store i64 %13, ptr %i32_to_u64, align 8
  %14 = load i32, ptr %int32_argument, align 4
  %15 = sext i32 %14 to i64
  store i64 %15, ptr %i32_to_i64, align 8
  %16 = load i32, ptr %uint32_argument, align 4
  %17 = uitofp i32 %16 to float
  store float %17, ptr %u32_to_f32, align 4
  %18 = load i32, ptr %int32_argument, align 4
  %19 = sitofp i32 %18 to float
  store float %19, ptr %i32_to_f32, align 4
  %20 = load float, ptr %float32_argument, align 4
  %21 = fptoui float %20 to i32
  store i32 %21, ptr %f32_to_u32, align 4
  %22 = load float, ptr %float32_argument, align 4
  %23 = fptosi float %22 to i32
  store i32 %23, ptr %f32_to_i32, align 4
  %24 = load half, ptr %float16_argument, align 2
  %25 = fpext half %24 to float
  store float %25, ptr %f16_to_f32, align 4
  %26 = load float, ptr %float32_argument, align 4
  %27 = fpext float %26 to double
  store double %27, ptr %f32_to_f64, align 8
  %28 = load double, ptr %float64_argument, align 8
  %29 = fptrunc double %28 to float
  store float %29, ptr %f64_to_f32, align 4
  %30 = load float, ptr %float32_argument, align 4
  %31 = fptrunc float %30 to half
  store half %31, ptr %f32_to_f16, align 2
  ret i32 0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Offset Pointer", "[LLVM_IR]")
  {
    char const* const input_file = "offset_pointer.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define ptr @Offset_pointer_pointers(ptr noundef %"arguments[0].external_pointer") #0 {
entry:
  %external_pointer = alloca ptr, align 8
  %p0 = alloca ptr, align 8
  %p1 = alloca ptr, align 8
  %p2 = alloca ptr, align 8
  store ptr %"arguments[0].external_pointer", ptr %external_pointer, align 8
  %0 = load ptr, ptr %external_pointer, align 8
  %1 = getelementptr i8, ptr %0, i64 8
  store ptr %1, ptr %p0, align 8
  %2 = load ptr, ptr %p0, align 8
  store i32 0, ptr %2, align 4
  %3 = load ptr, ptr %external_pointer, align 8
  %4 = getelementptr i8, ptr %3, i64 16
  call void @Offset_pointer_take(ptr noundef %4)
  store ptr null, ptr %p1, align 8
  %5 = load ptr, ptr %p1, align 8
  %6 = getelementptr i8, ptr %5, i64 10
  store ptr %6, ptr %p2, align 8
  %7 = load ptr, ptr %external_pointer, align 8
  %8 = getelementptr i8, ptr %7, i64 24
  ret ptr %8
}

; Function Attrs: convergent
define private void @Offset_pointer_take(ptr noundef %"arguments[0].external_pointer") #0 {
entry:
  %external_pointer = alloca ptr, align 8
  store ptr %"arguments[0].external_pointer", ptr %external_pointer, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Passing Pointers to Functions", "[LLVM_IR]")
  {
    char const* const input_file = "passing_pointers_to_functions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Passing_pointers_to_functions_My_struct = type { i32, ptr }

; Function Attrs: convergent
define void @Passing_pointers_to_functions_run() #0 {
entry:
  %v0_null = alloca ptr, align 8
  %v1 = alloca i32, align 4
  %v2 = alloca ptr, align 8
  %instance = alloca %struct.Passing_pointers_to_functions_My_struct, align 8
  call void @Passing_pointers_to_functions_take(ptr noundef null)
  store ptr null, ptr %v0_null, align 8
  %0 = load ptr, ptr %v0_null, align 8
  call void @Passing_pointers_to_functions_take(ptr noundef %0)
  store i32 1, ptr %v1, align 4
  call void @Passing_pointers_to_functions_take(ptr noundef %v1)
  store ptr null, ptr %v2, align 8
  call void @Passing_pointers_to_functions_take(ptr noundef %v2)
  %1 = getelementptr inbounds %struct.Passing_pointers_to_functions_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.Passing_pointers_to_functions_My_struct, ptr %instance, i32 0, i32 1
  store ptr null, ptr %2, align 8
  %3 = getelementptr inbounds %struct.Passing_pointers_to_functions_My_struct, ptr %instance, i32 0, i32 0
  call void @Passing_pointers_to_functions_take(ptr noundef %3)
  %4 = getelementptr inbounds %struct.Passing_pointers_to_functions_My_struct, ptr %instance, i32 0, i32 1
  %5 = load ptr, ptr %4, align 8
  call void @Passing_pointers_to_functions_take(ptr noundef %5)
  %6 = getelementptr inbounds %struct.Passing_pointers_to_functions_My_struct, ptr %instance, i32 0, i32 1
  call void @Passing_pointers_to_functions_take(ptr noundef %6)
  ret void
}

; Function Attrs: convergent
define private void @Passing_pointers_to_functions_take(ptr noundef %"arguments[0].v0") #0 {
entry:
  %v0 = alloca ptr, align 8
  store ptr %"arguments[0].v0", ptr %v0, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Pointers", "[LLVM_IR]")
  {
    char const* const input_file = "pointers.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Pointers_foo(ptr noundef %"arguments[0].data") #0 {
entry:
  %data = alloca ptr, align 8
  store ptr %"arguments[0].data", ptr %data, align 8
  ret void
}

; Function Attrs: convergent
define void @Pointers_pointers(ptr noundef %"arguments[0].external_pointer") #0 {
entry:
  %external_pointer = alloca ptr, align 8
  %a = alloca i32, align 4
  %pointer_a = alloca ptr, align 8
  %dereferenced_a = alloca i32, align 4
  %p0 = alloca ptr, align 8
  %data_array = alloca [2 x i32], align 4
  %p1 = alloca ptr, align 8
  store ptr %"arguments[0].external_pointer", ptr %external_pointer, align 8
  store i32 1, ptr %a, align 4
  store ptr %a, ptr %pointer_a, align 8
  %0 = load ptr, ptr %pointer_a, align 8
  %1 = load i32, ptr %0, align 4
  store i32 %1, ptr %dereferenced_a, align 4
  %2 = load ptr, ptr %external_pointer, align 8
  %3 = getelementptr i8, ptr %2, i64 8
  store ptr %3, ptr %p0, align 8
  %4 = load ptr, ptr %p0, align 8
  store i32 0, ptr %4, align 4
  %array_element_pointer = getelementptr [2 x i32], ptr %data_array, i32 0, i32 0
  store i32 0, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [2 x i32], ptr %data_array, i32 0, i32 1
  store i32 1, ptr %array_element_pointer1, align 4
  %array_element_pointer2 = getelementptr [2 x i32], ptr %data_array, i32 0, i32 0
  store ptr %array_element_pointer2, ptr %p1, align 8
  %array_element_pointer3 = getelementptr [2 x i32], ptr %data_array, i32 0, i32 0
  call void @Pointers_foo(ptr noundef %array_element_pointer3)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Reinterpret_as", "[LLVM_IR]")
  {
    char const* const input_file = "reinterpret_as.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Reinterpret_as_run(ptr noundef %"arguments[0].data") #0 {
entry:
  %data = alloca ptr, align 8
  %converted = alloca ptr, align 8
  %address = alloca i64, align 8
  %pointer = alloca ptr, align 8
  %bits = alloca i32, align 4
  %number = alloca float, align 4
  store ptr %"arguments[0].data", ptr %data, align 8
  %0 = load ptr, ptr %data, align 8
  store ptr %0, ptr %converted, align 8
  %1 = load ptr, ptr %data, align 8
  %2 = ptrtoint ptr %1 to i64
  store i64 %2, ptr %address, align 8
  %3 = load i64, ptr %address, align 8
  %4 = inttoptr i64 %3 to ptr
  store ptr %4, ptr %pointer, align 8
  store i32 1065353216, ptr %bits, align 4
  %5 = load i32, ptr %bits, align 4
  %6 = bitcast i32 %5 to float
  store float %6, ptr %number, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Size_of", "[LLVM_IR]")
  {
    char const* const input_file = "size_of.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Size_of_run() #0 {
entry:
  %size = alloca i64, align 8
  %alignment = alloca i64, align 8
  store i64 8, ptr %size, align 8
  store i64 4, ptr %alignment, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Stack Array Entry", "[LLVM_IR]")
  {
    char const* const input_file = "stack_array_entry.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define void @Stack_array_entry_foo(i64 noundef %"arguments[0].length") #0 {
entry:
  %length = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %array_0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %array_1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store i64 %"arguments[0].length", ptr %length, align 8
  %2 = load i64, ptr %length, align 8
  %stack_save_pointer = call ptr @llvm.stacksave.p0()
  %stack_array = alloca i32, i64 %2, align 16
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %stack_array, ptr %3, align 8
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 %2, ptr %4, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array_0, ptr align 8 %0, i64 16, i1 false)
  %5 = load i64, ptr %length, align 8
  %stack_array1 = alloca i32, i64 %5, align 16
  %6 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0
  store ptr %stack_array1, ptr %6, align 8
  %7 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1
  store i64 %5, ptr %7, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array_1, ptr align 8 %1, i64 16, i1 false)
  call void @llvm.stackrestore.p0(ptr %stack_save_pointer)
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare ptr @llvm.stacksave.p0() #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.stackrestore.p0(ptr) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nosync nounwind willreturn }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Stack Array Loop", "[LLVM_IR]")
  {
    char const* const input_file = "stack_array_loop.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define void @Stack_array_loop_foo(i64 noundef %"arguments[0].length") #0 {
entry:
  %length = alloca i64, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %array_0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %index = alloca i64, align 8
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %array_1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store i64 %"arguments[0].length", ptr %length, align 8
  %2 = load i64, ptr %length, align 8
  %stack_save_pointer = call ptr @llvm.stacksave.p0()
  %stack_array = alloca i32, i64 %2, align 16
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %stack_array, ptr %3, align 8
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 %2, ptr %4, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array_0, ptr align 8 %0, i64 16, i1 false)
  store i64 1, ptr %index, align 8
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %entry
  %5 = load i64, ptr %length, align 8
  %6 = load i64, ptr %index, align 8
  %7 = icmp ult i64 %6, %5
  %8 = zext i1 %7 to i8
  %9 = trunc i8 %8 to i1
  br i1 %9, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  %10 = load i64, ptr %index, align 8
  %stack_save_pointer1 = call ptr @llvm.stacksave.p0()
  %stack_array2 = alloca i32, i64 %10, align 16
  %11 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0
  store ptr %stack_array2, ptr %11, align 8
  %12 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1
  store i64 %10, ptr %12, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array_1, ptr align 8 %1, i64 16, i1 false)
  %13 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %array_1, i32 0, i32 0
  %14 = load ptr, ptr %13, align 8
  %array_slice_element_pointer = getelementptr i32, ptr %14, i32 0
  %15 = load i64, ptr %index, align 8
  %16 = trunc i64 %15 to i32
  store i32 %16, ptr %array_slice_element_pointer, align 4
  call void @llvm.stackrestore.p0(ptr %stack_save_pointer1)
  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %17 = load i64, ptr %index, align 8
  %18 = add i64 %17, 1
  store i64 %18, ptr %index, align 8
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  call void @llvm.stackrestore.p0(ptr %stack_save_pointer)
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare ptr @llvm.stacksave.p0() #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.stackrestore.p0(ptr) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nosync nounwind willreturn }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile C_string", "[LLVM_IR]")
  {
    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    auto const count_occurrences = [](std::string_view const text, std::string_view const pattern) -> std::size_t
    {
      std::size_t count = 0;
      for (std::size_t location = text.find(pattern); location != std::string_view::npos; location = text.find(pattern, location + pattern.size()))
        count += 1;
      return count;
    };

    std::string const checked_llvm_ir = create_llvm_ir_body("c_string.iris", module_name_to_file_path_map, { .enable_bounds_checks = true });
    CAPTURE(checked_llvm_ir);

    // A literal is passed to C as the pointer to its characters.
    std::optional<std::string> const print_literal = get_function_definition(checked_llvm_ir, "C_string_print_literal");
    REQUIRE(print_literal.has_value());
    CHECK(print_literal->find("call i32 @puts(ptr noundef @global_0)") != std::string::npos);

    // The terminator is searched for up to the length, and a missing one aborts.
    std::optional<std::string> const from_slice = get_function_definition(checked_llvm_ir, "C_string_from_slice");
    REQUIRE(from_slice.has_value());
    CHECK(from_slice->find("string_length_in_range") != std::string::npos);
    CHECK(from_slice->find("bounds_check_fail") != std::string::npos);
    CHECK(checked_llvm_ir.find("C string has no null terminator in 'C_string.from_slice'!") != std::string::npos);

    // The C_string of a local array is the array's address, which is passed and stored as is.
    std::optional<std::string> const print_buffer = get_function_definition(checked_llvm_ir, "C_string_print_buffer");
    REQUIRE(print_buffer.has_value());
    CHECK(print_buffer->find("call i32 @puts(ptr noundef %buffer)") != std::string::npos);
    CHECK(print_buffer->find("load ptr, ptr %buffer") == std::string::npos);

    std::optional<std::string> const length_of_buffer = get_function_definition(checked_llvm_ir, "C_string_length_of_buffer");
    REQUIRE(length_of_buffer.has_value());
    CHECK(length_of_buffer->find("store ptr %buffer, ptr %text") != std::string::npos);
    CHECK(length_of_buffer->find("bounds_check_fail") != std::string::npos);
    CHECK(checked_llvm_ir.find("C string has no null terminator in 'C_string.length_of_buffer'!") != std::string::npos);

    // create_c_string_from_pointer is the pointer itself, and an empty Optional::<C_string> is null.
    std::optional<std::string> const from_pointer = get_function_definition(checked_llvm_ir, "C_string_from_pointer");
    REQUIRE(from_pointer.has_value());
    CHECK(from_pointer->find("icmp ne ptr") != std::string::npos);
    CHECK(from_pointer->find("string_length") == std::string::npos);

    std::optional<std::string> const from_null = get_function_definition(checked_llvm_ir, "C_string_from_null");
    REQUIRE(from_null.has_value());
    CHECK(from_null->find("ret ptr null") != std::string::npos);

    // A C_string is a *C_char without any conversion.
    std::optional<std::string> const to_pointer = get_function_definition(checked_llvm_ir, "C_string_to_pointer");
    REQUIRE(to_pointer.has_value());
    CHECK(to_pointer->find("define ptr @C_string_to_pointer(ptr noundef") != std::string::npos);

    // A suffix is an offset into the same characters, checked by a scan that stops at the offset.
    std::optional<std::string> const suffix = get_function_definition(checked_llvm_ir, "C_string_suffix");
    REQUIRE(suffix.has_value());
    CHECK(suffix->find("string_length_in_range") != std::string::npos);
    CHECK(suffix->find("bounds_check_fail") != std::string::npos);
    CHECK(suffix->find("ret ptr %c_string_suffix") != std::string::npos);
    CHECK(checked_llvm_ir.find("Out-of-bounds C string suffix in 'C_string.suffix'!") != std::string::npos);

    // The suffix is an address that is passed and stored as is, not a place to load from.
    std::optional<std::string> const print_suffix = get_function_definition(checked_llvm_ir, "C_string_print_suffix");
    REQUIRE(print_suffix.has_value());
    CHECK(print_suffix->find("call i32 @puts(ptr noundef %c_string_suffix") != std::string::npos);
    CHECK(print_suffix->find("store ptr %c_string_suffix") != std::string::npos);
    CHECK(print_suffix->find("load ptr, ptr %c_string_suffix") == std::string::npos);

    // With a literal and a constant offset, the address is a constant.
    std::optional<std::string> const print_literal_suffix = get_function_definition(checked_llvm_ir, "C_string_print_literal_suffix");
    REQUIRE(print_literal_suffix.has_value());
    CHECK(print_literal_suffix->find("call i32 @puts(ptr noundef getelementptr") != std::string::npos);
    CHECK(print_literal_suffix->find("load ptr, ptr getelementptr") == std::string::npos);

    // Optional::<C_string> has the size of a pointer.
    std::optional<std::string> const optional_size = get_function_definition(checked_llvm_ir, "C_string_optional_size");
    REQUIRE(optional_size.has_value());
    CHECK(optional_size->find("ret i64 8") != std::string::npos);

    // --no-bounds-checks removes the terminator check, and with it the scan.
    std::string const unchecked_llvm_ir = create_llvm_ir_body("c_string.iris", module_name_to_file_path_map, { .enable_bounds_checks = false });
    CAPTURE(unchecked_llvm_ir);
    CHECK(count_occurrences(unchecked_llvm_ir, "C string has no null terminator") == 0);

    std::optional<std::string> const unchecked_from_slice = get_function_definition(unchecked_llvm_ir, "C_string_from_slice");
    REQUIRE(unchecked_from_slice.has_value());
    CHECK(unchecked_from_slice->find("string_length") == std::string::npos);

    CHECK(count_occurrences(unchecked_llvm_ir, "Out-of-bounds C string suffix") == 0);
    std::optional<std::string> const unchecked_suffix = get_function_definition(unchecked_llvm_ir, "C_string_suffix");
    REQUIRE(unchecked_suffix.has_value());
    CHECK(unchecked_suffix->find("string_length") == std::string::npos);
    CHECK(unchecked_suffix->find("ret ptr %c_string_suffix") != std::string::npos);
  }

  TEST_CASE("Compile String Literals", "[LLVM_IR]")
  {
    char const* const input_file = "string_literals.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [4 x i8] c"abc\00"
@global_1 = internal constant [4 x i8] c"a\22b\00"
@global_2 = internal constant [4 x i8] c"a\\b\00"
@global_3 = internal constant [4 x i8] c"a\0Ab\00"
@global_4 = internal constant [4 x i8] c"a\09b\00"
@global_5 = internal constant [4 x i8] c"a\0Db\00"
@global_6 = internal constant [5 x i8] c"a\0A\0Ab\00"
@global_7 = internal constant [5 x i8] c"a\\nb\00"
@global_8 = internal constant [20 x i8] c"\0Aline one\0Aline two\0A\00"
@global_9 = internal constant [26 x i8] c"\0Ahe said \22hi\22 and \22\22 too\0A\00"

; Function Attrs: convergent
define void @String_literals_foo() #0 {
entry:
  %plain = alloca ptr, align 8
  %escaped_quote = alloca ptr, align 8
  %escaped_backslash = alloca ptr, align 8
  %escaped_newline = alloca ptr, align 8
  %escaped_tab = alloca ptr, align 8
  %escaped_carriage_return = alloca ptr, align 8
  %two_newlines = alloca ptr, align 8
  %backslash_then_n = alloca ptr, align 8
  %multi_line = alloca ptr, align 8
  %multi_line_with_quotes = alloca ptr, align 8
  store ptr @global_0, ptr %plain, align 8
  store ptr @global_1, ptr %escaped_quote, align 8
  store ptr @global_2, ptr %escaped_backslash, align 8
  store ptr @global_3, ptr %escaped_newline, align 8
  store ptr @global_4, ptr %escaped_tab, align 8
  store ptr @global_5, ptr %escaped_carriage_return, align 8
  store ptr @global_6, ptr %two_newlines, align 8
  store ptr @global_7, ptr %backslash_then_n, align 8
  store ptr @global_8, ptr %multi_line, align 8
  store ptr @global_9, ptr %multi_line_with_quotes, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // A number that is not a value of the enum runs no case, so a function that needs a result aborts at its end.
  TEST_CASE("Compile Switch over an enum at the end of a function", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("switch_enum_at_end.iris", {}, {});

    auto const get_function = [&](std::string_view const name) -> std::string
    {
      std::size_t const start = llvm_ir.find(std::format("@Switch_enum_at_end_{}(", name));
      REQUIRE(start != std::string::npos);
      return llvm_ir.substr(start, llvm_ir.find("\n}", start) - start);
    };

    for (std::string_view const name : { "last", "nested", "large_result" })
    {
      CAPTURE(name);
      CHECK(get_function(name).find("call void @abort()") != std::string::npos);
    }

    for (std::string_view const name : { "with_default", "followed_by_return", "without_result" })
    {
      CAPTURE(name);
      CHECK(get_function(name).find("call void @abort()") == std::string::npos);
    }
  }

  TEST_CASE("Compile Switch Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "switch_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Switch_expressions_run_switch(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  %return_value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  switch i32 %0, label %switch_after [
    i32 0, label %switch_case_i0_
  ]

switch_after:                                     ; preds = %entry
  %1 = load i32, ptr %value, align 4
  switch i32 %1, label %switch_case_default [
    i32 1, label %switch_case_i0_2
    i32 2, label %switch_case_i1_
    i32 3, label %switch_case_i2_
    i32 4, label %switch_case_i3_
    i32 5, label %switch_case_i4_
  ]

switch_case_i0_:                                  ; preds = %entry
  store i32 0, ptr %return_value, align 4
  %2 = load i32, ptr %return_value, align 4
  ret i32 %2

switch_after1:                                    ; preds = %switch_case_i3_
  %3 = load i32, ptr %value, align 4
  switch i32 %3, label %switch_case_default4 [
    i32 6, label %switch_case_i1_5
  ]

switch_case_i0_2:                                 ; preds = %switch_after
  ret i32 1

switch_case_i1_:                                  ; preds = %switch_after
  br label %switch_case_i2_

switch_case_i2_:                                  ; preds = %switch_case_i1_, %switch_after
  ret i32 2

switch_case_i3_:                                  ; preds = %switch_after
  br label %switch_after1

switch_case_i4_:                                  ; preds = %switch_after
  br label %switch_case_default

switch_case_default:                              ; preds = %switch_case_i4_, %switch_after
  ret i32 3

switch_case_default4:                             ; preds = %switch_after1
  br label %switch_case_i1_5

switch_case_i1_5:                                 ; preds = %switch_case_default4, %switch_after1
  ret i32 4
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Switch Case Blocks", "[LLVM_IR]")
  {
    char const* const input_file = "switch_case_blocks.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Switch_case_blocks_run_switch_with_blocks(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  %doubled = alloca i32, align 4
  %tripled = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  switch i32 %0, label %switch_case_default [
    i32 0, label %switch_case_i0_
    i32 1, label %switch_case_i1_
    i32 2, label %switch_case_i2_
  ]

switch_after:                                     ; preds = %switch_case_i1_
  %1 = load i32, ptr %value, align 4
  %2 = icmp sgt i32 %1, 10
  %3 = zext i1 %2 to i8
  %4 = trunc i8 %3 to i1
  br i1 %4, label %if_s0_then, label %if_s1_after

switch_case_i0_:                                  ; preds = %entry
  %5 = load i32, ptr %value, align 4
  %6 = mul i32 %5, 2
  store i32 %6, ptr %doubled, align 4
  %7 = load i32, ptr %doubled, align 4
  ret i32 %7

switch_case_i1_:                                  ; preds = %entry
  br label %switch_after

switch_case_i2_:                                  ; preds = %entry
  %8 = load i32, ptr %value, align 4
  %9 = mul i32 %8, 3
  store i32 %9, ptr %tripled, align 4
  br label %switch_case_default

switch_case_default:                              ; preds = %switch_case_i2_, %entry
  ret i32 2

if_s0_then:                                       ; preds = %switch_after
  ret i32 10

if_s1_after:                                      ; preds = %switch_after
  ret i32 3
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Access Through Pointer Results", "[LLVM_IR]")
  {
    char const* const input_file = "access_through_pointer_results.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Access_through_pointer_results_Holder = type { ptr, i32 }

; Function Attrs: convergent
define i32 @Access_through_pointer_results_read_through_results(ptr noundef %"arguments[0].holder") #0 {
entry:
  %holder = alloca ptr, align 8
  %through_reinterpret = alloca i32, align 4
  %through_call = alloca i32, align 4
  %through_arrow = alloca i32, align 4
  %through_indirection = alloca i32, align 4
  store ptr %"arguments[0].holder", ptr %holder, align 8
  %0 = load ptr, ptr %holder, align 8
  %1 = getelementptr inbounds %struct.Access_through_pointer_results_Holder, ptr %0, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  %array_element_pointer = getelementptr i32, ptr %2, i32 1
  %3 = load i32, ptr %array_element_pointer, align 4
  store i32 %3, ptr %through_reinterpret, align 4
  %4 = load ptr, ptr %holder, align 8
  %5 = call ptr @Access_through_pointer_results_values_of(ptr noundef %4)
  %array_element_pointer1 = getelementptr i32, ptr %5, i32 1
  %6 = load i32, ptr %array_element_pointer1, align 4
  store i32 %6, ptr %through_call, align 4
  %7 = load ptr, ptr %holder, align 8
  %8 = call ptr @Access_through_pointer_results_identity(ptr noundef %7)
  %9 = getelementptr inbounds %struct.Access_through_pointer_results_Holder, ptr %8, i32 0, i32 1
  %10 = load i32, ptr %9, align 4
  store i32 %10, ptr %through_arrow, align 4
  %11 = load ptr, ptr %holder, align 8
  %12 = call ptr @Access_through_pointer_results_values_of(ptr noundef %11)
  %13 = load i32, ptr %12, align 4
  store i32 %13, ptr %through_indirection, align 4
  %14 = load ptr, ptr %holder, align 8
  %15 = call ptr @Access_through_pointer_results_values_of(ptr noundef %14)
  %array_element_pointer2 = getelementptr i32, ptr %15, i32 0
  store i32 3, ptr %array_element_pointer2, align 4
  %16 = load ptr, ptr %holder, align 8
  %17 = call ptr @Access_through_pointer_results_identity(ptr noundef %16)
  %18 = getelementptr inbounds %struct.Access_through_pointer_results_Holder, ptr %17, i32 0, i32 1
  store i32 9, ptr %18, align 4
  %19 = load ptr, ptr %holder, align 8
  %20 = call ptr @Access_through_pointer_results_values_of(ptr noundef %19)
  store i32 4, ptr %20, align 4
  %21 = load i32, ptr %through_reinterpret, align 4
  %22 = load i32, ptr %through_call, align 4
  %23 = add i32 %21, %22
  %24 = load i32, ptr %through_arrow, align 4
  %25 = add i32 %23, %24
  %26 = load i32, ptr %through_indirection, align 4
  %27 = add i32 %25, %26
  ret i32 %27
}

; Function Attrs: convergent
define ptr @Access_through_pointer_results_read_pointers_through_results(ptr noundef %"arguments[0].slots", ptr noundef %"arguments[1].handles") #0 {
entry:
  %slots = alloca ptr, align 8
  %handles = alloca ptr, align 8
  %through_call = alloca ptr, align 8
  %through_parenthesis = alloca ptr, align 8
  %through_variable = alloca ptr, align 8
  %through_double_indirection = alloca i8, align 1
  store ptr %"arguments[0].slots", ptr %slots, align 8
  store ptr %"arguments[1].handles", ptr %handles, align 8
  %0 = load ptr, ptr %slots, align 8
  %1 = load ptr, ptr %handles, align 8
  %2 = call ptr @Access_through_pointer_results_first_slot(ptr noundef %0, ptr noundef %1)
  %3 = load ptr, ptr %2, align 8
  store ptr %3, ptr %through_call, align 8
  %4 = load ptr, ptr %slots, align 8
  %5 = load ptr, ptr %handles, align 8
  %6 = call ptr @Access_through_pointer_results_first_slot(ptr noundef %4, ptr noundef %5)
  %7 = load ptr, ptr %6, align 8
  store ptr %7, ptr %through_parenthesis, align 8
  %8 = load ptr, ptr %slots, align 8
  %9 = load ptr, ptr %8, align 8
  store ptr %9, ptr %through_variable, align 8
  %10 = load ptr, ptr %handles, align 8
  %11 = load ptr, ptr %10, align 8
  %12 = load i8, ptr %11, align 1
  store i8 %12, ptr %through_double_indirection, align 1
  %13 = load ptr, ptr %slots, align 8
  %14 = load ptr, ptr %handles, align 8
  %15 = call ptr @Access_through_pointer_results_first_slot(ptr noundef %13, ptr noundef %14)
  %16 = load ptr, ptr %through_call, align 8
  store ptr %16, ptr %15, align 8
  %17 = load ptr, ptr %through_variable, align 8
  ret ptr %17
}

; Function Attrs: convergent
define private ptr @Access_through_pointer_results_values_of(ptr noundef %"arguments[0].holder") #0 {
entry:
  %holder = alloca ptr, align 8
  store ptr %"arguments[0].holder", ptr %holder, align 8
  %0 = load ptr, ptr %holder, align 8
  %1 = getelementptr inbounds %struct.Access_through_pointer_results_Holder, ptr %0, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  ret ptr %2
}

; Function Attrs: convergent
define private ptr @Access_through_pointer_results_identity(ptr noundef %"arguments[0].holder") #0 {
entry:
  %holder = alloca ptr, align 8
  store ptr %"arguments[0].holder", ptr %holder, align 8
  %0 = load ptr, ptr %holder, align 8
  ret ptr %0
}

; Function Attrs: convergent
define private ptr @Access_through_pointer_results_first_slot(ptr noundef %"arguments[0].slots", ptr noundef %"arguments[1].handles") #0 {
entry:
  %slots = alloca ptr, align 8
  %handles = alloca ptr, align 8
  store ptr %"arguments[0].slots", ptr %slots, align 8
  store ptr %"arguments[1].handles", ptr %handles, align 8
  %0 = load ptr, ptr %slots, align 8
  ret ptr %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Access Through Global Pointer", "[LLVM_IR]")
  {
    char const* const input_file = "access_through_global_pointer.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Access_through_global_pointer_Pair = type { i32, i32 }

@Access_through_global_pointer_g_pair = global ptr null

; Function Attrs: convergent
define i32 @Access_through_global_pointer_read_second() #0 {
entry:
  %0 = load ptr, ptr @Access_through_global_pointer_g_pair, align 8
  %1 = getelementptr inbounds %struct.Access_through_global_pointer_Pair, ptr %0, i32 0, i32 1
  %2 = load i32, ptr %1, align 4
  ret i32 %2
}

; Function Attrs: convergent
define i32 @Access_through_global_pointer_address_of_second() #0 {
entry:
  %0 = load ptr, ptr @Access_through_global_pointer_g_pair, align 8
  %1 = getelementptr inbounds %struct.Access_through_global_pointer_Pair, ptr %0, i32 0, i32 1
  %2 = call i32 @Access_through_global_pointer_value_of(ptr noundef %1)
  ret i32 %2
}

; Function Attrs: convergent
define i1 @Access_through_global_pointer_is_set() #0 {
entry:
  %0 = load ptr, ptr @Access_through_global_pointer_g_pair, align 8
  %1 = icmp ne ptr %0, null
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  ret i1 %3
}

; Function Attrs: convergent
define private i32 @Access_through_global_pointer_value_of(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = load ptr, ptr %value, align 8
  %1 = load i32, ptr %0, align 4
  ret i32 %1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Compare Global Array Element", "[LLVM_IR]")
  {
    char const* const input_file = "compare_global_array_element.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@Compare_global_array_element_g_text = global [8 x i8] zeroinitializer
@Compare_global_array_element_g_numbers = global [4 x i32] zeroinitializer

; Function Attrs: convergent
define i1 @Compare_global_array_element_text_is_empty() #0 {
entry:
  %0 = load i8, ptr @Compare_global_array_element_g_text, align 1
  %1 = icmp eq i8 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  ret i1 %3
}

; Function Attrs: convergent
define i1 @Compare_global_array_element_second_is_positive() #0 {
entry:
  %0 = load i32, ptr getelementptr ([4 x i32], ptr @Compare_global_array_element_g_numbers, i32 0, i64 1), align 4
  %1 = icmp sgt i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  ret i1 %3
}

; Function Attrs: convergent
define ptr @Compare_global_array_element_first_text() #0 {
entry:
  ret ptr @Compare_global_array_element_g_text
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Return Global Struct Small Fields", "[LLVM_IR]")
  {
    char const* const input_file = "return_global_struct_small_fields.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Return_global_struct_small_fields_Flags = type { i8, i8, i16 }

@Return_global_struct_small_fields_g_flags = global %struct.Return_global_struct_small_fields_Flags zeroinitializer

; Function Attrs: convergent
define i1 @Return_global_struct_small_fields_enabled() #0 {
entry:
  %0 = load i8, ptr @Return_global_struct_small_fields_g_flags, align 1
  %1 = trunc i8 %0 to i1
  ret i1 %1
}

; Function Attrs: convergent
define i8 @Return_global_struct_small_fields_level() #0 {
entry:
  %0 = load i8, ptr getelementptr inbounds (%struct.Return_global_struct_small_fields_Flags, ptr @Return_global_struct_small_fields_g_flags, i32 0, i32 1), align 1
  ret i8 %0
}

; Function Attrs: convergent
define i16 @Return_global_struct_small_fields_offset() #0 {
entry:
  %0 = load i16, ptr getelementptr inbounds (%struct.Return_global_struct_small_fields_Flags, ptr @Return_global_struct_small_fields_g_flags, i32 0, i32 2), align 2
  ret i16 %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Ternary Alias Operands", "[LLVM_IR]")
  {
    char const* const input_file = "ternary_alias_operands.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Ternary_alias_operands_Holder = type { i64 }

; Function Attrs: convergent
define i64 @Ternary_alias_operands_alias_then_underlying(i1 noundef zeroext %"arguments[0].flag", i64 noundef %"arguments[1].x") #0 {
entry:
  %flag = alloca i8, align 1
  %x = alloca i64, align 8
  %a = alloca i64, align 8
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i64 %"arguments[1].x", ptr %x, align 8
  %1 = load i8, ptr %flag, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %3 = load i64, ptr %x, align 8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %4 = phi i64 [ %3, %ternary_condition_then ], [ 1, %ternary_condition_else ]
  store i64 %4, ptr %a, align 8
  %5 = load i64, ptr %a, align 8
  ret i64 %5
}

; Function Attrs: convergent
define i64 @Ternary_alias_operands_underlying_then_alias(i1 noundef zeroext %"arguments[0].flag", i64 noundef %"arguments[1].x") #0 {
entry:
  %flag = alloca i8, align 1
  %x = alloca i64, align 8
  %a = alloca i64, align 8
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store i64 %"arguments[1].x", ptr %x, align 8
  %1 = load i8, ptr %flag, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %3 = load i64, ptr %x, align 8
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %4 = phi i64 [ 2, %ternary_condition_then ], [ %3, %ternary_condition_else ]
  store i64 %4, ptr %a, align 8
  %5 = load i64, ptr %a, align 8
  ret i64 %5
}

; Function Attrs: convergent
define i64 @Ternary_alias_operands_field_alias_then_underlying(i1 noundef zeroext %"arguments[0].flag", ptr noundef %"arguments[1].holder") #0 {
entry:
  %flag = alloca i8, align 1
  %holder = alloca ptr, align 8
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store ptr %"arguments[1].holder", ptr %holder, align 8
  %1 = load i8, ptr %flag, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %3 = load ptr, ptr %holder, align 8
  %4 = getelementptr inbounds %struct.Ternary_alias_operands_Holder, ptr %3, i32 0, i32 0
  %5 = load i64, ptr %4, align 8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %6 = phi i64 [ %5, %ternary_condition_then ], [ 3, %ternary_condition_else ]
  ret i64 %6
}

; Function Attrs: convergent
define ptr @Ternary_alias_operands_pointer_alias_then_underlying(i1 noundef zeroext %"arguments[0].flag", ptr noundef %"arguments[1].first", ptr noundef %"arguments[2].second") #0 {
entry:
  %flag = alloca i8, align 1
  %first = alloca ptr, align 8
  %second = alloca ptr, align 8
  %0 = zext i1 %"arguments[0].flag" to i8
  store i8 %0, ptr %flag, align 1
  store ptr %"arguments[1].first", ptr %first, align 8
  store ptr %"arguments[2].second", ptr %second, align 8
  %1 = load i8, ptr %flag, align 1
  %2 = trunc i8 %1 to i1
  br i1 %2, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %3 = load ptr, ptr %first, align 8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %4 = load ptr, ptr %second, align 8
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %5 = phi ptr [ %3, %ternary_condition_then ], [ %4, %ternary_condition_else ]
  ret ptr %5
}

; Function Attrs: convergent
define i64 @Ternary_alias_operands_array_alias_then_underlying(i64 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i64, align 8
  %array = alloca [2 x i64], align 8
  %values = alloca [2 x i64], align 8
  store i64 %"arguments[0].x", ptr %x, align 8
  %0 = load i64, ptr %x, align 8
  %array_element_pointer = getelementptr [2 x i64], ptr %array, i32 0, i32 0
  store i64 %0, ptr %array_element_pointer, align 8
  %array_element_pointer1 = getelementptr [2 x i64], ptr %array, i32 0, i32 1
  store i64 4, ptr %array_element_pointer1, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %values, ptr align 8 %array, i64 16, i1 false)
  %array_element_pointer2 = getelementptr [2 x i64], ptr %values, i32 0, i32 0
  %1 = load i64, ptr %array_element_pointer2, align 8
  %array_element_pointer3 = getelementptr [2 x i64], ptr %values, i32 0, i32 1
  %2 = load i64, ptr %array_element_pointer3, align 8
  %3 = add i64 %1, %2
  ret i64 %3
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Ternary Aggregate Argument", "[LLVM_IR]")
  {
    char const* const input_file = "ternary_aggregate_argument.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Ternary_aggregate_argument_Quad = type { double, double, double, double }

; Function Attrs: convergent
define double @Ternary_aggregate_argument_pass_chosen(i1 noundef zeroext %"arguments[0].first") #0 {
entry:
  %first = alloca i8, align 1
  %fallback = alloca %struct.Ternary_aggregate_argument_Quad, align 8
  %0 = alloca %struct.Ternary_aggregate_argument_Quad, align 8
  %1 = alloca %struct.Ternary_aggregate_argument_Quad, align 8
  %2 = zext i1 %"arguments[0].first" to i8
  store i8 %2, ptr %first, align 1
  %3 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %fallback, i32 0, i32 0
  store double 0.000000e+00, ptr %3, align 8
  %4 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %fallback, i32 0, i32 1
  store double 0.000000e+00, ptr %4, align 8
  %5 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %fallback, i32 0, i32 2
  store double 0.000000e+00, ptr %5, align 8
  %6 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %fallback, i32 0, i32 3
  store double 0.000000e+00, ptr %6, align 8
  %7 = load i8, ptr %first, align 1
  %8 = trunc i8 %7 to i1
  br i1 %8, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  call void @Ternary_aggregate_argument_make(ptr dead_on_unwind noalias writable sret(%struct.Ternary_aggregate_argument_Quad) align 8 %0, double noundef 1.000000e+00)
  %9 = load %struct.Ternary_aggregate_argument_Quad, ptr %0, align 8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %10 = load %struct.Ternary_aggregate_argument_Quad, ptr %fallback, align 8
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %11 = phi %struct.Ternary_aggregate_argument_Quad [ %9, %ternary_condition_then ], [ %10, %ternary_condition_else ]
  store %struct.Ternary_aggregate_argument_Quad %11, ptr %1, align 8
  %12 = call double @Ternary_aggregate_argument_sum(ptr noundef byval(%struct.Ternary_aggregate_argument_Quad) align 8 %1)
  ret double %12
}

; Function Attrs: convergent
define private double @Ternary_aggregate_argument_sum(ptr noundef byval(%struct.Ternary_aggregate_argument_Quad) align 8 %"arguments[0].value") #0 {
entry:
  %0 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %"arguments[0].value", i32 0, i32 0
  %1 = load double, ptr %0, align 8
  %2 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %"arguments[0].value", i32 0, i32 1
  %3 = load double, ptr %2, align 8
  %4 = fadd double %1, %3
  %5 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %"arguments[0].value", i32 0, i32 2
  %6 = load double, ptr %5, align 8
  %7 = fadd double %4, %6
  %8 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %"arguments[0].value", i32 0, i32 3
  %9 = load double, ptr %8, align 8
  %10 = fadd double %7, %9
  ret double %10
}

; Function Attrs: convergent
define private void @Ternary_aggregate_argument_make(ptr dead_on_unwind noalias writable sret(%struct.Ternary_aggregate_argument_Quad) align 8 %return.value, double noundef %"arguments[0].a") #0 {
entry:
  %a = alloca double, align 8
  %0 = alloca %struct.Ternary_aggregate_argument_Quad, align 8
  store double %"arguments[0].a", ptr %a, align 8
  %1 = load double, ptr %a, align 8
  %2 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %0, i32 0, i32 0
  store double %1, ptr %2, align 8
  %3 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %0, i32 0, i32 1
  store double 0.000000e+00, ptr %3, align 8
  %4 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %0, i32 0, i32 2
  store double 0.000000e+00, ptr %4, align 8
  %5 = getelementptr inbounds %struct.Ternary_aggregate_argument_Quad, ptr %0, i32 0, i32 3
  store double 0.000000e+00, ptr %5, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return.value, ptr align 8 %0, i64 32, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Arrow On Type Instance", "[LLVM_IR]")
  {
    char const* const input_file = "arrow_on_type_instance.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464 = type { i32, i32, i32 }
%struct.Arrow_on_type_instance__at__Transform__at__17243084838792866685 = type { %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464 }

; Function Attrs: convergent
define i32 @Arrow_on_type_instance_write_through_instance_pointers(ptr noundef %"arguments[0].transform") #0 {
entry:
  %transform = alloca ptr, align 8
  %vector = alloca %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, align 4
  %through_instance = alloca ptr, align 8
  %through_member = alloca ptr, align 8
  store ptr %"arguments[0].transform", ptr %transform, align 8
  %0 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %vector, i32 0, i32 0
  store i32 0, ptr %0, align 4
  %1 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %vector, i32 0, i32 1
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %vector, i32 0, i32 2
  store i32 0, ptr %2, align 4
  store ptr %vector, ptr %through_instance, align 8
  %3 = load ptr, ptr %through_instance, align 8
  %4 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %3, i32 0, i32 0
  store i32 3, ptr %4, align 4
  %5 = load ptr, ptr %transform, align 8
  %6 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Transform__at__17243084838792866685, ptr %5, i32 0, i32 0
  store ptr %6, ptr %through_member, align 8
  %7 = load ptr, ptr %through_member, align 8
  %8 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %7, i32 0, i32 1
  %9 = load ptr, ptr %through_member, align 8
  %10 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %9, i32 0, i32 0
  %11 = load i32, ptr %10, align 4
  %12 = load ptr, ptr %through_instance, align 8
  %13 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %12, i32 0, i32 0
  %14 = load i32, ptr %13, align 4
  %15 = add i32 %11, %14
  store i32 %15, ptr %8, align 4
  %16 = load ptr, ptr %through_member, align 8
  %17 = getelementptr inbounds %struct.Arrow_on_type_instance__at__Vector3__at__4573223021152224464, ptr %16, i32 0, i32 1
  %18 = load i32, ptr %17, align 4
  ret i32 %18
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Constant Array Parameters", "[LLVM_IR]")
  {
    char const* const input_file = "constant_array_parameters.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Constant_array_parameters_Pair = type { i32, i32 }

; Function Attrs: convergent
define float @Constant_array_parameters_pass_arrays_by_value(ptr noundef %"arguments[0].pairs") #0 {
entry:
  %pairs = alloca ptr, align 8
  %values = alloca [8 x float], align 4
  %first = alloca i32, align 4
  store ptr %"arguments[0].pairs", ptr %pairs, align 8
  %array_element_pointer = getelementptr [8 x float], ptr %values, i32 0, i32 0
  store float 1.000000e+00, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [8 x float], ptr %values, i32 0, i32 1
  store float 2.000000e+00, ptr %array_element_pointer1, align 4
  %array_element_pointer2 = getelementptr [8 x float], ptr %values, i32 0, i32 2
  store float 3.000000e+00, ptr %array_element_pointer2, align 4
  %array_element_pointer3 = getelementptr [8 x float], ptr %values, i32 0, i32 3
  store float 4.000000e+00, ptr %array_element_pointer3, align 4
  %array_element_pointer4 = getelementptr [8 x float], ptr %values, i32 0, i32 4
  store float 5.000000e+00, ptr %array_element_pointer4, align 4
  %array_element_pointer5 = getelementptr [8 x float], ptr %values, i32 0, i32 5
  store float 6.000000e+00, ptr %array_element_pointer5, align 4
  %array_element_pointer6 = getelementptr [8 x float], ptr %values, i32 0, i32 6
  store float 7.000000e+00, ptr %array_element_pointer6, align 4
  %array_element_pointer7 = getelementptr [8 x float], ptr %values, i32 0, i32 7
  store float 8.000000e+00, ptr %array_element_pointer7, align 4
  %0 = load ptr, ptr %pairs, align 8
  %1 = call i32 @Constant_array_parameters_first_of_copy(ptr noundef %0)
  store i32 %1, ptr %first, align 4
  %2 = call float @Constant_array_parameters_sum_ends(ptr noundef %values)
  %3 = load i32, ptr %first, align 4
  %4 = sitofp i32 %3 to float
  %5 = fadd float %2, %4
  ret float %5
}

; Function Attrs: convergent
define private float @Constant_array_parameters_sum_ends(ptr noundef %"arguments[0].values") #0 {
entry:
  %0 = alloca [8 x float], align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %"arguments[0].values", i64 32, i1 false)
  %array_element_pointer = getelementptr [8 x float], ptr %0, i32 0, i32 0
  %1 = load float, ptr %array_element_pointer, align 4
  %array_element_pointer1 = getelementptr [8 x float], ptr %0, i32 0, i32 7
  %2 = load float, ptr %array_element_pointer1, align 4
  %3 = fadd float %1, %2
  ret float %3
}

; Function Attrs: convergent
define private i32 @Constant_array_parameters_first_of_copy(ptr noundef %"arguments[0].pairs") #0 {
entry:
  %0 = alloca [3 x %struct.Constant_array_parameters_Pair], align 4
  %copy = alloca [3 x %struct.Constant_array_parameters_Pair], align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %"arguments[0].pairs", i64 24, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %copy, ptr align 4 %0, i64 24, i1 false)
  %array_element_pointer = getelementptr [3 x %struct.Constant_array_parameters_Pair], ptr %copy, i32 0, i32 0
  %1 = getelementptr inbounds %struct.Constant_array_parameters_Pair, ptr %array_element_pointer, i32 0, i32 0
  %array_element_pointer1 = getelementptr [3 x %struct.Constant_array_parameters_Pair], ptr %copy, i32 0, i32 0
  %2 = getelementptr inbounds %struct.Constant_array_parameters_Pair, ptr %array_element_pointer1, i32 0, i32 0
  store i32 5, ptr %2, align 4
  %array_element_pointer2 = getelementptr [3 x %struct.Constant_array_parameters_Pair], ptr %copy, i32 0, i32 0
  %3 = getelementptr inbounds %struct.Constant_array_parameters_Pair, ptr %array_element_pointer2, i32 0, i32 0
  %4 = load i32, ptr %3, align 4
  ret i32 %4
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Ternary Condition Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "ternary_condition_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Ternary_condition_expressions_run_ternary_conditions(i1 noundef zeroext %"arguments[0].first_boolean", i1 noundef zeroext %"arguments[1].second_boolean") #0 {
entry:
  %first_boolean = alloca i8, align 1
  %second_boolean = alloca i8, align 1
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i32, align 4
  %d = alloca i32, align 4
  %e = alloca i32, align 4
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  %f = alloca i32, align 4
  %c_boolean = alloca i8, align 1
  %g = alloca i32, align 4
  %0 = zext i1 %"arguments[0].first_boolean" to i8
  store i8 %0, ptr %first_boolean, align 1
  %1 = zext i1 %"arguments[1].second_boolean" to i8
  store i8 %1, ptr %second_boolean, align 1
  %2 = load i8, ptr %first_boolean, align 1
  %3 = trunc i8 %2 to i1
  br i1 %3, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %4 = phi i32 [ 1, %ternary_condition_then ], [ 0, %ternary_condition_else ]
  store i32 %4, ptr %a, align 4
  %5 = load i8, ptr %first_boolean, align 1
  %6 = icmp eq i8 %5, 0
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br i1 %8, label %ternary_condition_then1, label %ternary_condition_else2

ternary_condition_then1:                          ; preds = %ternary_condition_end
  br label %ternary_condition_end3

ternary_condition_else2:                          ; preds = %ternary_condition_end
  br label %ternary_condition_end3

ternary_condition_end3:                           ; preds = %ternary_condition_else2, %ternary_condition_then1
  %9 = phi i32 [ 1, %ternary_condition_then1 ], [ 0, %ternary_condition_else2 ]
  store i32 %9, ptr %b, align 4
  %10 = load i8, ptr %first_boolean, align 1
  %11 = icmp eq i8 %10, 0
  %12 = zext i1 %11 to i8
  %13 = trunc i8 %12 to i1
  br i1 %13, label %ternary_condition_then4, label %ternary_condition_else5

ternary_condition_then4:                          ; preds = %ternary_condition_end3
  br label %ternary_condition_end6

ternary_condition_else5:                          ; preds = %ternary_condition_end3
  br label %ternary_condition_end6

ternary_condition_end6:                           ; preds = %ternary_condition_else5, %ternary_condition_then4
  %14 = phi i32 [ 1, %ternary_condition_then4 ], [ 0, %ternary_condition_else5 ]
  store i32 %14, ptr %c, align 4
  %15 = load i8, ptr %first_boolean, align 1
  %16 = trunc i8 %15 to i1
  br i1 %16, label %ternary_condition_then7, label %ternary_condition_else8

ternary_condition_then7:                          ; preds = %ternary_condition_end6
  %17 = load i8, ptr %second_boolean, align 1
  %18 = trunc i8 %17 to i1
  br i1 %18, label %ternary_condition_then10, label %ternary_condition_else11

ternary_condition_else8:                          ; preds = %ternary_condition_end6
  br label %ternary_condition_end9

ternary_condition_end9:                           ; preds = %ternary_condition_else8, %ternary_condition_end12
  %19 = phi i32 [ %22, %ternary_condition_end12 ], [ 0, %ternary_condition_else8 ]
  store i32 %19, ptr %d, align 4
  %20 = load i8, ptr %first_boolean, align 1
  %21 = trunc i8 %20 to i1
  br i1 %21, label %ternary_condition_then13, label %ternary_condition_else14

ternary_condition_then10:                         ; preds = %ternary_condition_then7
  br label %ternary_condition_end12

ternary_condition_else11:                         ; preds = %ternary_condition_then7
  br label %ternary_condition_end12

ternary_condition_end12:                          ; preds = %ternary_condition_else11, %ternary_condition_then10
  %22 = phi i32 [ 2, %ternary_condition_then10 ], [ 1, %ternary_condition_else11 ]
  br label %ternary_condition_end9

ternary_condition_then13:                         ; preds = %ternary_condition_end9
  br label %ternary_condition_end15

ternary_condition_else14:                         ; preds = %ternary_condition_end9
  %23 = load i8, ptr %second_boolean, align 1
  %24 = trunc i8 %23 to i1
  br i1 %24, label %ternary_condition_then16, label %ternary_condition_else17

ternary_condition_end15:                          ; preds = %ternary_condition_end18, %ternary_condition_then13
  %25 = phi i32 [ 2, %ternary_condition_then13 ], [ %28, %ternary_condition_end18 ]
  store i32 %25, ptr %e, align 4
  store i32 0, ptr %first, align 4
  store i32 1, ptr %second, align 4
  %26 = load i8, ptr %first_boolean, align 1
  %27 = trunc i8 %26 to i1
  br i1 %27, label %ternary_condition_then19, label %ternary_condition_else20

ternary_condition_then16:                         ; preds = %ternary_condition_else14
  br label %ternary_condition_end18

ternary_condition_else17:                         ; preds = %ternary_condition_else14
  br label %ternary_condition_end18

ternary_condition_end18:                          ; preds = %ternary_condition_else17, %ternary_condition_then16
  %28 = phi i32 [ 1, %ternary_condition_then16 ], [ 0, %ternary_condition_else17 ]
  br label %ternary_condition_end15

ternary_condition_then19:                         ; preds = %ternary_condition_end15
  %29 = load i32, ptr %first, align 4
  br label %ternary_condition_end21

ternary_condition_else20:                         ; preds = %ternary_condition_end15
  %30 = load i32, ptr %second, align 4
  br label %ternary_condition_end21

ternary_condition_end21:                          ; preds = %ternary_condition_else20, %ternary_condition_then19
  %31 = phi i32 [ %29, %ternary_condition_then19 ], [ %30, %ternary_condition_else20 ]
  store i32 %31, ptr %f, align 4
  store i8 1, ptr %c_boolean, align 1
  %32 = load i8, ptr %c_boolean, align 1
  %33 = trunc i8 %32 to i1
  br i1 %33, label %ternary_condition_then22, label %ternary_condition_else23

ternary_condition_then22:                         ; preds = %ternary_condition_end21
  br label %ternary_condition_end24

ternary_condition_else23:                         ; preds = %ternary_condition_end21
  br label %ternary_condition_end24

ternary_condition_end24:                          ; preds = %ternary_condition_else23, %ternary_condition_then22
  %34 = phi i32 [ 1, %ternary_condition_then22 ], [ 0, %ternary_condition_else23 ]
  store i32 %34, ptr %g, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Ternary Condition Pointers Differing In Mutability", "[LLVM_IR]")
  {
    char const* const input_file = "ternary_condition_pointer_mutability.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Ternary_condition_pointer_mutability_Text = type { [4 x i8] }
%struct.Ternary_condition_pointer_mutability_Name = type { [4 x i8] }
%struct.Ternary_condition_pointer_mutability_Storage = type { ptr }
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

@global_0 = internal constant [1 x i8] zeroinitializer
@global_1 = internal constant [5 x i8] c"none\00"
@global_2 = internal constant [1 x i8] zeroinitializer
@global_3 = internal constant [5 x i8] c"text\00"
@global_4 = internal constant [5 x i8] c"text\00"

; Function Attrs: convergent
define ptr @Ternary_condition_pointer_mutability_choose(i1 noundef zeroext %"arguments[0].use_text") #0 {
entry:
  %use_text = alloca i8, align 1
  %text = alloca %struct.Ternary_condition_pointer_mutability_Text, align 1
  %chosen = alloca ptr, align 8
  %0 = zext i1 %"arguments[0].use_text" to i8
  store i8 %0, ptr %use_text, align 1
  %1 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 1 %1, i8 0, i64 4, i1 false)
  %2 = load i8, ptr %use_text, align 1
  %3 = trunc i8 %2 to i1
  br i1 %3, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %4 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  %array_element_pointer = getelementptr [4 x i8], ptr %4, i32 0, i64 0
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %5 = phi ptr [ %array_element_pointer, %ternary_condition_then ], [ @global_0, %ternary_condition_else ]
  store ptr %5, ptr %chosen, align 8
  %6 = load ptr, ptr %chosen, align 8
  ret ptr %6
}

; Function Attrs: convergent
define ptr @Ternary_condition_pointer_mutability_choose_literal_first(ptr noundef %"arguments[0].name") #0 {
entry:
  %name = alloca ptr, align 8
  %current = alloca ptr, align 8
  store ptr %"arguments[0].name", ptr %name, align 8
  %0 = load ptr, ptr %name, align 8
  %1 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Name, ptr %0, i32 0, i32 0
  %array_element_pointer = getelementptr [4 x i8], ptr %1, i32 0, i64 0
  store ptr %array_element_pointer, ptr %current, align 8
  %2 = load ptr, ptr %current, align 8
  %array_element_pointer1 = getelementptr i8, ptr %2, i64 0
  %3 = load i8, ptr %array_element_pointer1, align 1
  %4 = icmp eq i8 %3, 0
  %5 = zext i1 %4 to i8
  %6 = trunc i8 %5 to i1
  br i1 %6, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %7 = load ptr, ptr %current, align 8
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %8 = phi ptr [ @global_1, %ternary_condition_then ], [ %7, %ternary_condition_else ]
  ret ptr %8
}

; Function Attrs: convergent
define ptr @Ternary_condition_pointer_mutability_choose_or_null(i1 noundef zeroext %"arguments[0].use_text") #0 {
entry:
  %use_text = alloca i8, align 1
  %text = alloca %struct.Ternary_condition_pointer_mutability_Text, align 1
  %first = alloca ptr, align 8
  %second = alloca ptr, align 8
  %0 = zext i1 %"arguments[0].use_text" to i8
  store i8 %0, ptr %use_text, align 1
  %1 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 1 %1, i8 0, i64 4, i1 false)
  %2 = load i8, ptr %use_text, align 1
  %3 = trunc i8 %2 to i1
  br i1 %3, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %4 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  %array_element_pointer = getelementptr [4 x i8], ptr %4, i32 0, i64 0
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %5 = phi ptr [ %array_element_pointer, %ternary_condition_then ], [ null, %ternary_condition_else ]
  store ptr %5, ptr %first, align 8
  %6 = load i8, ptr %use_text, align 1
  %7 = trunc i8 %6 to i1
  br i1 %7, label %ternary_condition_then1, label %ternary_condition_else2

ternary_condition_then1:                          ; preds = %ternary_condition_end
  br label %ternary_condition_end3

ternary_condition_else2:                          ; preds = %ternary_condition_end
  %8 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  %array_element_pointer4 = getelementptr [4 x i8], ptr %8, i32 0, i64 0
  br label %ternary_condition_end3

ternary_condition_end3:                           ; preds = %ternary_condition_else2, %ternary_condition_then1
  %9 = phi ptr [ null, %ternary_condition_then1 ], [ %array_element_pointer4, %ternary_condition_else2 ]
  store ptr %9, ptr %second, align 8
  %10 = load ptr, ptr %first, align 8
  %11 = icmp ne ptr %10, null
  %12 = zext i1 %11 to i8
  %13 = trunc i8 %12 to i1
  br i1 %13, label %ternary_condition_then5, label %ternary_condition_else6

ternary_condition_then5:                          ; preds = %ternary_condition_end3
  %14 = load ptr, ptr %first, align 8
  br label %ternary_condition_end7

ternary_condition_else6:                          ; preds = %ternary_condition_end3
  %15 = load ptr, ptr %second, align 8
  br label %ternary_condition_end7

ternary_condition_end7:                           ; preds = %ternary_condition_else6, %ternary_condition_then5
  %16 = phi ptr [ %14, %ternary_condition_then5 ], [ %15, %ternary_condition_else6 ]
  ret ptr %16
}

; Function Attrs: convergent
define ptr @Ternary_condition_pointer_mutability_first_of_list(i1 noundef zeroext %"arguments[0].use_text") #0 {
entry:
  %use_text = alloca i8, align 1
  %text = alloca %struct.Ternary_condition_pointer_mutability_Text, align 1
  %array = alloca [2 x ptr], align 8
  %list = alloca [2 x ptr], align 8
  %0 = zext i1 %"arguments[0].use_text" to i8
  store i8 %0, ptr %use_text, align 1
  %1 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  call void @llvm.memset.p0.i64(ptr align 1 %1, i8 0, i64 4, i1 false)
  %2 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Text, ptr %text, i32 0, i32 0
  %array_element_pointer = getelementptr [4 x i8], ptr %2, i32 0, i64 0
  %array_element_pointer1 = getelementptr [2 x ptr], ptr %array, i32 0, i32 0
  store ptr %array_element_pointer, ptr %array_element_pointer1, align 8
  %array_element_pointer2 = getelementptr [2 x ptr], ptr %array, i32 0, i32 1
  store ptr @global_2, ptr %array_element_pointer2, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %list, ptr align 8 %array, i64 16, i1 false)
  %array_element_pointer3 = getelementptr [2 x ptr], ptr %list, i32 0, i64 0
  %3 = load ptr, ptr %array_element_pointer3, align 8
  ret ptr %3
}

; Function Attrs: convergent
define ptr @Ternary_condition_pointer_mutability_list_of_storage(ptr noundef %"arguments[0].storage") #0 {
entry:
  %0 = alloca %struct.Ternary_condition_pointer_mutability_Storage, align 8
  %name = alloca [8 x i8], align 1
  %array = alloca [2 x ptr], align 8
  %list = alloca [2 x ptr], align 8
  %array3 = alloca [2 x ptr], align 8
  %mixed = alloca [2 x ptr], align 8
  %1 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  store ptr %"arguments[0].storage", ptr %1, align 8
  call void @llvm.memset.p0.i64(ptr align 1 %name, i8 0, i64 8, i1 false)
  %2 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  %3 = load ptr, ptr %2, align 8
  %array_element_pointer = getelementptr [8 x i8], ptr %name, i32 0, i64 0
  %array_element_pointer1 = getelementptr [2 x ptr], ptr %array, i32 0, i32 0
  store ptr %3, ptr %array_element_pointer1, align 8
  %array_element_pointer2 = getelementptr [2 x ptr], ptr %array, i32 0, i32 1
  store ptr %array_element_pointer, ptr %array_element_pointer2, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %list, ptr align 8 %array, i64 16, i1 false)
  %4 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  %5 = load ptr, ptr %4, align 8
  %array_element_pointer4 = getelementptr [2 x ptr], ptr %array3, i32 0, i32 0
  store ptr %5, ptr %array_element_pointer4, align 8
  %array_element_pointer5 = getelementptr [2 x ptr], ptr %array3, i32 0, i32 1
  store ptr @global_3, ptr %array_element_pointer5, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %mixed, ptr align 8 %array3, i64 16, i1 false)
  %array_element_pointer6 = getelementptr [2 x ptr], ptr %list, i32 0, i64 0
  %6 = load ptr, ptr %array_element_pointer6, align 8
  %7 = icmp ne ptr %6, null
  %8 = zext i1 %7 to i8
  %9 = trunc i8 %8 to i1
  br i1 %9, label %ternary_condition_then, label %ternary_condition_else

ternary_condition_then:                           ; preds = %entry
  %array_element_pointer7 = getelementptr [2 x ptr], ptr %list, i32 0, i64 1
  %10 = load ptr, ptr %array_element_pointer7, align 8
  br label %ternary_condition_end

ternary_condition_else:                           ; preds = %entry
  %array_element_pointer8 = getelementptr [2 x ptr], ptr %mixed, i32 0, i64 1
  %11 = load ptr, ptr %array_element_pointer8, align 8
  br label %ternary_condition_end

ternary_condition_end:                            ; preds = %ternary_condition_else, %ternary_condition_then
  %12 = phi ptr [ %10, %ternary_condition_then ], [ %11, %ternary_condition_else ]
  ret ptr %12
}

; Function Attrs: convergent
define i64 @Ternary_condition_pointer_mutability_count_storage(ptr noundef %"arguments[0].storage") #0 {
entry:
  %0 = alloca %struct.Ternary_condition_pointer_mutability_Storage, align 8
  %name = alloca [8 x i8], align 1
  %array = alloca [2 x ptr], align 8
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %array3 = alloca [2 x ptr], align 8
  %2 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %3 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  store ptr %"arguments[0].storage", ptr %3, align 8
  call void @llvm.memset.p0.i64(ptr align 1 %name, i8 0, i64 8, i1 false)
  %4 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  %5 = load ptr, ptr %4, align 8
  %array_element_pointer = getelementptr [8 x i8], ptr %name, i32 0, i64 0
  %array_element_pointer1 = getelementptr [2 x ptr], ptr %array, i32 0, i32 0
  store ptr %5, ptr %array_element_pointer1, align 8
  %array_element_pointer2 = getelementptr [2 x ptr], ptr %array, i32 0, i32 1
  store ptr %array_element_pointer, ptr %array_element_pointer2, align 8
  %data_pointer = getelementptr [2 x ptr], ptr %array, i32 0, i32 0
  %6 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0
  store ptr %data_pointer, ptr %6, align 8
  %7 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1
  store i64 2, ptr %7, align 8
  %8 = getelementptr inbounds { ptr, i64 }, ptr %1, i32 0, i32 0
  %9 = load ptr, ptr %8, align 8
  %10 = getelementptr inbounds { ptr, i64 }, ptr %1, i32 0, i32 1
  %11 = load i64, ptr %10, align 8
  %12 = call i64 @Ternary_condition_pointer_mutability_count_texts(ptr %9, i64 %11)
  %13 = getelementptr inbounds %struct.Ternary_condition_pointer_mutability_Storage, ptr %0, i32 0, i32 0
  %14 = load ptr, ptr %13, align 8
  %array_element_pointer4 = getelementptr [2 x ptr], ptr %array3, i32 0, i32 0
  store ptr %14, ptr %array_element_pointer4, align 8
  %array_element_pointer5 = getelementptr [2 x ptr], ptr %array3, i32 0, i32 1
  store ptr @global_4, ptr %array_element_pointer5, align 8
  %data_pointer6 = getelementptr [2 x ptr], ptr %array3, i32 0, i32 0
  %15 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %2, i32 0, i32 0
  store ptr %data_pointer6, ptr %15, align 8
  %16 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %2, i32 0, i32 1
  store i64 2, ptr %16, align 8
  %17 = getelementptr inbounds { ptr, i64 }, ptr %2, i32 0, i32 0
  %18 = load ptr, ptr %17, align 8
  %19 = getelementptr inbounds { ptr, i64 }, ptr %2, i32 0, i32 1
  %20 = load i64, ptr %19, align 8
  %21 = call i64 @Ternary_condition_pointer_mutability_count_texts(ptr %18, i64 %20)
  %22 = add i64 %12, %21
  ret i64 %22
}

; Function Attrs: convergent
define private i64 @Ternary_condition_pointer_mutability_count_texts(ptr %"arguments[0].texts_0", i64 %"arguments[0].texts_1") #0 {
entry:
  %texts = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %texts, i32 0, i32 0
  store ptr %"arguments[0].texts_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %texts, i32 0, i32 1
  store i64 %"arguments[0].texts_1", ptr %1, align 8
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %texts, i32 0, i32 1
  %3 = load i64, ptr %2, align 8
  ret i64 %3
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Test Framework Non Test Mode", "[LLVM_IR]")
  {
    char const* const input_file = "test_framework.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Test_framework_external", parse_and_get_file_path(g_test_source_files_path / "test_framework_external.iris") },
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
declare i32 @Test_framework_external_get_color() #0

; Function Attrs: convergent
define private i32 @Test_framework_add(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = add i32 %0, %1
  ret i32 %2
}

; Function Attrs: convergent
define private i32 @Test_framework_selection() #0 {
entry:
  ret i32 0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Test Framework Test Mode", "[LLVM_IR]")
  {
    char const* const input_file = "test_framework.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Test_framework_external", parse_and_get_file_path(g_test_source_files_path / "test_framework_external.iris") },
    };

    std::string const test_source_file_path = (g_test_source_files_path / input_file).generic_string();

    std::string const expected_llvm_ir = std::format(R"(
%struct.iris_builtin_Generic_array_slice = type {{ ptr, i64 }}
%struct.iris_json_Write_stream = type {{ ptr }}

@iris_test_source_file_path = internal constant [{1} x i8] c"{2}\00"
@global_1 = internal constant [4 x i8] c"hhi\00"
@global_2 = internal constant [3 x i8] c"hi\00"
@global_3 = internal constant [2 x i8] c"i\00"
@global_4 = internal constant [4 x i8] c"lli\00"
@global_5 = internal constant [4 x i8] c"hhu\00"
@global_6 = internal constant [3 x i8] c"hu\00"
@global_7 = internal constant [2 x i8] c"u\00"
@global_8 = internal constant [4 x i8] c"llu\00"
@global_9 = internal constant [2 x i8] c"f\00"
@global_10 = internal constant [4 x i8] c"lld\00"
@global_11 = internal constant [3 x i8] c"%s\00"
@global_12 = internal constant [61 x i8] c"Expected vs Actual (Right-hand side vs Left-hand side)\0A    '\00"
@global_13 = internal constant [7 x i8] c"' vs '\00"
@global_14 = internal constant [3 x i8] c"'\0A\00"
@global_15 = internal constant [2 x i8] c"\22\00"
@global_16 = internal constant [2 x i8] c"A\00"
@global_17 = internal constant [2 x i8] c"\22\00"
@global_18 = internal constant [2 x i8] c"\22\00"
@global_19 = internal constant [2 x i8] c"B\00"
@global_20 = internal constant [2 x i8] c"\22\00"
@global_21 = internal constant [3 x i8] c"%d\00"
@global_22 = internal constant [61 x i8] c"Expected vs Actual (Right-hand side vs Left-hand side)\0A    '\00"
@global_23 = internal constant [7 x i8] c"' vs '\00"
@global_24 = internal constant [3 x i8] c"'\0A\00"
@global_25 = internal constant [2 x i8] c"\22\00"
@global_26 = internal constant [4 x i8] c"Red\00"
@global_27 = internal constant [2 x i8] c"\22\00"
@global_28 = internal constant [2 x i8] c"\22\00"
@global_29 = internal constant [6 x i8] c"Green\00"
@global_30 = internal constant [2 x i8] c"\22\00"
@global_31 = internal constant [2 x i8] c"\22\00"
@global_32 = internal constant [5 x i8] c"Blue\00"
@global_33 = internal constant [2 x i8] c"\22\00"
@global_34 = internal constant [3 x i8] c"%d\00"
@global_35 = internal constant [61 x i8] c"Expected vs Actual (Right-hand side vs Left-hand side)\0A    '\00"
@global_36 = internal constant [7 x i8] c"' vs '\00"
@global_37 = internal constant [3 x i8] c"'\0A\00"

; Function Attrs: convergent
declare i32 @Test_framework_external_get_color() #0

; Function Attrs: convergent
declare i32 @fflush(ptr noundef) #0

; Function Attrs: convergent
declare i32 @fprintf(ptr noundef, ptr noundef, ...) #0

; Function Attrs: convergent
declare i32 @snprintf(ptr noundef, i64 noundef, ptr noundef, ...) #0

; Function Attrs: convergent
declare i32 @memcpy_s(ptr noundef, i64 noundef, ptr noundef, i64 noundef) #0

; Function Attrs: convergent
define private i32 @Test_framework_add(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b") #0 {{
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = add i32 %0, %1
  ret i32 %2
}}

; Function Attrs: convergent
define private i32 @Test_framework_selection() #0 {{
entry:
  ret i32 0
}}

; Function Attrs: convergent
define void @Test_framework_test_addition() #0 {{
entry:
  %__lhs = alloca i32, align 4
  %__rhs = alloca i32, align 4
  %__condition = alloca i8, align 1
  %__lhs1 = alloca i32, align 4
  %__rhs2 = alloca i32, align 4
  %__condition3 = alloca i8, align 1
  %__lhs6 = alloca i32, align 4
  %__rhs7 = alloca i32, align 4
  %__condition8 = alloca i8, align 1
  %__lhs11 = alloca i32, align 4
  %__rhs12 = alloca i32, align 4
  %__condition13 = alloca i8, align 1
  %0 = call i32 @Test_framework_add(i32 noundef 1, i32 noundef 2)
  store i32 %0, ptr %__lhs, align 4
  store i32 3, ptr %__rhs, align 4
  %1 = load i32, ptr %__lhs, align 4
  %2 = load i32, ptr %__rhs, align 4
  %3 = icmp eq i32 %1, %2
  %4 = zext i1 %3 to i8
  store i8 %4, ptr %__condition, align 1
  %5 = load i8, ptr %__condition, align 1
  %6 = trunc i8 %5 to i1
  call void @iris_test_check(i1 noundef zeroext %6, ptr noundef @iris_test_source_file_path, i64 noundef 24)
  %7 = load i8, ptr %__condition, align 1
  %8 = icmp eq i8 %7, 0
  %9 = zext i1 %8 to i8
  %10 = trunc i8 %9 to i1
  br i1 %10, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  call void @iris.json__at__print_json_difference__at__6754230003147186507(ptr noundef %__lhs, ptr noundef %__rhs)
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %entry
  %11 = call i32 @Test_framework_add(i32 noundef 2, i32 noundef 3)
  store i32 %11, ptr %__lhs1, align 4
  store i32 5, ptr %__rhs2, align 4
  %12 = load i32, ptr %__lhs1, align 4
  %13 = load i32, ptr %__rhs2, align 4
  %14 = icmp eq i32 %12, %13
  %15 = zext i1 %14 to i8
  store i8 %15, ptr %__condition3, align 1
  %16 = load i8, ptr %__condition3, align 1
  %17 = trunc i8 %16 to i1
  call void @iris_test_check(i1 noundef zeroext %17, ptr noundef @iris_test_source_file_path, i64 noundef 25)
  %18 = load i8, ptr %__condition3, align 1
  %19 = icmp eq i8 %18, 0
  %20 = zext i1 %19 to i8
  %21 = trunc i8 %20 to i1
  br i1 %21, label %if_s0_then4, label %if_s1_after5

if_s0_then4:                                      ; preds = %if_s1_after
  call void @iris.json__at__print_json_difference__at__6754230003147186507(ptr noundef %__lhs1, ptr noundef %__rhs2)
  br label %if_s1_after5

if_s1_after5:                                     ; preds = %if_s0_then4, %if_s1_after
  %22 = call i32 @Test_framework_selection()
  store i32 %22, ptr %__lhs6, align 4
  store i32 0, ptr %__rhs7, align 4
  %23 = load i32, ptr %__lhs6, align 4
  %24 = load i32, ptr %__rhs7, align 4
  %25 = icmp eq i32 %23, %24
  %26 = zext i1 %25 to i8
  store i8 %26, ptr %__condition8, align 1
  %27 = load i8, ptr %__condition8, align 1
  %28 = trunc i8 %27 to i1
  call void @iris_test_check(i1 noundef zeroext %28, ptr noundef @iris_test_source_file_path, i64 noundef 26)
  %29 = load i8, ptr %__condition8, align 1
  %30 = icmp eq i8 %29, 0
  %31 = zext i1 %30 to i8
  %32 = trunc i8 %31 to i1
  br i1 %32, label %if_s0_then9, label %if_s1_after10

if_s0_then9:                                      ; preds = %if_s1_after5
  call void @iris.json__at__print_json_difference__at__4582283641852142328(ptr noundef %__lhs6, ptr noundef %__rhs7)
  br label %if_s1_after10

if_s1_after10:                                    ; preds = %if_s0_then9, %if_s1_after5
  %33 = call i32 @Test_framework_external_get_color()
  store i32 %33, ptr %__lhs11, align 4
  store i32 1, ptr %__rhs12, align 4
  %34 = load i32, ptr %__lhs11, align 4
  %35 = load i32, ptr %__rhs12, align 4
  %36 = icmp eq i32 %34, %35
  %37 = zext i1 %36 to i8
  store i8 %37, ptr %__condition13, align 1
  %38 = load i8, ptr %__condition13, align 1
  %39 = trunc i8 %38 to i1
  call void @iris_test_check(i1 noundef zeroext %39, ptr noundef @iris_test_source_file_path, i64 noundef 27)
  %40 = load i8, ptr %__condition13, align 1
  %41 = icmp eq i8 %40, 0
  %42 = zext i1 %41 to i8
  %43 = trunc i8 %42 to i1
  br i1 %43, label %if_s0_then14, label %if_s1_after15

if_s0_then14:                                     ; preds = %if_s1_after10
  call void @iris.json__at__print_json_difference__at__6858653900143562679(ptr noundef %__lhs11, ptr noundef %__rhs12)
  br label %if_s1_after15

if_s1_after15:                                    ; preds = %if_s0_then14, %if_s1_after10
  ret void
}}

; Function Attrs: convergent
define private ptr @iris.json.create_format_specifier(ptr %"arguments[0].buffer_0", i64 %"arguments[0].buffer_1", i32 noundef %"arguments[1].kind", i64 noundef %"arguments[2].size_in_bytes") #0 {{
entry:
  %buffer = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %kind = alloca i32, align 4
  %size_in_bytes = alloca i64, align 8
  %specifier = alloca ptr, align 8
  %0 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 0
  store ptr %"arguments[0].buffer_0", ptr %0, align 8
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 1
  store i64 %"arguments[0].buffer_1", ptr %1, align 8
  store i32 %"arguments[1].kind", ptr %kind, align 4
  store i64 %"arguments[2].size_in_bytes", ptr %size_in_bytes, align 8
  %2 = load i32, ptr %kind, align 4
  %3 = load i64, ptr %size_in_bytes, align 8
  %4 = call ptr @iris.json.get_format_specifier(i32 noundef %2, i64 noundef %3)
  store ptr %4, ptr %specifier, align 8
  %5 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 0
  %6 = load ptr, ptr %5, align 8
  %7 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 1
  %8 = load i64, ptr %7, align 8
  %9 = load ptr, ptr %specifier, align 8
  call void @iris.json.write_format_specifier(ptr %6, i64 %8, ptr noundef %9)
  %10 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %buffer, i32 0, i32 0
  %11 = load ptr, ptr %10, align 8
  ret ptr %11
}}

; Function Attrs: convergent
define private ptr @iris.json.get_format_specifier(i32 noundef %"arguments[0].kind", i64 noundef %"arguments[1].size_in_bytes") #0 {{
entry:
  %kind = alloca i32, align 4
  %size_in_bytes = alloca i64, align 8
  store i32 %"arguments[0].kind", ptr %kind, align 4
  store i64 %"arguments[1].size_in_bytes", ptr %size_in_bytes, align 8
  %0 = load i32, ptr %kind, align 4
  %1 = icmp eq i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %if_s0_then, label %if_s1_else

if_s0_then:                                       ; preds = %entry
  %4 = load i64, ptr %size_in_bytes, align 8
  switch i64 %4, label %switch_case_default [
    i64 1, label %switch_case_i0_
    i64 2, label %switch_case_i1_
    i64 4, label %switch_case_i2_
  ]

if_s1_else:                                       ; preds = %entry
  %5 = load i32, ptr %kind, align 4
  %6 = icmp eq i32 %5, 1
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br i1 %8, label %if_s2_then, label %if_s3_else

if_s2_then:                                       ; preds = %if_s1_else
  %9 = load i64, ptr %size_in_bytes, align 8
  switch i64 %9, label %switch_case_default5 [
    i64 1, label %switch_case_i0_2
    i64 2, label %switch_case_i1_3
    i64 4, label %switch_case_i2_4
  ]

if_s3_else:                                       ; preds = %if_s1_else
  %10 = load i32, ptr %kind, align 4
  %11 = icmp eq i32 %10, 2
  %12 = zext i1 %11 to i8
  %13 = trunc i8 %12 to i1
  br i1 %13, label %if_s4_then, label %if_s5_after

if_s4_then:                                       ; preds = %if_s3_else
  ret ptr @global_9

if_s5_after:                                      ; preds = %if_s3_else
  ret ptr @global_10

switch_case_i0_:                                  ; preds = %if_s0_then
  ret ptr @global_1

switch_case_i1_:                                  ; preds = %if_s0_then
  ret ptr @global_2

switch_case_i2_:                                  ; preds = %if_s0_then
  ret ptr @global_3

switch_case_default:                              ; preds = %if_s0_then
  ret ptr @global_4

switch_case_i0_2:                                 ; preds = %if_s2_then
  ret ptr @global_5

switch_case_i1_3:                                 ; preds = %if_s2_then
  ret ptr @global_6

switch_case_i2_4:                                 ; preds = %if_s2_then
  ret ptr @global_7

switch_case_default5:                             ; preds = %if_s2_then
  ret ptr @global_8
}}

; Function Attrs: convergent
define private void @iris.json.write_format_specifier(ptr %"arguments[0].buffer_0", i64 %"arguments[0].buffer_1", ptr noundef %"arguments[1].specifier") #0 {{
entry:
  %buffer = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %specifier = alloca ptr, align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %characters = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %index = alloca i64, align 8
  %1 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 0
  store ptr %"arguments[0].buffer_0", ptr %1, align 8
  %2 = getelementptr inbounds {{ ptr, i64 }}, ptr %buffer, i32 0, i32 1
  store i64 %"arguments[0].buffer_1", ptr %2, align 8
  store ptr %"arguments[1].specifier", ptr %specifier, align 8
  %3 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %buffer, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %array_slice_element_pointer = getelementptr i8, ptr %4, i32 0
  store i8 37, ptr %array_slice_element_pointer, align 1
  %5 = load ptr, ptr %specifier, align 8
  br label %string_length_condition

string_length_condition:                          ; preds = %string_length_increment, %entry
  %string_length_index = phi i64 [ 0, %entry ], [ %string_length_next_index, %string_length_increment ]
  br label %string_length_load

string_length_load:                               ; preds = %string_length_condition
  %string_length_character_pointer = getelementptr i8, ptr %5, i64 %string_length_index
  %6 = load i8, ptr %string_length_character_pointer, align 1
  %string_length_is_null = icmp eq i8 %6, 0
  br i1 %string_length_is_null, label %string_length_end, label %string_length_increment

string_length_increment:                          ; preds = %string_length_load
  %string_length_next_index = add i64 %string_length_index, 1
  br label %string_length_condition

string_length_end:                                ; preds = %string_length_load
  %7 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %5, ptr %7, align 8
  %8 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 %string_length_index, ptr %8, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %characters, ptr align 8 %0, i64 16, i1 false)
  store i64 0, ptr %index, align 8
  br label %for_loop_condition

for_loop_condition:                               ; preds = %for_loop_update_index, %string_length_end
  %9 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %characters, i32 0, i32 1
  %10 = load i64, ptr %9, align 8
  %11 = load i64, ptr %index, align 8
  %12 = icmp ult i64 %11, %10
  %13 = zext i1 %12 to i8
  %14 = trunc i8 %13 to i1
  br i1 %14, label %for_loop_then, label %for_loop_after

for_loop_then:                                    ; preds = %for_loop_condition
  %15 = load i64, ptr %index, align 8
  %16 = add i64 1, %15
  %17 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %buffer, i32 0, i32 0
  %18 = load ptr, ptr %17, align 8
  %array_slice_element_pointer1 = getelementptr i8, ptr %18, i64 %16
  %19 = load i64, ptr %index, align 8
  %20 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %characters, i32 0, i32 0
  %21 = load ptr, ptr %20, align 8
  %array_slice_element_pointer2 = getelementptr i8, ptr %21, i64 %19
  %22 = load i8, ptr %array_slice_element_pointer2, align 1
  store i8 %22, ptr %array_slice_element_pointer1, align 1
)" R"(  br label %for_loop_update_index

for_loop_update_index:                            ; preds = %for_loop_then
  %23 = load i64, ptr %index, align 8
  %24 = add i64 %23, 1
  store i64 %24, ptr %index, align 8
  br label %for_loop_condition

for_loop_after:                                   ; preds = %for_loop_condition
  %25 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %characters, i32 0, i32 1
  %26 = load i64, ptr %25, align 8
  %27 = add i64 1, %26
  %28 = getelementptr inbounds nuw %struct.iris_builtin_Generic_array_slice, ptr %buffer, i32 0, i32 0
  %29 = load ptr, ptr %28, align 8
  %array_slice_element_pointer3 = getelementptr i8, ptr %29, i64 %27
  store i8 0, ptr %array_slice_element_pointer3, align 1
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__to_json__at__14337162453210386423(ptr noundef %"arguments[0].stream", ptr noundef %"arguments[1].value") #0 {{
entry:
  %0 = alloca %struct.iris_json_Write_stream, align 8
  %value = alloca ptr, align 8
  %format_specifier_buffer = alloca [16 x i8], align 1
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %format_specifier = alloca ptr, align 8
  %format_buffer = alloca [64 x i8], align 1
  %2 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  store ptr %"arguments[0].stream", ptr %2, align 8
  store ptr %"arguments[1].value", ptr %value, align 8
  call void @llvm.memset.p0.i64(ptr align 1 %format_specifier_buffer, i8 0, i64 16, i1 false)
  %data_pointer = getelementptr [16 x i8], ptr %format_specifier_buffer, i32 0, i32 0
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 0
  store ptr %data_pointer, ptr %3, align 8
  %4 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %1, i32 0, i32 1
  store i64 16, ptr %4, align 8
  %5 = getelementptr inbounds {{ ptr, i64 }}, ptr %1, i32 0, i32 0
  %6 = load ptr, ptr %5, align 8
  %7 = getelementptr inbounds {{ ptr, i64 }}, ptr %1, i32 0, i32 1
  %8 = load i64, ptr %7, align 8
  %9 = call ptr @iris.json.create_format_specifier(ptr %6, i64 %8, i32 noundef 0, i64 noundef 4)
  store ptr %9, ptr %format_specifier, align 8
  call void @llvm.memset.p0.i64(ptr align 1 %format_buffer, i8 0, i64 64, i1 false)
  %array_element_pointer = getelementptr [64 x i8], ptr %format_buffer, i32 0, i32 0
  %10 = load ptr, ptr %value, align 8
  %11 = load ptr, ptr %format_specifier, align 8
  %12 = load i32, ptr %10, align 4
  %13 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef %array_element_pointer, i64 noundef 64, ptr noundef %11, i32 noundef %12)
  %14 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %15 = load ptr, ptr %14, align 8
  call void %15(ptr noundef %format_buffer)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json.print_to_stderr(ptr noundef %"arguments[0].value") #0 {{
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = call ptr @__acrt_iob_func(i32 noundef 2)
  %1 = load ptr, ptr %value, align 8
  %2 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef @global_11, ptr noundef %1)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json__at__11944091517957075316(ptr noundef %"arguments[0].value") #0 {{
entry:
  %value = alloca ptr, align 8
  %stream = alloca %struct.iris_json_Write_stream, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  store ptr @iris.json.print_to_stderr, ptr %0, align 8
  %1 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  %3 = load ptr, ptr %value, align 8
  call void @iris.json__at__to_json__at__14337162453210386423(ptr noundef %2, ptr noundef %3)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json_difference__at__6754230003147186507(ptr noundef %"arguments[0].lhs", ptr noundef %"arguments[1].rhs") #0 {{
entry:
  %lhs = alloca ptr, align 8
  %rhs = alloca ptr, align 8
  store ptr %"arguments[0].lhs", ptr %lhs, align 8
  store ptr %"arguments[1].rhs", ptr %rhs, align 8
  %0 = call ptr @__acrt_iob_func(i32 noundef 2)
  %1 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef @global_12)
  %2 = load ptr, ptr %rhs, align 8
  call void @iris.json__at__print_json__at__11944091517957075316(ptr noundef %2)
  %3 = call ptr @__acrt_iob_func(i32 noundef 2)
  %4 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %3, ptr noundef @global_13)
  %5 = load ptr, ptr %lhs, align 8
  call void @iris.json__at__print_json__at__11944091517957075316(ptr noundef %5)
  %6 = call ptr @__acrt_iob_func(i32 noundef 2)
  %7 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %6, ptr noundef @global_14)
  %8 = call ptr @__acrt_iob_func(i32 noundef 2)
  %9 = call i32 @fflush(ptr noundef %8)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__to_json__at__8151882517873470480(ptr noundef %"arguments[0].stream", ptr noundef %"arguments[1].value") #0 {{
entry:
  %0 = alloca %struct.iris_json_Write_stream, align 8
  %value = alloca ptr, align 8
  %raw_value = alloca i32, align 4
  %named = alloca i8, align 1
  %buffer = alloca [16 x i8], align 1
  %1 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  store ptr %"arguments[0].stream", ptr %1, align 8
  store ptr %"arguments[1].value", ptr %value, align 8
  store i32 0, ptr %raw_value, align 4
  %2 = load ptr, ptr %value, align 8
  %3 = call i32 @memcpy_s(ptr noundef %raw_value, i64 noundef 4, ptr noundef %2, i64 noundef 4)
  store i8 0, ptr %named, align 1
  %4 = load i8, ptr %named, align 1
  %5 = icmp eq i8 %4, 0
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %logical_and_rhs, label %logical_and_end

if_s0_then:                                       ; preds = %logical_and_end
  %8 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %9 = load ptr, ptr %8, align 8
  call void %9(ptr noundef @global_15)
  %10 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %11 = load ptr, ptr %10, align 8
  call void %11(ptr noundef @global_16)
  %12 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %13 = load ptr, ptr %12, align 8
  call void %13(ptr noundef @global_17)
  store i8 1, ptr %named, align 1
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %logical_and_end
  %14 = load i8, ptr %named, align 1
  %15 = icmp eq i8 %14, 0
  %16 = zext i1 %15 to i8
  %17 = trunc i8 %16 to i1
  br i1 %17, label %logical_and_rhs3, label %logical_and_end4

logical_and_rhs:                                  ; preds = %entry
  %18 = load i32, ptr %raw_value, align 4
  %19 = icmp eq i32 %18, 0
  %20 = zext i1 %19 to i8
  %21 = trunc i8 %20 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %22 = phi i1 [ false, %entry ], [ %21, %logical_and_rhs ]
  %23 = zext i1 %22 to i8
  %24 = trunc i8 %23 to i1
  br i1 %24, label %if_s0_then, label %if_s1_after

if_s0_then1:                                      ; preds = %logical_and_end4
  %25 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %26 = load ptr, ptr %25, align 8
  call void %26(ptr noundef @global_18)
  %27 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %28 = load ptr, ptr %27, align 8
  call void %28(ptr noundef @global_19)
  %29 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %30 = load ptr, ptr %29, align 8
  call void %30(ptr noundef @global_20)
  store i8 1, ptr %named, align 1
  br label %if_s1_after2

if_s1_after2:                                     ; preds = %if_s0_then1, %logical_and_end4
  %31 = load i8, ptr %named, align 1
  %32 = icmp eq i8 %31, 0
  %33 = zext i1 %32 to i8
  %34 = trunc i8 %33 to i1
  br i1 %34, label %if_s0_then5, label %if_s1_after6

logical_and_rhs3:                                 ; preds = %if_s1_after
  %35 = load i32, ptr %raw_value, align 4
  %36 = icmp eq i32 %35, 1
  %37 = zext i1 %36 to i8
  %38 = trunc i8 %37 to i1
  br label %logical_and_end4

logical_and_end4:                                 ; preds = %logical_and_rhs3, %if_s1_after
  %39 = phi i1 [ false, %if_s1_after ], [ %38, %logical_and_rhs3 ]
  %40 = zext i1 %39 to i8
  %41 = trunc i8 %40 to i1
  br i1 %41, label %if_s0_then1, label %if_s1_after2

if_s0_then5:                                      ; preds = %if_s1_after2
  call void @llvm.memset.p0.i64(ptr align 1 %buffer, i8 0, i64 16, i1 false)
  %array_element_pointer = getelementptr [16 x i8], ptr %buffer, i32 0, i32 0
  %42 = load i32, ptr %raw_value, align 4
  %43 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef %array_element_pointer, i64 noundef 16, ptr noundef @global_21, i32 noundef %42)
  %44 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %45 = load ptr, ptr %44, align 8
  call void %45(ptr noundef %buffer)
  br label %if_s1_after6

if_s1_after6:                                     ; preds = %if_s0_then5, %if_s1_after2
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json__at__10499524753118937461(ptr noundef %"arguments[0].value") #0 {{
entry:
  %value = alloca ptr, align 8
  %stream = alloca %struct.iris_json_Write_stream, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  store ptr @iris.json.print_to_stderr, ptr %0, align 8
  %1 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  %3 = load ptr, ptr %value, align 8
  call void @iris.json__at__to_json__at__8151882517873470480(ptr noundef %2, ptr noundef %3)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json_difference__at__4582283641852142328(ptr noundef %"arguments[0].lhs", ptr noundef %"arguments[1].rhs") #0 {{
entry:
  %lhs = alloca ptr, align 8
  %rhs = alloca ptr, align 8
  store ptr %"arguments[0].lhs", ptr %lhs, align 8
  store ptr %"arguments[1].rhs", ptr %rhs, align 8
  %0 = call ptr @__acrt_iob_func(i32 noundef 2)
  %1 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef @global_22)
  %2 = load ptr, ptr %rhs, align 8
  call void @iris.json__at__print_json__at__10499524753118937461(ptr noundef %2)
  %3 = call ptr @__acrt_iob_func(i32 noundef 2)
  %4 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %3, ptr noundef @global_23)
  %5 = load ptr, ptr %lhs, align 8
  call void @iris.json__at__print_json__at__10499524753118937461(ptr noundef %5)
  %6 = call ptr @__acrt_iob_func(i32 noundef 2)
  %7 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %6, ptr noundef @global_24)
  %8 = call ptr @__acrt_iob_func(i32 noundef 2)
  %9 = call i32 @fflush(ptr noundef %8)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__to_json__at__7919454934508618499(ptr noundef %"arguments[0].stream", ptr noundef %"arguments[1].value") #0 {{
entry:
  %0 = alloca %struct.iris_json_Write_stream, align 8
  %value = alloca ptr, align 8
  %raw_value = alloca i32, align 4
  %named = alloca i8, align 1
  %buffer = alloca [16 x i8], align 1
  %1 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  store ptr %"arguments[0].stream", ptr %1, align 8
  store ptr %"arguments[1].value", ptr %value, align 8
  store i32 0, ptr %raw_value, align 4
  %2 = load ptr, ptr %value, align 8
  %3 = call i32 @memcpy_s(ptr noundef %raw_value, i64 noundef 4, ptr noundef %2, i64 noundef 4)
  store i8 0, ptr %named, align 1
  %4 = load i8, ptr %named, align 1
  %5 = icmp eq i8 %4, 0
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %logical_and_rhs, label %logical_and_end

if_s0_then:                                       ; preds = %logical_and_end
  %8 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %9 = load ptr, ptr %8, align 8
  call void %9(ptr noundef @global_25)
  %10 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %11 = load ptr, ptr %10, align 8
  call void %11(ptr noundef @global_26)
  %12 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %13 = load ptr, ptr %12, align 8
  call void %13(ptr noundef @global_27)
  store i8 1, ptr %named, align 1
  br label %if_s1_after

if_s1_after:                                      ; preds = %if_s0_then, %logical_and_end
  %14 = load i8, ptr %named, align 1
  %15 = icmp eq i8 %14, 0
  %16 = zext i1 %15 to i8
  %17 = trunc i8 %16 to i1
  br i1 %17, label %logical_and_rhs3, label %logical_and_end4

logical_and_rhs:                                  ; preds = %entry
  %18 = load i32, ptr %raw_value, align 4
  %19 = icmp eq i32 %18, 0
  %20 = zext i1 %19 to i8
  %21 = trunc i8 %20 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %22 = phi i1 [ false, %entry ], [ %21, %logical_and_rhs ]
  %23 = zext i1 %22 to i8
  %24 = trunc i8 %23 to i1
  br i1 %24, label %if_s0_then, label %if_s1_after

if_s0_then1:                                      ; preds = %logical_and_end4
  %25 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %26 = load ptr, ptr %25, align 8
  call void %26(ptr noundef @global_28)
  %27 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %28 = load ptr, ptr %27, align 8
  call void %28(ptr noundef @global_29)
  %29 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %30 = load ptr, ptr %29, align 8
  call void %30(ptr noundef @global_30)
  store i8 1, ptr %named, align 1
  br label %if_s1_after2

if_s1_after2:                                     ; preds = %if_s0_then1, %logical_and_end4
  %31 = load i8, ptr %named, align 1
  %32 = icmp eq i8 %31, 0
  %33 = zext i1 %32 to i8
  %34 = trunc i8 %33 to i1
  br i1 %34, label %logical_and_rhs7, label %logical_and_end8

logical_and_rhs3:                                 ; preds = %if_s1_after
  %35 = load i32, ptr %raw_value, align 4
  %36 = icmp eq i32 %35, 1
  %37 = zext i1 %36 to i8
  %38 = trunc i8 %37 to i1
  br label %logical_and_end4

logical_and_end4:                                 ; preds = %logical_and_rhs3, %if_s1_after
  %39 = phi i1 [ false, %if_s1_after ], [ %38, %logical_and_rhs3 ]
  %40 = zext i1 %39 to i8
  %41 = trunc i8 %40 to i1
  br i1 %41, label %if_s0_then1, label %if_s1_after2

if_s0_then5:                                      ; preds = %logical_and_end8
  %42 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %43 = load ptr, ptr %42, align 8
)" R"(  call void %43(ptr noundef @global_31)
  %44 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %45 = load ptr, ptr %44, align 8
  call void %45(ptr noundef @global_32)
  %46 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %47 = load ptr, ptr %46, align 8
  call void %47(ptr noundef @global_33)
  store i8 1, ptr %named, align 1
  br label %if_s1_after6

if_s1_after6:                                     ; preds = %if_s0_then5, %logical_and_end8
  %48 = load i8, ptr %named, align 1
  %49 = icmp eq i8 %48, 0
  %50 = zext i1 %49 to i8
  %51 = trunc i8 %50 to i1
  br i1 %51, label %if_s0_then9, label %if_s1_after10

logical_and_rhs7:                                 ; preds = %if_s1_after2
  %52 = load i32, ptr %raw_value, align 4
  %53 = icmp eq i32 %52, 2
  %54 = zext i1 %53 to i8
  %55 = trunc i8 %54 to i1
  br label %logical_and_end8

logical_and_end8:                                 ; preds = %logical_and_rhs7, %if_s1_after2
  %56 = phi i1 [ false, %if_s1_after2 ], [ %55, %logical_and_rhs7 ]
  %57 = zext i1 %56 to i8
  %58 = trunc i8 %57 to i1
  br i1 %58, label %if_s0_then5, label %if_s1_after6

if_s0_then9:                                      ; preds = %if_s1_after6
  call void @llvm.memset.p0.i64(ptr align 1 %buffer, i8 0, i64 16, i1 false)
  %array_element_pointer = getelementptr [16 x i8], ptr %buffer, i32 0, i32 0
  %59 = load i32, ptr %raw_value, align 4
  %60 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef %array_element_pointer, i64 noundef 16, ptr noundef @global_34, i32 noundef %59)
  %61 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %0, i32 0, i32 0
  %62 = load ptr, ptr %61, align 8
  call void %62(ptr noundef %buffer)
  br label %if_s1_after10

if_s1_after10:                                    ; preds = %if_s0_then9, %if_s1_after6
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json__at__4241145947900897466(ptr noundef %"arguments[0].value") #0 {{
entry:
  %value = alloca ptr, align 8
  %stream = alloca %struct.iris_json_Write_stream, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  store ptr @iris.json.print_to_stderr, ptr %0, align 8
  %1 = getelementptr inbounds %struct.iris_json_Write_stream, ptr %stream, i32 0, i32 0
  %2 = load ptr, ptr %1, align 8
  %3 = load ptr, ptr %value, align 8
  call void @iris.json__at__to_json__at__7919454934508618499(ptr noundef %2, ptr noundef %3)
  ret void
}}

; Function Attrs: convergent
define private void @iris.json__at__print_json_difference__at__6858653900143562679(ptr noundef %"arguments[0].lhs", ptr noundef %"arguments[1].rhs") #0 {{
entry:
  %lhs = alloca ptr, align 8
  %rhs = alloca ptr, align 8
  store ptr %"arguments[0].lhs", ptr %lhs, align 8
  store ptr %"arguments[1].rhs", ptr %rhs, align 8
  %0 = call ptr @__acrt_iob_func(i32 noundef 2)
  %1 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %0, ptr noundef @global_35)
  %2 = load ptr, ptr %rhs, align 8
  call void @iris.json__at__print_json__at__4241145947900897466(ptr noundef %2)
  %3 = call ptr @__acrt_iob_func(i32 noundef 2)
  %4 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %3, ptr noundef @global_36)
  %5 = load ptr, ptr %lhs, align 8
  call void @iris.json__at__print_json__at__4241145947900897466(ptr noundef %5)
  %6 = call ptr @__acrt_iob_func(i32 noundef 2)
  %7 = call i32 (ptr, ptr, ...) @fprintf(ptr noundef %6, ptr noundef @global_37)
  %8 = call ptr @__acrt_iob_func(i32 noundef 2)
  %9 = call i32 @fflush(ptr noundef %8)
  ret void
}}

; Function Attrs: convergent
declare void @iris_test_check(i1 noundef zeroext, ptr noundef, i64 noundef) #0

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #2

; Function Attrs: convergent
declare ptr @__acrt_iob_func(i32 noundef) #0

attributes #0 = {{ convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }}
attributes #1 = {{ nocallback nofree nounwind willreturn memory(argmem: readwrite) }}
attributes #2 = {{ nocallback nofree nounwind willreturn memory(argmem: write) }}
)", g_test_source_files_path.generic_string(), test_source_file_path.size() + 1, test_source_file_path);

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, {.is_test_mode = true});
  }

  TEST_CASE("Compile Type Kind", "[LLVM_IR]")
  {
    char const* const input_file = "type_kind.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @test_type_kind_run(i32 noundef %"arguments[0].parameter") #0 {
entry:
  %parameter = alloca i32, align 4
  %a = alloca i32, align 4
  store i32 %"arguments[0].parameter", ptr %parameter, align 4
  store i32 5, ptr %a, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Unary Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "unary_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Unary_expressions_My_struct = type { i32 }

; Function Attrs: convergent
define void @Unary_expressions_unary_operations(i32 noundef %"arguments[0].my_integer", i1 noundef zeroext %"arguments[1].my_boolean", i1 noundef zeroext %"arguments[2].my_c_boolean", ptr noundef %"arguments[3].my_struct") #0 {
entry:
  %my_integer = alloca i32, align 4
  %my_boolean = alloca i8, align 1
  %my_c_boolean = alloca i8, align 1
  %my_struct = alloca ptr, align 8
  %not_variable = alloca i8, align 1
  %bitwise_not_variable = alloca i32, align 4
  %minus_variable = alloca i32, align 4
  %my_mutable_integer = alloca i32, align 4
  %address_of_variable = alloca ptr, align 8
  %indirection_variable = alloca i32, align 4
  %not_c_variable = alloca i8, align 1
  %address_of_member = alloca ptr, align 8
  %minus_variable_2 = alloca float, align 4
  store i32 %"arguments[0].my_integer", ptr %my_integer, align 4
  %0 = zext i1 %"arguments[1].my_boolean" to i8
  store i8 %0, ptr %my_boolean, align 1
  %1 = zext i1 %"arguments[2].my_c_boolean" to i8
  store i8 %1, ptr %my_c_boolean, align 1
  store ptr %"arguments[3].my_struct", ptr %my_struct, align 8
  %2 = load i8, ptr %my_boolean, align 1
  %3 = icmp eq i8 %2, 0
  %4 = zext i1 %3 to i8
  store i8 %4, ptr %not_variable, align 1
  %5 = load i32, ptr %my_integer, align 4
  %6 = xor i32 %5, -1
  store i32 %6, ptr %bitwise_not_variable, align 4
  %7 = load i32, ptr %my_integer, align 4
  %8 = sub i32 0, %7
  store i32 %8, ptr %minus_variable, align 4
  store i32 1, ptr %my_mutable_integer, align 4
  store ptr %my_mutable_integer, ptr %address_of_variable, align 8
  %9 = load ptr, ptr %address_of_variable, align 8
  %10 = load i32, ptr %9, align 4
  store i32 %10, ptr %indirection_variable, align 4
  %11 = load i8, ptr %my_c_boolean, align 1
  %12 = icmp eq i8 %11, 0
  %13 = zext i1 %12 to i8
  store i8 %13, ptr %not_c_variable, align 1
  %14 = load ptr, ptr %my_struct, align 8
  %15 = getelementptr inbounds %struct.Unary_expressions_My_struct, ptr %14, i32 0, i32 0
  store ptr %15, ptr %address_of_member, align 8
  %16 = load i32, ptr %my_integer, align 4
  %17 = sitofp i32 %16 to float
  %18 = fneg float %17
  store float %18, ptr %minus_variable_2, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Logical Not And", "[LLVM_IR]")
  {
    char const* const input_file = "logical_not_and.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i1 @Logical_not_and_run(i1 noundef zeroext %"arguments[0].x", i1 noundef zeroext %"arguments[1].y") #0 {
entry:
  %x = alloca i8, align 1
  %y = alloca i8, align 1
  %0 = zext i1 %"arguments[0].x" to i8
  store i8 %0, ptr %x, align 1
  %1 = zext i1 %"arguments[1].y" to i8
  store i8 %1, ptr %y, align 1
  %2 = load i8, ptr %x, align 1
  %3 = icmp eq i8 %2, 0
  %4 = zext i1 %3 to i8
  %5 = trunc i8 %4 to i1
  br i1 %5, label %logical_and_rhs, label %logical_and_end

logical_and_rhs:                                  ; preds = %entry
  %6 = load i8, ptr %y, align 1
  %7 = trunc i8 %6 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %8 = phi i1 [ false, %entry ], [ %7, %logical_and_rhs ]
  %9 = zext i1 %8 to i8
  %10 = trunc i8 %9 to i1
  ret i1 %10
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Use Printf", "[LLVM_IR]")
  {
    char const* const input_file = "use_printf.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [24 x i8] c"Value: %d, pointer: %p\0A\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @Use_printf_run() #0 {
entry:
  %a = alloca i32, align 4
  store i32 1, ptr %a, align 4
  %0 = load i32, ptr %a, align 4
  %1 = call i32 (ptr, ...) @printf(ptr noundef @global_0, i32 noundef %0, ptr noundef %a)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Use Printf Variadic Promotions", "[LLVM_IR]")
  {
    char const* const input_file = "use_printf_variadic_promotions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [13 x i8] c"%f %d %u %d\0A\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @Use_printf_variadic_promotions_run() #0 {
entry:
  %f = alloca float, align 4
  %s = alloca i8, align 1
  %u = alloca i8, align 1
  %sh = alloca i16, align 2
  store float 1.500000e+00, ptr %f, align 4
  store i8 -2, ptr %s, align 1
  store i8 3, ptr %u, align 1
  store i16 4, ptr %sh, align 2
  %0 = load float, ptr %f, align 4
  %1 = fpext float %0 to double
  %2 = load i8, ptr %s, align 1
  %3 = sext i8 %2 to i32
  %4 = load i8, ptr %u, align 1
  %5 = zext i8 %4 to i32
  %6 = load i16, ptr %sh, align 2
  %7 = sext i16 %6 to i32
  %8 = call i32 (ptr, ...) @printf(ptr noundef @global_0, double noundef %1, i32 noundef %3, i32 noundef %5, i32 noundef %7)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Use Printf Variadic Promotions Indirection", "[LLVM_IR]")
  {
    char const* const input_file = "use_printf_variadic_promotions_indirection.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [4 x i8] c"%f\0A\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @Use_printf_variadic_promotions_indirection_run() #0 {
entry:
  %x = alloca float, align 4
  %y = alloca ptr, align 8
  store float 3.000000e+00, ptr %x, align 4
  store ptr %x, ptr %y, align 8
  %0 = load ptr, ptr %y, align 8
  %1 = load float, ptr %0, align 4
  %2 = fpext float %1 to double
  %3 = call i32 (ptr, ...) @printf(ptr noundef @global_0, double noundef %2)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Unique Name", "[LLVM_IR]")
  {
    char const* const input_file = "unique_name.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@my_unique_global = global i32 0

; Function Attrs: convergent
define void @my_unique_function() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Alias From Modules", "[LLVM_IR]")
  {
    char const* const input_file = "using_alias_from_modules.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Alias", parse_and_get_file_path(g_test_source_files_path / "using_alias.iris") },
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Alias_from_modules_use_alias(i32 noundef %"arguments[0].my_enum") #0 {
entry:
  %my_enum = alloca i32, align 4
  %a = alloca i32, align 4
  store i32 %"arguments[0].my_enum", ptr %my_enum, align 4
  store i32 10, ptr %a, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Alias", "[LLVM_IR]")
  {
    char const* const input_file = "using_alias.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Alias_use_alias(i64 noundef %"arguments[0].size", i32 noundef %"arguments[1].my_enum") #0 {
entry:
  %size = alloca i64, align 8
  %my_enum = alloca i32, align 4
  %a = alloca i32, align 4
  store i64 %"arguments[0].size", ptr %size, align 8
  store i32 %"arguments[1].my_enum", ptr %my_enum, align 4
  store i32 10, ptr %a, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Enum Flags", "[LLVM_IR]")
  {
    char const* const input_file = "using_enum_flags.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Enum_flags_use_enums(i32 noundef %"arguments[0].enum_argument") #0 {
entry:
  %enum_argument = alloca i32, align 4
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %c = alloca i32, align 4
  store i32 %"arguments[0].enum_argument", ptr %enum_argument, align 4
  store i32 3, ptr %a, align 4
  %0 = load i32, ptr %enum_argument, align 4
  %1 = and i32 %0, 1
  store i32 %1, ptr %b, align 4
  %2 = load i32, ptr %enum_argument, align 4
  %3 = xor i32 %2, 1
  store i32 %3, ptr %c, align 4
  %4 = load i32, ptr %a, align 4
  %5 = load i32, ptr %enum_argument, align 4
  %6 = icmp eq i32 %4, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br i1 %8, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  ret i32 0

if_s1_after:                                      ; preds = %entry
  %9 = load i32, ptr %b, align 4
  %10 = load i32, ptr %enum_argument, align 4
  %11 = icmp ne i32 %9, %10
  %12 = zext i1 %11 to i8
  %13 = trunc i8 %12 to i1
  br i1 %13, label %if_s0_then1, label %if_s1_after2

if_s0_then1:                                      ; preds = %if_s1_after
  ret i32 1

if_s1_after2:                                     ; preds = %if_s1_after
  %14 = load i32, ptr %enum_argument, align 4
  %15 = and i32 %14, 1
  %16 = icmp ugt i32 %15, 0
  %17 = zext i1 %16 to i8
  %18 = trunc i8 %17 to i1
  br i1 %18, label %if_s0_then3, label %if_s1_after4

if_s0_then3:                                      ; preds = %if_s1_after2
  ret i32 2

if_s1_after4:                                     ; preds = %if_s1_after2
  %19 = load i32, ptr %enum_argument, align 4
  %20 = and i32 %19, 2
  %21 = icmp ugt i32 %20, 0
  %22 = zext i1 %21 to i8
  %23 = trunc i8 %22 to i1
  br i1 %23, label %if_s0_then5, label %if_s1_after6

if_s0_then5:                                      ; preds = %if_s1_after4
  ret i32 3

if_s1_after6:                                     ; preds = %if_s1_after4
  %24 = load i32, ptr %enum_argument, align 4
  %25 = and i32 %24, 4
  %26 = icmp ugt i32 %25, 0
  %27 = zext i1 %26 to i8
  %28 = trunc i8 %27 to i1
  br i1 %28, label %if_s0_then7, label %if_s1_after8

if_s0_then7:                                      ; preds = %if_s1_after6
  ret i32 4

if_s1_after8:                                     ; preds = %if_s1_after6
  ret i32 5
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Enum Default Values", "[LLVM_IR]")
  {
    char const* const input_file = "using_enums_default_values.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Enums_default_values_use_enums() #0 {
entry:
  %v0 = alloca i32, align 4
  %v1 = alloca i32, align 4
  %v2 = alloca i32, align 4
  store i32 0, ptr %v0, align 4
  store i32 1, ptr %v1, align 4
  store i32 2, ptr %v2, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Enums Duplicate", "[LLVM_IR]")
  {
    char const* const input_file = "using_enums_duplicate.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Enums", parse_and_get_file_path(g_test_source_files_path / "using_enums.iris") },
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Enums_duplicate_use_enums() #0 {
entry:
  %v0 = alloca i32, align 4
  %v1 = alloca i32, align 4
  store i32 10, ptr %v0, align 4
  store i32 1, ptr %v1, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Enums From Modules", "[LLVM_IR]")
  {
    char const* const input_file = "using_enums_from_modules.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Enums", parse_and_get_file_path(g_test_source_files_path / "using_enums.iris") },
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Enums_from_modules_use_enums() #0 {
entry:
  %my_value = alloca i32, align 4
  store i32 1, ptr %my_value, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Enums", "[LLVM_IR]")
  {
    char const* const input_file = "using_enums.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Enums_use_enums(i32 noundef %"arguments[0].enum_argument") #0 {
entry:
  %enum_argument = alloca i32, align 4
  %my_value = alloca i32, align 4
  store i32 %"arguments[0].enum_argument", ptr %enum_argument, align 4
  store i32 1, ptr %my_value, align 4
  %0 = load i32, ptr %enum_argument, align 4
  switch i32 %0, label %switch_after [
    i32 0, label %switch_case_i0_
    i32 1, label %switch_case_i1_
    i32 4, label %switch_case_i2_
    i32 8, label %switch_case_i3_
    i32 10, label %switch_case_i4_
    i32 11, label %switch_case_i5_
  ]

switch_after:                                     ; preds = %entry
  ret i32 2

switch_case_i0_:                                  ; preds = %entry
  br label %switch_case_i1_

switch_case_i1_:                                  ; preds = %switch_case_i0_, %entry
  br label %switch_case_i2_

switch_case_i2_:                                  ; preds = %switch_case_i1_, %entry
  br label %switch_case_i3_

switch_case_i3_:                                  ; preds = %switch_case_i2_, %entry
  ret i32 0

switch_case_i4_:                                  ; preds = %entry
  br label %switch_case_i5_

switch_case_i5_:                                  ; preds = %switch_case_i4_, %entry
  ret i32 1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Function Constructors", "[LLVM_IR]")
  {
    char const* const input_file = "using_function_constructors.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @Function_constructor_run() #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca float, align 4
  %c = alloca i32, align 4
  %0 = call i32 @Function_constructor__at__add__at__17767816870030916945(i32 noundef 1, i32 noundef 2)
  store i32 %0, ptr %a, align 4
  %1 = call float @Function_constructor__at__add__at__13835038193234868660(float noundef 3.000000e+00, float noundef 4.000000e+00)
  store float %1, ptr %b, align 4
  %2 = call i32 @Function_constructor__at__add__at__17767816870030916945(i32 noundef 1, i32 noundef 2)
  store i32 %2, ptr %c, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Function_constructor__at__add__at__17767816870030916945(i32 noundef %"arguments[0].first", i32 noundef %"arguments[1].second") #0 {
entry:
  %first = alloca i32, align 4
  %second = alloca i32, align 4
  store i32 %"arguments[0].first", ptr %first, align 4
  store i32 %"arguments[1].second", ptr %second, align 4
  %0 = load i32, ptr %first, align 4
  %1 = load i32, ptr %second, align 4
  %2 = add i32 %0, %1
  ret i32 %2
}

; Function Attrs: convergent
define private float @Function_constructor__at__add__at__13835038193234868660(float noundef %"arguments[0].first", float noundef %"arguments[1].second") #0 {
entry:
  %first = alloca float, align 4
  %second = alloca float, align 4
  store float %"arguments[0].first", ptr %first, align 4
  store float %"arguments[1].second", ptr %second, align 4
  %0 = load float, ptr %first, align 4
  %1 = load float, ptr %second, align 4
  %2 = fadd float %0, %1
  ret float %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Global Variables", "[LLVM_IR]")
  {
    char const* const input_file = "using_global_variables.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "using_global_variables";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
#define MY_DEFINE 2.0f
float my_global = 0.0f;
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "my_module", header_module_file_path }
    };

    char const* const expected_llvm_ir = R"(
@my_global = external global float
@Global_variables_my_global_constant_0 = constant float 1.000000e+00
@Global_variables_my_global_constant_1 = constant float 1.000000e+00
@Global_variables_my_global_variable_0 = global float 1.000000e+00
@Global_variables_my_global_array = constant [3 x i32] [i32 1, i32 2, i32 3]

; Function Attrs: convergent
define void @Global_variables_use_global_variables(float noundef %"arguments[0].parameter") #0 {
entry:
  %parameter = alloca float, align 4
  %a = alloca float, align 4
  %b = alloca ptr, align 8
  %c = alloca float, align 4
  %d = alloca float, align 4
  %e = alloca float, align 4
  %f = alloca i32, align 4
  store float %"arguments[0].parameter", ptr %parameter, align 4
  %0 = load float, ptr @Global_variables_my_global_constant_0, align 4
  %1 = load float, ptr @Global_variables_my_global_constant_1, align 4
  %2 = fadd float %0, %1
  %3 = load float, ptr @Global_variables_my_global_variable_0, align 4
  %4 = fadd float %2, %3
  %5 = load float, ptr %parameter, align 4
  %6 = fadd float %4, %5
  store float %6, ptr %a, align 4
  store ptr @Global_variables_my_global_variable_0, ptr %b, align 8
  store float 2.000000e+00, ptr %c, align 4
  %7 = load float, ptr @my_global, align 4
  store float %7, ptr %d, align 4
  store float 1.000000e+00, ptr %e, align 4
  %8 = load i32, ptr getelementptr ([3 x i32], ptr @Global_variables_my_global_array, i32 0, i32 1), align 4
  store i32 %8, ptr %f, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Global Variables 2", "[LLVM_IR]")
  {
    char const* const input_file = "using_global_variables_2.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "using_global_variables_2";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
void foo();
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "my_module", header_module_file_path }
    };

    char const* const expected_llvm_ir = R"(
@Global_variables_2_my_global_array = constant [1 x ptr] [ptr @foo]
@Global_variables_2_my_global_array_2 = constant i32 1

; Function Attrs: convergent
declare void @foo() #0

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Global Struct Member Defaults", "[LLVM_IR]")
  {
    char const* const input_file = "global_struct_member_defaults.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Global_struct_member_defaults_provider", parse_and_get_file_path(g_test_source_files_path / "global_struct_member_defaults_provider.iris") }
    };

    char const* const expected_llvm_ir = R"(
%struct.Global_struct_member_defaults_Rules = type { i32, i64, i8 }
%struct.Global_struct_member_defaults_provider_Unit = type { float, i32 }
%struct.Global_struct_member_defaults_Outer = type { i32, %struct.Global_struct_member_defaults_Rules }

@Global_struct_member_defaults_constant_braces = constant %struct.Global_struct_member_defaults_Rules { i32 16, i64 5000000, i8 1 }
@Global_struct_member_defaults_constant_partial = constant %struct.Global_struct_member_defaults_Rules { i32 3, i64 5000000, i8 1 }
@Global_struct_member_defaults_constant_zero = constant %struct.Global_struct_member_defaults_Rules zeroinitializer
@Global_struct_member_defaults_mutable_braces = global %struct.Global_struct_member_defaults_Rules { i32 16, i64 5000000, i8 1 }
@Global_struct_member_defaults_mutable_partial = global %struct.Global_struct_member_defaults_Rules { i32 3, i64 5000000, i8 1 }
@Global_struct_member_defaults_mutable_zero = global %struct.Global_struct_member_defaults_Rules zeroinitializer
@Global_struct_member_defaults_provider_default_speed = external constant float
@Global_struct_member_defaults_imported_braces = constant %struct.Global_struct_member_defaults_provider_Unit { float 3.000000e+01, i32 2 }
@Global_struct_member_defaults_nested_braces = constant %struct.Global_struct_member_defaults_Outer { i32 1, %struct.Global_struct_member_defaults_Rules { i32 8, i64 5000000, i8 1 } }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Default Enum Through Alias", "[LLVM_IR]")
  {
    char const* const input_file = "default_enum_through_alias.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Default_enum_through_alias_enum", parse_and_get_file_path(g_test_source_files_path / "default_enum_through_alias_enum.iris") },
        { "Default_enum_through_alias_struct", parse_and_get_file_path(g_test_source_files_path / "default_enum_through_alias_struct.iris") }
    };

    char const* const expected_llvm_ir = R"(
%struct.Default_enum_through_alias_struct_Runner = type { i64, [4 x i64], %struct.Default_enum_through_alias_struct_Gesture, float }
%struct.Default_enum_through_alias_struct_Gesture = type { i32, i32, i32 }
%struct.Default_enum_through_alias_Driver = type { %struct.Default_enum_through_alias_struct_Runner }

; Function Attrs: convergent
define private void @Default_enum_through_alias_reset(ptr noundef %"arguments[0].driver", ptr noundef %"arguments[1].enum_module") #0 {
entry:
  %driver = alloca ptr, align 8
  %enum_module = alloca ptr, align 8
  %runner = alloca %struct.Default_enum_through_alias_struct_Runner, align 8
  store ptr %"arguments[0].driver", ptr %driver, align 8
  store ptr %"arguments[1].enum_module", ptr %enum_module, align 8
  %0 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %runner, i32 0, i32 0
  store i64 0, ptr %0, align 8
  %1 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %runner, i32 0, i32 1
  call void @llvm.memset.p0.i64(ptr align 8 %1, i8 0, i64 32, i1 false)
  %2 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %runner, i32 0, i32 2
  %3 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %2, i32 0, i32 0
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %2, i32 0, i32 1
  store i32 3, ptr %4, align 4
  %5 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %2, i32 0, i32 2
  store i32 0, ptr %5, align 4
  %6 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %runner, i32 0, i32 3
  store float 0.000000e+00, ptr %6, align 4
  %7 = load ptr, ptr %driver, align 8
  %8 = getelementptr inbounds %struct.Default_enum_through_alias_Driver, ptr %7, i32 0, i32 0
  %9 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %8, i32 0, i32 0
  store i64 0, ptr %9, align 8
  %10 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %8, i32 0, i32 1
  call void @llvm.memset.p0.i64(ptr align 8 %10, i8 0, i64 32, i1 false)
  %11 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %8, i32 0, i32 2
  %12 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %11, i32 0, i32 0
  store i32 0, ptr %12, align 4
  %13 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %11, i32 0, i32 1
  store i32 3, ptr %13, align 4
  %14 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Gesture, ptr %11, i32 0, i32 2
  store i32 0, ptr %14, align 4
  %15 = getelementptr inbounds %struct.Default_enum_through_alias_struct_Runner, ptr %8, i32 0, i32 3
  store float 0.000000e+00, ptr %15, align 4
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Derived Global Constants", "[LLVM_IR]")
  {
    char const* const input_file = "derived_global_constants.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Derived_global_constants_provider", parse_and_get_file_path(g_test_source_files_path / "derived_global_constants_provider.iris") }
    };

    char const* const expected_llvm_ir = R"(
@Derived_global_constants_provider_meters_per_foot = external constant float
@Derived_global_constants_provider_feet_per_mile = external constant i32
@Derived_global_constants_meters_per_foot = constant float 0x3FD381D7E0000000
@Derived_global_constants_seconds_per_round = constant float 6.000000e+00
@Derived_global_constants_five_feet_in_meters = constant float 0x3FF8624DE0000000
@Derived_global_constants_speed_30_meters_per_second = constant float 0x3FF8624DE0000000
@Derived_global_constants_meters_per_round = constant float 0x4019381D80000000
@Derived_global_constants_negative_meters_per_foot = constant float 0xBFD381D7E0000000
@Derived_global_constants_rounds_per_minute = constant i32 10
@Derived_global_constants_rounds_per_two_minutes = constant i32 20
@Derived_global_constants_half_a_mile_in_feet = constant i32 2640
@Derived_global_constants_ten_feet_in_meters = constant float 0x4008624DE0000000
@Derived_global_constants_alias_of_five_feet = constant float 0x3FF8624DE0000000
@Derived_global_constants_imported_meters_per_foot = constant float 0x3FD381D7E0000000
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Indirect Global Constant", "[LLVM_IR]")
  {
    char const* const input_file = "indirect_global_constant.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "Indirect_global_constant_holder", parse_and_get_file_path(g_test_source_files_path / "indirect_global_constant_holder.iris") },
        { "Indirect_global_constant_provider", parse_and_get_file_path(g_test_source_files_path / "indirect_global_constant_provider.iris") }
    };

    char const* const expected_llvm_ir = R"(
%struct.Indirect_global_constant_holder_Unit = type { float }

@Indirect_global_constant_provider_speed_30_meters_per_second = external constant float

; Function Attrs: convergent
define float @Indirect_global_constant_use_default() #0 {
entry:
  %unit = alloca %struct.Indirect_global_constant_holder_Unit, align 4
  %0 = load float, ptr @Indirect_global_constant_provider_speed_30_meters_per_second, align 4
  %1 = getelementptr inbounds %struct.Indirect_global_constant_holder_Unit, ptr %unit, i32 0, i32 0
  store float %0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.Indirect_global_constant_holder_Unit, ptr %unit, i32 0, i32 0
  %3 = load float, ptr %2, align 4
  ret float %3
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Structs", "[LLVM_IR]")
  {
    char const* const input_file = "using_structs.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Structs_My_struct = type { i32, i32 }
%struct.Structs_My_struct_2 = type { %struct.Structs_My_struct, %struct.Structs_My_struct, %struct.Structs_My_struct }
%struct.Structs_My_struct_3 = type { i32, %union.Structs_My_Union }
%union.Structs_My_Union = type { %struct.Structs_My_struct_2 }

@Structs_g_v0 = constant %struct.Structs_My_struct { i32 0, i32 1 }

; Function Attrs: convergent
define void @Structs_use_structs(i64 noundef %"arguments[0].my_struct") #0 {
entry:
  %0 = alloca %struct.Structs_My_struct, align 4
  %a = alloca i32, align 4
  %instance_0 = alloca %struct.Structs_My_struct, align 4
  %instance_1 = alloca %struct.Structs_My_struct, align 4
  %instance_2 = alloca %struct.Structs_My_struct_2, align 4
  %instance_3 = alloca %struct.Structs_My_struct_2, align 4
  %nested_b_a = alloca i32, align 4
  %instance_4 = alloca %struct.Structs_My_struct, align 4
  %1 = alloca %struct.Structs_My_struct, align 4
  %2 = alloca %struct.Structs_My_struct, align 4
  %3 = alloca %struct.Structs_My_struct, align 4
  %instance_5 = alloca %struct.Structs_My_struct, align 4
  %instance_6 = alloca %struct.Structs_My_struct_3, align 4
  %4 = alloca %struct.Structs_My_struct, align 4
  %5 = alloca %union.Structs_My_Union, align 4
  %6 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 0
  store i64 %"arguments[0].my_struct", ptr %6, align 4
  %7 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 0
  %8 = load i32, ptr %7, align 4
  store i32 %8, ptr %a, align 4
  %9 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_0, i32 0, i32 0
  store i32 1, ptr %9, align 4
  %10 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_0, i32 0, i32 1
  store i32 2, ptr %10, align 4
  %11 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_1, i32 0, i32 0
  store i32 1, ptr %11, align 4
  %12 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_1, i32 0, i32 1
  store i32 3, ptr %12, align 4
  %13 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_2, i32 0, i32 0
  %14 = getelementptr inbounds %struct.Structs_My_struct, ptr %13, i32 0, i32 0
  store i32 1, ptr %14, align 4
  %15 = getelementptr inbounds %struct.Structs_My_struct, ptr %13, i32 0, i32 1
  store i32 2, ptr %15, align 4
  %16 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_2, i32 0, i32 1
  %17 = getelementptr inbounds %struct.Structs_My_struct, ptr %16, i32 0, i32 0
  store i32 2, ptr %17, align 4
  %18 = getelementptr inbounds %struct.Structs_My_struct, ptr %16, i32 0, i32 1
  store i32 2, ptr %18, align 4
  %19 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_2, i32 0, i32 2
  %20 = getelementptr inbounds %struct.Structs_My_struct, ptr %19, i32 0, i32 0
  store i32 3, ptr %20, align 4
  %21 = getelementptr inbounds %struct.Structs_My_struct, ptr %19, i32 0, i32 1
  store i32 4, ptr %21, align 4
  %22 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_3, i32 0, i32 0
  %23 = getelementptr inbounds %struct.Structs_My_struct, ptr %22, i32 0, i32 0
  store i32 1, ptr %23, align 4
  %24 = getelementptr inbounds %struct.Structs_My_struct, ptr %22, i32 0, i32 1
  store i32 2, ptr %24, align 4
  %25 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_3, i32 0, i32 1
  %26 = getelementptr inbounds %struct.Structs_My_struct, ptr %25, i32 0, i32 0
  store i32 1, ptr %26, align 4
  %27 = getelementptr inbounds %struct.Structs_My_struct, ptr %25, i32 0, i32 1
  store i32 2, ptr %27, align 4
  %28 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_3, i32 0, i32 2
  %29 = getelementptr inbounds %struct.Structs_My_struct, ptr %28, i32 0, i32 0
  store i32 0, ptr %29, align 4
  %30 = getelementptr inbounds %struct.Structs_My_struct, ptr %28, i32 0, i32 1
  store i32 1, ptr %30, align 4
  %31 = getelementptr inbounds %struct.Structs_My_struct_2, ptr %instance_3, i32 0, i32 1
  %32 = getelementptr inbounds %struct.Structs_My_struct, ptr %31, i32 0, i32 0
  %33 = load i32, ptr %32, align 4
  store i32 %33, ptr %nested_b_a, align 4
  %34 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_4, i32 0, i32 0
  store i32 1, ptr %34, align 4
  %35 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_4, i32 0, i32 1
  store i32 2, ptr %35, align 4
  %36 = getelementptr inbounds %struct.Structs_My_struct, ptr %1, i32 0, i32 0
  store i32 10, ptr %36, align 4
  %37 = getelementptr inbounds %struct.Structs_My_struct, ptr %1, i32 0, i32 1
  store i32 11, ptr %37, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_4, ptr align 4 %1, i64 8, i1 false)
  %38 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_4, i32 0, i32 0
  %39 = getelementptr inbounds %struct.Structs_My_struct, ptr %instance_4, i32 0, i32 0
  store i32 0, ptr %39, align 4
  %40 = getelementptr inbounds %struct.Structs_My_struct, ptr %2, i32 0, i32 0
  store i32 1, ptr %40, align 4
  %41 = getelementptr inbounds %struct.Structs_My_struct, ptr %2, i32 0, i32 1
  store i32 2, ptr %41, align 4
  %42 = getelementptr inbounds %struct.Structs_My_struct, ptr %2, i32 0, i32 0
  %43 = load i64, ptr %42, align 4
  call void @Structs_pass_struct(i64 noundef %43)
  %44 = call i64 @Structs_return_struct()
  %45 = getelementptr inbounds %struct.Structs_My_struct, ptr %3, i32 0, i32 0
  store i64 %44, ptr %45, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_5, ptr align 4 %3, i64 8, i1 false)
  %46 = getelementptr inbounds %struct.Structs_My_struct_3, ptr %instance_6, i32 0, i32 0
  store i32 4, ptr %46, align 4
  %47 = getelementptr inbounds %struct.Structs_My_struct_3, ptr %instance_6, i32 0, i32 1
  %48 = getelementptr inbounds %struct.Structs_My_struct, ptr %4, i32 0, i32 0
  store i32 1, ptr %48, align 4
  %49 = getelementptr inbounds %struct.Structs_My_struct, ptr %4, i32 0, i32 1
  store i32 2, ptr %49, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %5, ptr align 4 %4, i64 8, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %47, ptr align 4 %5, i64 24, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @Structs_pass_struct(i64 noundef %"arguments[0].my_struct") #0 {
entry:
  %0 = alloca %struct.Structs_My_struct, align 4
  %1 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 0
  store i64 %"arguments[0].my_struct", ptr %1, align 4
  ret void
}

; Function Attrs: convergent
define private i64 @Structs_return_struct() #0 {
entry:
  %0 = alloca %struct.Structs_My_struct, align 4
  %1 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 0
  store i32 1, ptr %1, align 4
  %2 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 1
  store i32 2, ptr %2, align 4
  %3 = getelementptr inbounds %struct.Structs_My_struct, ptr %0, i32 0, i32 0
  %4 = load i64, ptr %3, align 4
  ret i64 %4
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Type Constructors", "[LLVM_IR]")
  {
    char const* const input_file = "using_type_constructors.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Type_constructor__at__Dynamic_array__at__1921096279545076101 = type { ptr, i64 }
%struct.Type_constructor__at__Dynamic_array__at__8796008789442667680 = type { ptr, i64 }
%struct.Type_constructor_My_struct = type { %struct.Type_constructor__at__Dynamic_array__at__3539455473560753142 }
%struct.Type_constructor__at__Dynamic_array__at__3539455473560753142 = type { ptr, i64 }
%struct.Type_constructor__at__Dynamic_array__at__3231833810743882593 = type { ptr, i64 }

; Function Attrs: convergent
define private void @Type_constructor_run(ptr %"arguments[0].instance_0_0", i64 %"arguments[0].instance_0_1") #0 {
entry:
  %instance_0 = alloca %struct.Type_constructor__at__Dynamic_array__at__1921096279545076101, align 8
  %instance_1 = alloca %struct.Type_constructor__at__Dynamic_array__at__8796008789442667680, align 8
  %instance_2 = alloca %struct.Type_constructor_My_struct, align 8
  %instance_3 = alloca %struct.Type_constructor__at__Dynamic_array__at__3231833810743882593, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %instance_0, i32 0, i32 0
  store ptr %"arguments[0].instance_0_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %instance_0, i32 0, i32 1
  store i64 %"arguments[0].instance_0_1", ptr %1, align 8
  %2 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__8796008789442667680, ptr %instance_1, i32 0, i32 0
  store ptr null, ptr %2, align 8
  %3 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__8796008789442667680, ptr %instance_1, i32 0, i32 1
  store i64 0, ptr %3, align 8
  %4 = getelementptr inbounds %struct.Type_constructor_My_struct, ptr %instance_2, i32 0, i32 0
  %5 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__3539455473560753142, ptr %4, i32 0, i32 0
  store ptr null, ptr %5, align 8
  %6 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__3539455473560753142, ptr %4, i32 0, i32 1
  store i64 0, ptr %6, align 8
  %7 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__3231833810743882593, ptr %instance_3, i32 0, i32 0
  store ptr null, ptr %7, align 8
  %8 = getelementptr inbounds %struct.Type_constructor__at__Dynamic_array__at__3231833810743882593, ptr %instance_3, i32 0, i32 1
  store i64 0, ptr %8, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Type Constructors 2", "[LLVM_IR]")
  {
    char const* const input_file = "using_type_constructors_2.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533 = type { float, float, float }

; Function Attrs: convergent
define { <2 x float>, float } @Using_type_constructors_2_get_one() #0 {
entry:
  %0 = alloca %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, align 4
  %1 = getelementptr inbounds %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, ptr %0, i32 0, i32 0
  store float 1.000000e+00, ptr %1, align 4
  %2 = getelementptr inbounds %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, ptr %0, i32 0, i32 1
  store float 1.000000e+00, ptr %2, align 4
  %3 = getelementptr inbounds %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, ptr %0, i32 0, i32 2
  store float 1.000000e+00, ptr %3, align 4
  %4 = load { <2 x float>, float }, ptr %0, align 4
  ret { <2 x float>, float } %4
}

; Function Attrs: convergent
define void @Using_type_constructors_2_use(<2 x float> %"arguments[0].value_0", float %"arguments[0].value_1") #0 {
entry:
  %value = alloca %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, align 4
  %x = alloca float, align 4
  %0 = getelementptr inbounds { <2 x float>, float }, ptr %value, i32 0, i32 0
  store <2 x float> %"arguments[0].value_0", ptr %0, align 4
  %1 = getelementptr inbounds { <2 x float>, float }, ptr %value, i32 0, i32 1
  store float %"arguments[0].value_1", ptr %1, align 4
  %2 = getelementptr inbounds %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, ptr %value, i32 0, i32 0
  %3 = load float, ptr %2, align 4
  store float %3, ptr %x, align 4
  ret void
}

; Function Attrs: convergent
define void @Using_type_constructors_2_use_pointer(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  %x = alloca float, align 4
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = load ptr, ptr %value, align 8
  %1 = getelementptr inbounds %struct.Using_type_constructors_2__at__Vector3__at__3391670476965196533, ptr %0, i32 0, i32 0
  %2 = load float, ptr %1, align 4
  store float %2, ptr %x, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Type Constructors 3", "[LLVM_IR]")
  {
    char const* const input_file = "using_type_constructors_3.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Using_type_constructors_2", parse_and_get_file_path(g_test_source_files_path / "using_type_constructors_2.iris") },
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define void @Using_type_constructors_3_run() #0 {
entry:
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Using Unions", "[LLVM_IR]")
  {
    char const* const input_file = "using_unions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    // TODO currently Unions_g_v5 is zero initialized (which it shouldn't)
    char const* const expected_llvm_ir = R"(
%union.Unions_My_union = type { i32 }
%union.Unions_My_union_2 = type { i64 }
%union.Unions_My_union_3 = type { i64 }
%union.Unions_My_union_4 = type { %struct.Unions_Big_struct }
%struct.Unions_Big_struct = type { i64, i64, i64, i64 }
%struct.Unions_My_struct = type { i32 }

@Unions_g_v0 = constant %union.Unions_My_union zeroinitializer
@Unions_g_v1 = constant %union.Unions_My_union_2 { i64 1 }
@Unions_g_v2 = constant %union.Unions_My_union_2 { i64 2 }
@Unions_g_v3 = constant %union.Unions_My_union_3 { i64 3 }
@Unions_g_v4 = constant %union.Unions_My_union_3 { i64 4 }
@Unions_g_v5 = constant %union.Unions_My_union_4 zeroinitializer
@Unions_g_v6 = constant %union.Unions_My_union_4 { %struct.Unions_Big_struct { i64 6, i64 7, i64 8, i64 9 } }

; Function Attrs: convergent
define void @Unions_use_unions(i32 noundef %"arguments[0].my_union", i32 noundef %"arguments[1].my_union_tag") #0 {
entry:
  %0 = alloca %union.Unions_My_union, align 4
  %my_union_tag = alloca i32, align 4
  %a = alloca i32, align 4
  %b = alloca float, align 4
  %instance_0 = alloca %union.Unions_My_union, align 4
  %instance_1 = alloca %union.Unions_My_union, align 4
  %instance_2 = alloca %union.Unions_My_union_2, align 8
  %instance_3 = alloca %union.Unions_My_union_2, align 8
  %instance_4 = alloca %union.Unions_My_union_3, align 8
  %1 = alloca %struct.Unions_My_struct, align 4
  %instance_5 = alloca %union.Unions_My_union_3, align 8
  %2 = alloca %struct.Unions_My_struct, align 4
  %instance_6 = alloca %union.Unions_My_union_3, align 8
  %nested_b_a = alloca i32, align 4
  %instance_7 = alloca %union.Unions_My_union, align 4
  %3 = alloca %union.Unions_My_union, align 4
  %4 = alloca %union.Unions_My_union, align 4
  %5 = alloca %union.Unions_My_union, align 4
  %instance_8 = alloca %union.Unions_My_union, align 4
  %instance_9 = alloca %union.Unions_My_union, align 4
  %6 = getelementptr inbounds %union.Unions_My_union, ptr %0, i32 0, i32 0
  store i32 %"arguments[0].my_union", ptr %6, align 4
  store i32 %"arguments[1].my_union_tag", ptr %my_union_tag, align 4
  %7 = load i32, ptr %my_union_tag, align 4
  %8 = icmp eq i32 %7, 0
  %9 = zext i1 %8 to i8
  %10 = trunc i8 %9 to i1
  br i1 %10, label %if_s0_then, label %if_s1_else

if_s0_then:                                       ; preds = %entry
  %11 = getelementptr inbounds %union.Unions_My_union, ptr %0, i32 0, i32 0
  %12 = load i32, ptr %11, align 4
  store i32 %12, ptr %a, align 4
  br label %if_s3_after

if_s1_else:                                       ; preds = %entry
  %13 = load i32, ptr %my_union_tag, align 4
  %14 = icmp eq i32 %13, 1
  %15 = zext i1 %14 to i8
  %16 = trunc i8 %15 to i1
  br i1 %16, label %if_s2_then, label %if_s3_after

if_s2_then:                                       ; preds = %if_s1_else
  %17 = getelementptr inbounds %union.Unions_My_union, ptr %0, i32 0, i32 0
  %18 = load float, ptr %17, align 4
  store float %18, ptr %b, align 4
  br label %if_s3_after

if_s3_after:                                      ; preds = %if_s2_then, %if_s1_else, %if_s0_then
  store i32 2, ptr %instance_0, align 4
  store float 3.000000e+00, ptr %instance_1, align 4
  store i32 2, ptr %instance_2, align 4
  store i64 3, ptr %instance_3, align 8
  store i64 3, ptr %instance_4, align 8
  %19 = getelementptr inbounds %struct.Unions_My_struct, ptr %1, i32 0, i32 0
  store i32 1, ptr %19, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_5, ptr align 4 %1, i64 4, i1 false)
  %20 = getelementptr inbounds %struct.Unions_My_struct, ptr %2, i32 0, i32 0
  store i32 2, ptr %20, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_6, ptr align 4 %2, i64 4, i1 false)
  %21 = getelementptr inbounds %union.Unions_My_union_3, ptr %instance_6, i32 0, i32 0
  %22 = getelementptr inbounds %struct.Unions_My_struct, ptr %21, i32 0, i32 0
  %23 = load i32, ptr %22, align 4
  store i32 %23, ptr %nested_b_a, align 4
  store i32 1, ptr %instance_7, align 4
  store i32 2, ptr %3, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_7, ptr align 4 %3, i64 4, i1 false)
  store i32 4, ptr %4, align 4
  %24 = getelementptr inbounds %union.Unions_My_union, ptr %4, i32 0, i32 0
  %25 = load i32, ptr %24, align 4
  call void @Unions_pass_union(i32 noundef %25)
  %26 = call i32 @Unions_return_union()
  %27 = getelementptr inbounds %union.Unions_My_union, ptr %5, i32 0, i32 0
  store i32 %26, ptr %27, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance_8, ptr align 4 %5, i64 4, i1 false)
  call void @llvm.memset.p0.i64(ptr align 4 %instance_9, i8 0, i64 4, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @Unions_pass_union(i32 noundef %"arguments[0].my_union") #0 {
entry:
  %0 = alloca %union.Unions_My_union, align 4
  %1 = getelementptr inbounds %union.Unions_My_union, ptr %0, i32 0, i32 0
  store i32 %"arguments[0].my_union", ptr %1, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Unions_return_union() #0 {
entry:
  %0 = alloca %union.Unions_My_union, align 4
  store float 1.000000e+01, ptr %0, align 4
  %1 = getelementptr inbounds %union.Unions_My_union, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 4
  ret i32 %2
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #2

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Variables", "[LLVM_IR]")
  {
    char const* const input_file = "variables.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Variables_main() #0 {
entry:
  %my_constant_variable = alloca i32, align 4
  %my_mutable_variable = alloca i32, align 4
  store i32 1, ptr %my_constant_variable, align 4
  store i32 2, ptr %my_mutable_variable, align 4
  store i32 3, ptr %my_mutable_variable, align 4
  ret i32 0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile While Loop Expressions", "[LLVM_IR]")
  {
    char const* const input_file = "while_loop_expressions.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "c.stdio", import_c_header_and_get_file_path("c.stdio", "stdio.h") }
    };

    char const* const expected_llvm_ir = R"(
@global_0 = internal constant [3 x i8] c"%d\00"

; Function Attrs: convergent
declare i32 @printf(ptr noundef, ...) #0

; Function Attrs: convergent
define void @While_loop_expressions_run_while_loops(i32 noundef %"arguments[0].size") #0 {
entry:
  %size = alloca i32, align 4
  %index = alloca i32, align 4
  %index1 = alloca i32, align 4
  %c_boolean = alloca i8, align 1
  store i32 %"arguments[0].size", ptr %size, align 4
  store i32 0, ptr %index, align 4
  br label %while_loop_condition

while_loop_condition:                             ; preds = %while_loop_then, %entry
  %0 = load i32, ptr %index, align 4
  %1 = load i32, ptr %size, align 4
  %2 = icmp slt i32 %0, %1
  %3 = zext i1 %2 to i8
  %4 = trunc i8 %3 to i1
  br i1 %4, label %while_loop_then, label %while_loop_after

while_loop_then:                                  ; preds = %while_loop_condition
  %5 = load i32, ptr %index, align 4
  call void @While_loop_expressions_print_integer(i32 noundef %5)
  %6 = load i32, ptr %index, align 4
  %7 = add i32 %6, 1
  store i32 %7, ptr %index, align 4
  br label %while_loop_condition

while_loop_after:                                 ; preds = %while_loop_condition
  store i32 0, ptr %index1, align 4
  br label %while_loop_condition2

while_loop_condition2:                            ; preds = %if_s1_after6, %if_s0_then, %while_loop_after
  %8 = load i32, ptr %index1, align 4
  %9 = load i32, ptr %size, align 4
  %10 = icmp slt i32 %8, %9
  %11 = zext i1 %10 to i8
  %12 = trunc i8 %11 to i1
  br i1 %12, label %while_loop_then3, label %while_loop_after4

while_loop_then3:                                 ; preds = %while_loop_condition2
  %13 = load i32, ptr %index1, align 4
  %14 = srem i32 %13, 2
  %15 = icmp eq i32 %14, 0
  %16 = zext i1 %15 to i8
  %17 = trunc i8 %16 to i1
  br i1 %17, label %if_s0_then, label %if_s1_after

while_loop_after4:                                ; preds = %if_s0_then5, %while_loop_condition2
  store i8 1, ptr %c_boolean, align 1
  br label %while_loop_condition7

if_s0_then:                                       ; preds = %while_loop_then3
  br label %while_loop_condition2

if_s1_after:                                      ; preds = %while_loop_then3
  %18 = load i32, ptr %index1, align 4
  %19 = icmp sgt i32 %18, 5
  %20 = zext i1 %19 to i8
  %21 = trunc i8 %20 to i1
  br i1 %21, label %if_s0_then5, label %if_s1_after6

if_s0_then5:                                      ; preds = %if_s1_after
  br label %while_loop_after4

if_s1_after6:                                     ; preds = %if_s1_after
  %22 = load i32, ptr %index1, align 4
  call void @While_loop_expressions_print_integer(i32 noundef %22)
  %23 = load i32, ptr %index1, align 4
  %24 = add i32 %23, 1
  store i32 %24, ptr %index1, align 4
  br label %while_loop_condition2

while_loop_condition7:                            ; preds = %while_loop_then8, %while_loop_after4
  %25 = load i8, ptr %c_boolean, align 1
  %26 = trunc i8 %25 to i1
  br i1 %26, label %while_loop_then8, label %while_loop_after9

while_loop_then8:                                 ; preds = %while_loop_condition7
  store i8 0, ptr %c_boolean, align 1
  br label %while_loop_condition7

while_loop_after9:                                ; preds = %while_loop_condition7
  ret void
}

; Function Attrs: convergent
define private void @While_loop_expressions_print_integer(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = call i32 (ptr, ...) @printf(ptr noundef @global_0, i32 noundef %0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // Only slices, views, strings and arrays have the built-in method.
  TEST_CASE("Compile calls to functions named view", "[LLVM_IR]")
  {
    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Function_named_view_dependency", parse_and_get_file_path(g_test_source_files_path / "function_named_view_dependency.iris") },
      { "Function_named_view_with_bounds_dependency", parse_and_get_file_path(g_test_source_files_path / "function_named_view_with_bounds_dependency.iris") },
    };

    std::string const llvm_ir = create_llvm_ir_body("function_named_view.iris", module_name_to_file_path_map);

    auto const count_in_function = [&](std::string_view const function_name, std::string_view const text) -> std::size_t
    {
      std::optional<std::string> const definition = get_function_definition(llvm_ir, function_name);
      REQUIRE(definition.has_value());
      INFO(definition.value());

      std::size_t count = 0;
      for (std::size_t location = definition->find(text); location != std::string::npos; location = definition->find(text, location + 1))
        count += 1;
      return count;
    };

    CHECK(count_in_function("Function_named_view_call_imported", "call i32 @Function_named_view_dependency_view()") == 1);
    CHECK(count_in_function("Function_named_view_call_imported_with_bounds", "call i64 @Function_named_view_with_bounds_dependency_view(i64 noundef 1, i64 noundef 2)") == 1);
    CHECK(count_in_function("Function_named_view_call_member", "call i32 %") == 1);

    // The receiver is evaluated once.
    CHECK(count_in_function("Function_named_view_call_member_of_result", "@Function_named_view_make_table(") == 1);
    CHECK(count_in_function("Function_named_view_call_member_of_result", "call i32 %") == 1);

    CHECK(count_in_function("Function_named_view_view_of_alias", "Generic_array_slice") > 0);
  }

  TEST_CASE("Compile Function Contracts Imported", "[LLVM_IR]")
  {
    char const* const input_file = "function_contracts_imported.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Function_contracts_imported_dependency", parse_and_get_file_path(g_test_source_files_path / "function_contracts_imported_dependency.iris") },
    };

    char const* const expected_llvm_ir = R"(
@iris_error_string = private unnamed_addr constant [94 x i8] c"In function 'Function_contracts_imported.make' precondition 'count <= maximum_count' failed!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [91 x i8] c"In function 'Function_contracts_imported.make' precondition 'count fits in Count' failed!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [136 x i8] c"function_contracts_imported.iris:10:5: In function 'Function_contracts_imported.make' postcondition 'result >= minimum_result' failed!\0A\00"
@iris_error_string.3 = private unnamed_addr constant [90 x i8] c"In function 'Function_contracts_imported.validate' precondition 'value is valid' failed!\0A\00"

; Function Attrs: convergent
declare i32 @Function_contracts_imported_dependency_maximum_count() #0

; Function Attrs: convergent
declare i32 @Function_contracts_imported_dependency_minimum_result() #0

; Function Attrs: convergent
declare i1 @Function_contracts_imported_dependency_is_valid(i32 noundef) #0

; Function Attrs: convergent
define i32 @Function_contracts_imported_make(i32 noundef %"arguments[0].count") #0 {
entry:
  %count = alloca i32, align 4
  store i32 %"arguments[0].count", ptr %count, align 4
  %0 = load i32, ptr %count, align 4
  %1 = icmp ugt i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %logical_and_rhs, label %logical_and_end

logical_and_rhs:                                  ; preds = %entry
  %4 = load i32, ptr %count, align 4
  %5 = call i32 @Function_contracts_imported_dependency_maximum_count()
  %6 = icmp ule i32 %4, %5
  %7 = zext i1 %6 to i8
  %8 = trunc i8 %7 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %entry
  %9 = phi i1 [ false, %entry ], [ %8, %logical_and_rhs ]
  %10 = zext i1 %9 to i8
  %11 = trunc i8 %10 to i1
  br i1 %11, label %condition_success, label %condition_fail

condition_success:                                ; preds = %logical_and_end
  %12 = load i32, ptr %count, align 4
  %13 = icmp ult i32 %12, 16
  %14 = zext i1 %13 to i8
  %15 = trunc i8 %14 to i1
  br i1 %15, label %condition_success1, label %condition_fail2

condition_fail:                                   ; preds = %logical_and_end
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %16 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %17 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success1:                               ; preds = %condition_success
  %18 = load i32, ptr %count, align 4
  %19 = call i32 @Function_contracts_imported_validate(i32 noundef %18)
  %20 = call i32 @Function_contracts_imported_dependency_minimum_result()
  %21 = icmp uge i32 %19, %20
  %22 = zext i1 %21 to i8
  %23 = trunc i8 %22 to i1
  br i1 %23, label %condition_success4, label %condition_fail5

condition_fail2:                                  ; preds = %condition_success
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %24 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer3)
  %25 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success4:                               ; preds = %condition_success1
  ret i32 %19

condition_fail5:                                  ; preds = %condition_success1
  %stderr_pointer6 = load ptr, ptr @stderr, align 8
  %26 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer6)
  %27 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

; Function Attrs: convergent
define private i32 @Function_contracts_imported_validate(i32 noundef %"arguments[0].value") #0 {
entry:
  %value = alloca i32, align 4
  store i32 %"arguments[0].value", ptr %value, align 4
  %0 = load i32, ptr %value, align 4
  %1 = call i1 @Function_contracts_imported_dependency_is_valid(i32 noundef %0)
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %4 = load i32, ptr %value, align 4
  ret i32 %4

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %5 = call i32 @fputs(ptr @iris_error_string.3, ptr %stderr_pointer)
  %6 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Function Contracts", "[LLVM_IR]")
  {
    char const* const input_file = "function_contracts.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
@iris_error_string = private unnamed_addr constant [68 x i8] c"In function 'Function_contracts.run' precondition 'x >= 0' failed!\0A\00"
@stderr = external global ptr
@iris_error_string.1 = private unnamed_addr constant [68 x i8] c"In function 'Function_contracts.run' precondition 'x <= 8' failed!\0A\00"
@iris_error_string.2 = private unnamed_addr constant [104 x i8] c"function_contracts.iris:11:9: In function 'Function_contracts.run' postcondition 'result >= 0' failed!\0A\00"
@iris_error_string.3 = private unnamed_addr constant [105 x i8] c"function_contracts.iris:11:9: In function 'Function_contracts.run' postcondition 'result <= 64' failed!\0A\00"
@iris_error_string.4 = private unnamed_addr constant [104 x i8] c"function_contracts.iris:14:5: In function 'Function_contracts.run' postcondition 'result >= 0' failed!\0A\00"
@iris_error_string.5 = private unnamed_addr constant [105 x i8] c"function_contracts.iris:14:5: In function 'Function_contracts.run' postcondition 'result <= 64' failed!\0A\00"

; Function Attrs: convergent
define i32 @Function_contracts_run(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = icmp sge i32 %0, 0
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %condition_success, label %condition_fail

condition_success:                                ; preds = %entry
  %4 = load i32, ptr %x, align 4
  %5 = icmp sle i32 %4, 8
  %6 = zext i1 %5 to i8
  %7 = trunc i8 %6 to i1
  br i1 %7, label %condition_success1, label %condition_fail2

condition_fail:                                   ; preds = %entry
  %stderr_pointer = load ptr, ptr @stderr, align 8
  %8 = call i32 @fputs(ptr @iris_error_string, ptr %stderr_pointer)
  %9 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success1:                               ; preds = %condition_success
  %10 = load i32, ptr %x, align 4
  %11 = icmp eq i32 %10, 8
  %12 = zext i1 %11 to i8
  %13 = trunc i8 %12 to i1
  br i1 %13, label %if_s0_then, label %if_s1_after

condition_fail2:                                  ; preds = %condition_success
  %stderr_pointer3 = load ptr, ptr @stderr, align 8
  %14 = call i32 @fputs(ptr @iris_error_string.1, ptr %stderr_pointer3)
  %15 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

if_s0_then:                                       ; preds = %condition_success1
  br i1 true, label %condition_success4, label %condition_fail5

if_s1_after:                                      ; preds = %condition_success1
  %16 = load i32, ptr %x, align 4
  %17 = load i32, ptr %x, align 4
  %18 = mul i32 %16, %17
  %19 = icmp sge i32 %18, 0
  %20 = zext i1 %19 to i8
  %21 = trunc i8 %20 to i1
  br i1 %21, label %condition_success10, label %condition_fail11

condition_success4:                               ; preds = %if_s0_then
  br i1 true, label %condition_success7, label %condition_fail8

condition_fail5:                                  ; preds = %if_s0_then
  %stderr_pointer6 = load ptr, ptr @stderr, align 8
  %22 = call i32 @fputs(ptr @iris_error_string.2, ptr %stderr_pointer6)
  %23 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success7:                               ; preds = %condition_success4
  ret i32 64

condition_fail8:                                  ; preds = %condition_success4
  %stderr_pointer9 = load ptr, ptr @stderr, align 8
  %24 = call i32 @fputs(ptr @iris_error_string.3, ptr %stderr_pointer9)
  %25 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success10:                              ; preds = %if_s1_after
  %26 = icmp sle i32 %18, 64
  %27 = zext i1 %26 to i8
  %28 = trunc i8 %27 to i1
  br i1 %28, label %condition_success13, label %condition_fail14

condition_fail11:                                 ; preds = %if_s1_after
  %stderr_pointer12 = load ptr, ptr @stderr, align 8
  %29 = call i32 @fputs(ptr @iris_error_string.4, ptr %stderr_pointer12)
  %30 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable

condition_success13:                              ; preds = %condition_success10
  ret i32 %18

condition_fail14:                                 ; preds = %condition_success10
  %stderr_pointer15 = load ptr, ptr @stderr, align 8
  %31 = call i32 @fputs(ptr @iris_error_string.5, ptr %stderr_pointer15)
  %32 = call i32 @fflush(ptr null)
  call void @abort()
  unreachable
}

declare i32 @fputs(ptr, ptr)

declare i32 @fflush(ptr)

declare void @abort()

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

    TEST_CASE("Compile Function Contracts with disable contracts", "[LLVM_IR]")
  {
    char const* const input_file = "function_contracts.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define i32 @Function_contracts_run(i32 noundef %"arguments[0].x") #0 {
entry:
  %x = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  %0 = load i32, ptr %x, align 4
  %1 = icmp eq i32 %0, 8
  %2 = zext i1 %1 to i8
  %3 = trunc i8 %2 to i1
  br i1 %3, label %if_s0_then, label %if_s1_after

if_s0_then:                                       ; preds = %entry
  ret i32 64

if_s1_after:                                      ; preds = %entry
  %4 = load i32, ptr %x, align 4
  %5 = load i32, ptr %x, align 4
  %6 = mul i32 %4, %5
  ret i32 %6
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, {.contract_options = iris::compiler::Contract_options::Disabled});
  }

  TEST_CASE("Struct layout of imported C header matches 0", "[LLVM_IR]")
  {
    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "struct_layout_0";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
#include <stdint.h>

struct My_struct
{
    uint8_t v0;  // Offset: 0, Size: 1, Alignment: 1
    uint16_t v1; // Offset: 2, Size: 2, Alignment: 2
    uint8_t v2;  // Offset: 4, Size: 1, Alignment: 1
    uint32_t v3; // Offset: 8, Size: 4, Alignment: 4
    uint8_t v4;  // Offset: 12, Size: 1, Alignment: 1
    uint64_t v5; // Offset: 16, Size: 8, Alignment: 8
};
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_struct.h", "my_struct.iris", "my_module", root_directory_path);

    std::pmr::vector<std::filesystem::path> header_search_directories = iris::common::get_default_header_search_directories();
    iris::c::Options const options = {
      .include_directories = header_search_directories,
    };

    std::filesystem::path const header_file_path = root_directory_path / "my_struct.h";
    std::optional<iris::Struct_layout> const expected_struct_layout = iris::c::calculate_struct_layout(header_file_path, "My_struct", options);
    REQUIRE(expected_struct_layout.has_value());

    std::optional<iris::Module> core_module = iris::compiler::read_core_module(header_module_file_path);
    REQUIRE(core_module.has_value());

    iris::compiler::LLVM_data llvm_data = iris::compiler::initialize_llvm({});

    iris::Declaration_database declaration_database = iris::create_declaration_database();
    iris::add_declarations(declaration_database, *core_module);

    std::pmr::vector<iris::Module const*> core_modules{ &core_module.value() };
    iris::compiler::Clang_module_data_pointer clang_module_data = iris::compiler::create_clang_module_data(
        *llvm_data.context,
        *llvm_data.clang_data,
        "Iris_clang_module",
        core_modules,
        declaration_database
    );

    iris::compiler::Type_database type_database = iris::compiler::create_type_database(*llvm_data.context);
    iris::compiler::add_module_types(type_database, *llvm_data.context, llvm_data.data_layout, *clang_module_data, *core_module);

    iris::Struct_layout const actual_struct_layout = iris::compiler::calculate_struct_layout(llvm_data.data_layout, type_database, "my_module", "My_struct");

    CHECK(actual_struct_layout == expected_struct_layout.value());
  }

  void test_c_interoperability_call_function_with_struct_argument(
    std::string_view const target_triple,
    std::string_view const expected_llvm_ir
  )
  {
    char const* const input_file = "c_interoperability_call_function_with_struct.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_interoperability_call_function_with_struct";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
typedef struct My_struct
{
    int v0;
    int v1;
    int v2;
    int v3;
} My_struct;

void foo(My_struct argument);
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "my_module", header_module_file_path }
    };

    Test_options const test_options
    {
      .target_triple = target_triple,
    };

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, test_options);
  }

  TEST_CASE("C Interoperability - Call function with struct argument x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
declare void @foo(i64, i64) #0

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.My_struct, align 4
  %0 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  %1 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 0
  %5 = load i64, ptr %4, align 4
  %6 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 1
  %7 = load i64, ptr %6, align 4
  call void @foo(i64 %5, i64 %7)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_call_function_with_struct_argument("x86_64-pc-linux-gnu", expected_llvm_ir);
  }

    TEST_CASE("C Interoperability - Call function with struct argument x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
declare void @foo(ptr noundef) #0

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.My_struct, align 4
  %0 = alloca %struct.My_struct, align 4
  %1 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %4, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %instance, i64 16, i1 false)
  call void @foo(ptr noundef %0)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_call_function_with_struct_argument("x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  static std::pmr::unordered_map<std::pmr::string, std::filesystem::path> import_opaque_struct_header(std::string_view const directory_name)
  {
    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / directory_name;
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
struct Opaque_thing;
typedef struct Opaque_thing Opaque_alias;

Opaque_alias* make_thing(void);
)";

    return { { "my_module", create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path) } };
  }

  TEST_CASE("C Interoperability - Pointer to alias of opaque struct", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("c_interoperability_opaque_struct_pointer.iris", import_opaque_struct_header("c_interoperability_opaque_struct_pointer"));
    CHECK(llvm_ir.contains("call ptr @make_thing()"));
  }

  // The layout of a forward-declared struct is unknown, so a value of it cannot be copied.
  TEST_CASE("C Interoperability - Opaque struct by value is an error", "[LLVM_IR]")
  {
    CHECK_THROWS_WITH(
      create_llvm_ir_body("c_interoperability_opaque_struct_value.iris", import_opaque_struct_header("c_interoperability_opaque_struct_value")),
      Catch::Matchers::ContainsSubstring("Opaque_thing") && Catch::Matchers::ContainsSubstring("layout is not known")
    );
  }

  TEST_CASE("Converting an unknown type to an LLVM type is an error", "[LLVM_IR]")
  {
    iris::compiler::LLVM_data llvm_data = iris::compiler::initialize_llvm({});

    iris::compiler::Type_database type_database = iris::compiler::create_type_database(*llvm_data.context);
    type_database.name_to_llvm_type["my_module"] = {};

    iris::Type_reference const type_reference = iris::create_custom_type_reference("my_module", "Missing");

    CHECK_THROWS_WITH(
      iris::compiler::type_reference_to_llvm_type(*llvm_data.context, llvm_data.data_layout, type_reference, type_database),
      Catch::Matchers::ContainsSubstring("my_module.Missing")
    );

    // LLVM pointers are opaque, so a pointer never needs the type it points to.
    iris::Type_reference const pointer_type = iris::create_pointer_type_type_reference({ type_reference }, false);
    CHECK(iris::compiler::type_reference_to_llvm_type(*llvm_data.context, llvm_data.data_layout, pointer_type, type_database)->isPointerTy());
  }

  // A type argument that points to a forward-declared C struct must not need the struct's layout.
  TEST_CASE("C Interoperability - Pointer to opaque struct as type argument", "[LLVM_IR]")
  {
    char const* const input_file = "c_interoperability_opaque_pointer_type_argument.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_interoperability_opaque_pointer_type_argument";
    std::filesystem::create_directories(root_directory_path);

    std::string const header_content = R"(
typedef struct Opaque_thing Opaque_thing;

Opaque_thing* make_thing(void);
)";

    std::filesystem::path const header_module_file_path = create_and_import_c_header(header_content, "my_header.h", "my_header.iris", "my_module", root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
        { "my_module", header_module_file_path }
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i64 @c_interoperability_opaque_pointer_type_argument_run() #0 {
entry:
  %0 = call i64 @c_interoperability_opaque_pointer_type_argument__at__size_of_type__at__13253200131291718754()
  ret i64 %0
}

; Function Attrs: convergent
define private i64 @c_interoperability_opaque_pointer_type_argument__at__size_of_type__at__13253200131291718754() #0 {
entry:
  ret i64 8
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    Test_options const test_options
    {
      .target_triple = "x86_64-pc-windows-msvc",
    };

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, test_options);
  }

  void test_c_interoperability_definition_of_function_with_struct_argument(
    std::string_view const target_triple,
    std::string_view const expected_llvm_ir
  )
  {
    char const* const input_file = "c_interoperability_define_function_with_struct.iris";

    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_interoperability_define_function_with_struct";
    std::filesystem::create_directories(root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map{};

    Test_options const test_options
    {
      .target_triple = target_triple,
    };

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, test_options);
  }

  TEST_CASE("C Interoperability - Definition of function with struct argument x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private i32 @c_interoperability_add_all(i64 %"arguments[0].instance_0", i64 %"arguments[0].instance_1") #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 0
  store i64 %"arguments[0].instance_0", ptr %0, align 4
  %1 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 1
  store i64 %"arguments[0].instance_1", ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  %3 = load i32, ptr %2, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  %5 = load i32, ptr %4, align 4
  %6 = add i32 %3, %5
  %7 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  %8 = load i32, ptr %7, align 4
  %9 = add i32 %6, %8
  %10 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  %11 = load i32, ptr %10, align 4
  %12 = add i32 %9, %11
  ret i32 %12
}

; Function Attrs: convergent
define private i32 @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 0
  %5 = load i64, ptr %4, align 4
  %6 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 1
  %7 = load i64, ptr %6, align 4
  %8 = call i32 @c_interoperability_add_all(i64 %5, i64 %7)
  ret i32 %8
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_definition_of_function_with_struct_argument("x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - Definition of function with struct argument x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private i32 @c_interoperability_add_all(ptr noundef %"arguments[0].instance") #0 {
entry:
  %0 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %"arguments[0].instance", i32 0, i32 0
  %1 = load i32, ptr %0, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %"arguments[0].instance", i32 0, i32 1
  %3 = load i32, ptr %2, align 4
  %4 = add i32 %1, %3
  %5 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %"arguments[0].instance", i32 0, i32 2
  %6 = load i32, ptr %5, align 4
  %7 = add i32 %4, %6
  %8 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %"arguments[0].instance", i32 0, i32 3
  %9 = load i32, ptr %8, align 4
  %10 = add i32 %7, %9
  ret i32 %10
}

; Function Attrs: convergent
define private i32 @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %4, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %instance, i64 16, i1 false)
  %5 = call i32 @c_interoperability_add_all(ptr noundef %0)
  ret i32 %5
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_definition_of_function_with_struct_argument("x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  void test_c_interoperability_common(
    std::string_view const input_file,
    std::string_view const target_triple,
    std::string_view const expected_llvm_ir
  )
  {
    std::string_view const directory_name = input_file.substr(0, input_file.find_last_of('.'));
    std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / directory_name;
    std::filesystem::create_directories(root_directory_path);

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map{};

    Test_options const test_options
    {
      .target_triple = target_triple,
    };

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, test_options);
  }

  TEST_CASE("C Interoperability - Call function that returns c bool x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i1 @c_interoperability_initialize(i1 noundef zeroext %"arguments[0].first", i1 noundef zeroext %"arguments[1].second") #0 {
entry:
  %first = alloca i8, align 1
  %second = alloca i8, align 1
  %0 = zext i1 %"arguments[0].first" to i8
  store i8 %0, ptr %first, align 1
  %1 = zext i1 %"arguments[1].second" to i8
  store i8 %1, ptr %second, align 1
  ret i1 true
}

; Function Attrs: convergent
define private void @c_interoperability_run(i1 noundef zeroext %"arguments[0].parameter") #0 {
entry:
  %parameter = alloca i8, align 1
  %first = alloca i8, align 1
  %result = alloca i8, align 1
  %0 = zext i1 %"arguments[0].parameter" to i8
  store i8 %0, ptr %parameter, align 1
  store i8 1, ptr %first, align 1
  %1 = load i8, ptr %first, align 1
  %2 = trunc i8 %1 to i1
  %3 = load i8, ptr %parameter, align 1
  %4 = trunc i8 %3 to i1
  %5 = call i1 @c_interoperability_initialize(i1 noundef zeroext %2, i1 noundef zeroext %4)
  %6 = zext i1 %5 to i8
  store i8 %6, ptr %result, align 1
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_call_function_that_returns_bool.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - Call function that returns c bool x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i1 @c_interoperability_initialize(i1 noundef zeroext %"arguments[0].first", i1 noundef zeroext %"arguments[1].second") #0 {
entry:
  %first = alloca i8, align 1
  %second = alloca i8, align 1
  %0 = zext i1 %"arguments[0].first" to i8
  store i8 %0, ptr %first, align 1
  %1 = zext i1 %"arguments[1].second" to i8
  store i8 %1, ptr %second, align 1
  ret i1 true
}

; Function Attrs: convergent
define private void @c_interoperability_run(i1 noundef zeroext %"arguments[0].parameter") #0 {
entry:
  %parameter = alloca i8, align 1
  %first = alloca i8, align 1
  %result = alloca i8, align 1
  %0 = zext i1 %"arguments[0].parameter" to i8
  store i8 %0, ptr %parameter, align 1
  store i8 1, ptr %first, align 1
  %1 = load i8, ptr %first, align 1
  %2 = trunc i8 %1 to i1
  %3 = load i8, ptr %parameter, align 1
  %4 = trunc i8 %3 to i1
  %5 = call i1 @c_interoperability_initialize(i1 noundef zeroext %2, i1 noundef zeroext %4)
  %6 = zext i1 %5 to i8
  store i8 %6, ptr %result, align 1
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_call_function_that_returns_bool.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_big_struct_and_return x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr dead_on_unwind noalias writable sret(%struct.c_interoperability_My_struct) align 4 %return.result, ptr noundef byval(%struct.c_interoperability_My_struct) align 8 %"arguments[0].instance") #0 {
entry:
  %value = alloca %struct.c_interoperability_My_struct, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %value, i8 0, i64 20, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %return.result, ptr align 4 %value, i64 20, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %result = alloca %struct.c_interoperability_My_struct, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %instance, i8 0, i64 20, i1 false)
  call void @c_interoperability_foo(ptr dead_on_unwind noalias writable sret(%struct.c_interoperability_My_struct) align 4 %0, ptr noundef byval(%struct.c_interoperability_My_struct) align 8 %instance)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %result, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_big_struct_and_return.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_big_struct_and_return x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %return.result, ptr noundef %"arguments[0].instance") #0 {
entry:
  %value = alloca %struct.c_interoperability_My_struct, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %value, i8 0, i64 20, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %return.result, ptr align 4 %value, i64 20, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = alloca %struct.c_interoperability_My_struct, align 4
  %result = alloca %struct.c_interoperability_My_struct, align 4
  call void @llvm.memset.p0.i64(ptr align 4 %instance, i8 0, i64 20, i1 false)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %1, ptr align 4 %instance, i64 20, i1 false)
  call void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %0, ptr noundef %1)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %result, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
attributes #2 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_big_struct_and_return.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_return_big_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr dead_on_unwind noalias writable sret(%struct.c_interoperability_My_struct) align 4 %return.result) #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 3
  store i32 0, ptr %4, align 4
  %5 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 4
  store i32 0, ptr %5, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %return.result, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  call void @c_interoperability_foo(ptr dead_on_unwind noalias writable sret(%struct.c_interoperability_My_struct) align 4 %0)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_return_big_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_return_big_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %return.result) #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 3
  store i32 0, ptr %4, align 4
  %5 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 4
  store i32 0, ptr %5, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %return.result, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  call void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %0)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance, ptr align 4 %0, i64 20, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_return_big_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_bool x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i1 @c_interoperability_return_bool() #0 {
entry:
  ret i1 true
}

; Function Attrs: convergent
define private void @c_interoperability_take_bool(i1 noundef zeroext %"arguments[0].value") #0 {
entry:
  %value = alloca i8, align 1
  %0 = zext i1 %"arguments[0].value" to i8
  store i8 %0, ptr %value, align 1
  ret void
}

; Function Attrs: convergent
define private i1 @c_interoperability_take_bool_pointer(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = load ptr, ptr %value, align 8
  %array_element_pointer = getelementptr i8, ptr %0, i32 1
  %1 = load i8, ptr %array_element_pointer, align 1
  %2 = trunc i8 %1 to i1
  ret i1 %2
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca i8, align 1
  %0 = call i1 @c_interoperability_return_bool()
  %1 = zext i1 %0 to i8
  store i8 %1, ptr %value, align 1
  %2 = load i8, ptr %value, align 1
  %3 = trunc i8 %2 to i1
  call void @c_interoperability_take_bool(i1 noundef zeroext %3)
  %4 = call i1 @c_interoperability_take_bool_pointer(ptr noundef %value)
  %5 = zext i1 %4 to i8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_bool.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_bool x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i1 @c_interoperability_return_bool() #0 {
entry:
  ret i1 true
}

; Function Attrs: convergent
define private void @c_interoperability_take_bool(i1 noundef zeroext %"arguments[0].value") #0 {
entry:
  %value = alloca i8, align 1
  %0 = zext i1 %"arguments[0].value" to i8
  store i8 %0, ptr %value, align 1
  ret void
}

; Function Attrs: convergent
define private i1 @c_interoperability_take_bool_pointer(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  %0 = load ptr, ptr %value, align 8
  %array_element_pointer = getelementptr i8, ptr %0, i32 1
  %1 = load i8, ptr %array_element_pointer, align 1
  %2 = trunc i8 %1 to i1
  ret i1 %2
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca i8, align 1
  %0 = call i1 @c_interoperability_return_bool()
  %1 = zext i1 %0 to i8
  store i8 %1, ptr %value, align 1
  %2 = load i8, ptr %value, align 1
  %3 = trunc i8 %2 to i1
  call void @c_interoperability_take_bool(i1 noundef zeroext %3)
  %4 = call i1 @c_interoperability_take_bool_pointer(ptr noundef %value)
  %5 = zext i1 %4 to i8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_bool.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_return_empty_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type {}

; Function Attrs: convergent
define private void @c_interoperability_foo() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 1
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  call void @c_interoperability_foo()
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_return_empty_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_return_empty_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { [4 x i8] }

; Function Attrs: convergent
define private i32 @c_interoperability_foo() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 1
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 1
  ret i32 %2
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 1
  %instance = alloca %struct.c_interoperability_My_struct, align 1
  %1 = call i32 @c_interoperability_foo()
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 %1, ptr %2, align 1
  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %instance, ptr align 1 %0, i64 4, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_return_empty_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_return_int x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i32 @c_interoperability_foo() #0 {
entry:
  ret i32 0
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca i32, align 4
  %0 = call i32 @c_interoperability_foo()
  store i32 %0, ptr %value, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_return_int.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_return_int x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i32 @c_interoperability_foo() #0 {
entry:
  ret i32 0
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca i32, align 4
  %0 = call i32 @c_interoperability_foo()
  store i32 %0, ptr %value, align 4
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_return_int.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_return_pointer x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private ptr @c_interoperability_foo() #0 {
entry:
  ret ptr null
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca ptr, align 8
  %0 = call ptr @c_interoperability_foo()
  store ptr %0, ptr %value, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_return_pointer.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_return_pointer x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private ptr @c_interoperability_foo() #0 {
entry:
  ret ptr null
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %value = alloca ptr, align 8
  %0 = call ptr @c_interoperability_foo()
  store ptr %0, ptr %value, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_return_pointer.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_return_small_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private { i64, i64 } @c_interoperability_foo() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 3
  store i32 0, ptr %4, align 4
  %5 = load { i64, i64 }, ptr %0, align 4
  ret { i64, i64 } %5
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %1 = call { i64, i64 } @c_interoperability_foo()
  %2 = getelementptr inbounds { i64, i64 }, ptr %0, i32 0, i32 0
  %3 = extractvalue { i64, i64 } %1, 0
  store i64 %3, ptr %2, align 4
  %4 = getelementptr inbounds { i64, i64 }, ptr %0, i32 0, i32 1
  %5 = extractvalue { i64, i64 } %1, 1
  store i64 %5, ptr %4, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance, ptr align 4 %0, i64 16, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_return_small_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_return_small_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %return.result) #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 3
  store i32 0, ptr %4, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %return.result, ptr align 4 %0, i64 16, i1 false)
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  call void @c_interoperability_foo(ptr dead_on_unwind noalias writable align 4 %0)
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %instance, ptr align 4 %0, i64 16, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_return_small_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_array_slice x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define private void @c_interoperability_take(ptr %"arguments[0].a0_0", i64 %"arguments[0].a0_1") #0 {
entry:
  %a0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %0 = getelementptr inbounds { ptr, i64 }, ptr %a0, i32 0, i32 0
  store ptr %"arguments[0].a0_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, i64 }, ptr %a0, i32 0, i32 1
  store i64 %"arguments[0].a0_1", ptr %1, align 8
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %v0 = alloca i32, align 4
  %array = alloca [1 x ptr], align 8
  %array1 = alloca [1 x ptr], align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store i32 0, ptr %v0, align 4
  %array_element_pointer = getelementptr [1 x ptr], ptr %array, i32 0, i32 0
  store ptr %v0, ptr %array_element_pointer, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array1, ptr align 8 %array, i64 8, i1 false)
  %data_pointer = getelementptr [1 x ptr], ptr %array1, i32 0, i32 0
  %1 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %data_pointer, ptr %1, align 8
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 1, ptr %2, align 8
  %3 = getelementptr inbounds { ptr, i64 }, ptr %0, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %5 = getelementptr inbounds { ptr, i64 }, ptr %0, i32 0, i32 1
  %6 = load i64, ptr %5, align 8
  call void @c_interoperability_take(ptr %4, i64 %6)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_array_slice.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_array_slice x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.iris_builtin_Generic_array_slice = type { ptr, i64 }

; Function Attrs: convergent
define private void @c_interoperability_take(ptr noundef %"arguments[0].a0") #0 {
entry:
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %v0 = alloca i32, align 4
  %array = alloca [1 x ptr], align 8
  %array1 = alloca [1 x ptr], align 8
  %0 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  %1 = alloca %struct.iris_builtin_Generic_array_slice, align 8
  store i32 0, ptr %v0, align 4
  %array_element_pointer = getelementptr [1 x ptr], ptr %array, i32 0, i32 0
  store ptr %v0, ptr %array_element_pointer, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %array1, ptr align 8 %array, i64 8, i1 false)
  %data_pointer = getelementptr [1 x ptr], ptr %array1, i32 0, i32 0
  %2 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 0
  store ptr %data_pointer, ptr %2, align 8
  %3 = getelementptr inbounds %struct.iris_builtin_Generic_array_slice, ptr %0, i32 0, i32 1
  store i64 1, ptr %3, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %1, ptr align 8 %0, i64 16, i1 false)
  call void @c_interoperability_take(ptr noundef %1)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_array_slice.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_with_big_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr noundef byval(%struct.c_interoperability_My_struct) align 8 %"arguments[0].instance") #0 {
entry:
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 4
  store i32 0, ptr %4, align 4
  call void @c_interoperability_foo(ptr noundef byval(%struct.c_interoperability_My_struct) align 8 %instance)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_big_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_big_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr noundef %"arguments[0].instance") #0 {
entry:
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %4, align 4
  %5 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 4
  store i32 0, ptr %5, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %instance, i64 20, i1 false)
  call void @c_interoperability_foo(ptr noundef %0)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_big_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_with_empty_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type {}

; Function Attrs: convergent
define private void @c_interoperability_foo() #0 {
entry:
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 1
  call void @c_interoperability_foo()
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_empty_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_empty_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { [4 x i8] }

; Function Attrs: convergent
define private void @c_interoperability_foo(i32 noundef %"arguments[0].instance") #0 {
entry:
  %0 = alloca %struct.c_interoperability_My_struct, align 1
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %0, i32 0, i32 0
  store i32 %"arguments[0].instance", ptr %1, align 1
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 1
  %0 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  %1 = load i32, ptr %0, align 1
  call void @c_interoperability_foo(i32 noundef %1)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_empty_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_with_int_arguments x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @c_interoperability_foo(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  call void @c_interoperability_foo(i32 noundef 0, i32 noundef 0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_int_arguments.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_int_arguments x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @c_interoperability_foo(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  call void @c_interoperability_foo(i32 noundef 0, i32 noundef 0)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_int_arguments.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_with_pointer x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @c_interoperability_foo(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  call void @c_interoperability_foo(ptr noundef null)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_pointer.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_pointer x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private void @c_interoperability_foo(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  call void @c_interoperability_foo(ptr noundef null)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_pointer.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }
  
  TEST_CASE("C Interoperability - function_with_small_struct x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(i64 %"arguments[0].instance_0", i64 %"arguments[0].instance_1") #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 0
  store i64 %"arguments[0].instance_0", ptr %0, align 4
  %1 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 1
  store i64 %"arguments[0].instance_1", ptr %1, align 4
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %0, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 0
  %5 = load i64, ptr %4, align 4
  %6 = getelementptr inbounds { i64, i64 }, ptr %instance, i32 0, i32 1
  %7 = load i64, ptr %6, align 4
  call void @c_interoperability_foo(i64 %5, i64 %7)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_c_interoperability_common("c_interoperability_function_with_small_struct.iris", "x86_64-pc-linux-gnu", expected_llvm_ir);
  }

  TEST_CASE("C Interoperability - function_with_small_struct x86_64-pc-windows-msvc", "[LLVM_IR]")
  {
    char const* const expected_llvm_ir = R"(
%struct.c_interoperability_My_struct = type { i32, i32, i32, i32 }

; Function Attrs: convergent
define private void @c_interoperability_foo(ptr noundef %"arguments[0].instance") #0 {
entry:
  ret void
}

; Function Attrs: convergent
define private void @c_interoperability_run() #0 {
entry:
  %instance = alloca %struct.c_interoperability_My_struct, align 4
  %0 = alloca %struct.c_interoperability_My_struct, align 4
  %1 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 0
  store i32 0, ptr %1, align 4
  %2 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 1
  store i32 0, ptr %2, align 4
  %3 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 2
  store i32 0, ptr %3, align 4
  %4 = getelementptr inbounds %struct.c_interoperability_My_struct, ptr %instance, i32 0, i32 3
  store i32 0, ptr %4, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %0, ptr align 4 %instance, i64 16, i1 false)
  call void @c_interoperability_foo(ptr noundef %0)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_c_interoperability_common("c_interoperability_function_with_small_struct.iris", "x86_64-pc-windows-msvc", expected_llvm_ir);
  }

  TEST_CASE("Compile Function Constructor Assigned to Global Variable Across Module Boundary", "[LLVM_IR]")
  {
    char const* const input_file = "function_constructor_global_consumer.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Function_constructor_global_provider", parse_and_get_file_path(g_test_source_files_path / "function_constructor_global_provider.iris") },
    };

    char const* const expected_llvm_ir = R"(
@Function_constructor_global_consumer_bar = constant ptr @Function_constructor_global_provider__at__to_json__at__8678210880236116575

; Function Attrs: convergent
define private void @Function_constructor_global_provider__at__to_json__at__8678210880236116575(ptr noundef %"arguments[0].value") #0 {
entry:
  %value = alloca ptr, align 8
  store ptr %"arguments[0].value", ptr %value, align 8
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile using imported global variable assigned to function constructor instance", "[LLVM_IR]")
  {
    char const* const input_file = "function_constructor_global_consumer_2.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
      { "Function_constructor_global_provider_2", parse_and_get_file_path(g_test_source_files_path / "function_constructor_global_provider_2.iris") },
    };

    char const* const expected_llvm_ir = R"(
@Function_constructor_global_provider_2_to_json_int32 = external constant ptr

; Function Attrs: convergent
define private void @Function_constructor_global_consumer_2_run() #0 {
entry:
  %a = alloca i32, align 4
  store i32 0, ptr %a, align 4
  %0 = load ptr, ptr @Function_constructor_global_provider_2_to_json_int32, align 8
  call void %0(ptr noundef %a)
  ret void
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile create_soa_array_view_from_pointer", "[LLVM_IR]")
  {
    char const* const input_file = "soa_array_view_from_pointer.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map{};

    char const* const expected_llvm_ir = R"(
%__hl_soa_array_view = type { i64, i64, i64, ptr }

; Function Attrs: convergent
define private void @soa_array_view_from_pointer_create_mutable_view(ptr dead_on_unwind noalias writable sret(%__hl_soa_array_view) align 8 %return.result, ptr noundef %"arguments[0].data", i64 noundef %"arguments[1].length") #0 {
entry:
  %data = alloca ptr, align 8
  %length = alloca i64, align 8
  %soa_array_view = alloca %__hl_soa_array_view, align 8
  store ptr %"arguments[0].data", ptr %data, align 8
  store i64 %"arguments[1].length", ptr %length, align 8
  %0 = load ptr, ptr %data, align 8
  %1 = load i64, ptr %length, align 8
  %2 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 0
  store i64 0, ptr %2, align 8
  %3 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 1
  store i64 %1, ptr %3, align 8
  %4 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 2
  store i64 %1, ptr %4, align 8
  %5 = getelementptr inbounds nuw %__hl_soa_array_view, ptr %soa_array_view, i32 0, i32 3
  store ptr %0, ptr %5, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %return.result, ptr align 8 %soa_array_view, i64 32, i1 false)
  ret void
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile calculate_soa_array_size_bytes", "[LLVM_IR]")
  {
    char const* const input_file = "calculate_soa_array_size_bytes.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map{};

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define private i64 @calculate_soa_array_size_bytes_get_size(i64 noundef %"arguments[0].capacity") #0 {
entry:
  %capacity = alloca i64, align 8
  store i64 %"arguments[0].capacity", ptr %capacity, align 8
  %0 = load i64, ptr %capacity, align 8
  %soa_member_block_size = mul i64 %0, 4
  %soa_member_block_offset = add i64 0, %soa_member_block_size
  %soa_offset_adjusted = add i64 %soa_member_block_offset, 3
  %soa_offset_aligned = and i64 %soa_offset_adjusted, -4
  %soa_member_block_size1 = mul i64 %0, 4
  %soa_member_block_offset2 = add i64 %soa_offset_aligned, %soa_member_block_size1
  ret i64 %soa_member_block_offset2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Unescape string literals", "[Strings]")
  {
    auto const unescape = [](std::string_view const value) -> std::string
    {
      std::pmr::string const result = iris::compiler::unescape_string_literal(value, std::nullopt);
      return std::string{ result.begin(), result.end() };
    };

    // The input of each check is written as a raw string literal, so it reads exactly like the
    // source text between the delimiters. The expected value is the bytes it must decode to.
    CHECK(unescape(R"(abc)") == "abc");
    CHECK(unescape(R"()") == "");

    CHECK(unescape(R"([\n])") == "[\n]");
    CHECK(unescape(R"([\n\n])") == "[\n\n]");
    CHECK(unescape(R"([\n\n\n])") == "[\n\n\n]");
    CHECK(unescape(R"([\t])") == "[\t]");
    CHECK(unescape(R"([\r])") == "[\r]");
    CHECK(unescape(R"([\"])") == "[\"]");
    CHECK(unescape(R"([\'])") == "[']");
    CHECK(unescape(R"([\\])") == "[\\]");

    // An escaped backslash must not combine with the character that follows it.
    CHECK(unescape(R"([\\n])") == "[\\n]");
    CHECK(unescape(R"([\\t])") == "[\\t]");
    CHECK(unescape(R"([\\\n])") == "[\\\n]");

    // Embedded null terminators survive as bytes.
    CHECK(unescape(R"(a\0b)") == std::string("a\0b", 3));

    // Raw newlines, as produced by a multi-line literal, are passed through untouched.
    CHECK(unescape("\nline one\nline two\n") == "\nline one\nline two\n");

    CHECK_THROWS(unescape(R"([\d])"));
    CHECK_THROWS(unescape(R"(trailing\)"));
  }

  TEST_CASE("Compile Lambda No Captures", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_no_captures.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_no_captures_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_no_captures_main() #0 {
entry:
  %cmp = alloca %struct.Lambda_no_captures_Comparator, align 8
  store { ptr, ptr } { ptr @Lambda_no_captures_main__lambda0, ptr null }, ptr %cmp, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_no_captures_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda With Captures", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_with_captures.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_with_captures_main__lambda0__environment = type { i32 }
%struct.Lambda_with_captures_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_with_captures_main() #0 {
entry:
  %offset = alloca i32, align 4
  %main__lambda0__environment = alloca %struct.Lambda_with_captures_main__lambda0__environment, align 4
  %cmp = alloca %struct.Lambda_with_captures_Comparator, align 8
  store i32 10, ptr %offset, align 4
  %0 = load i32, ptr %offset, align 4
  %1 = getelementptr inbounds nuw %struct.Lambda_with_captures_main__lambda0__environment, ptr %main__lambda0__environment, i32 0, i32 0
  store i32 %0, ptr %1, align 4
  %2 = insertvalue { ptr, ptr } { ptr @Lambda_with_captures_main__lambda0, ptr undef }, ptr %main__lambda0__environment, 1
  store { ptr, ptr } %2, ptr %cmp, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_with_captures_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  %offset = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load ptr, ptr %user_data, align 8
  %1 = getelementptr inbounds %struct.Lambda_with_captures_main__lambda0__environment, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 4
  store i32 %2, ptr %offset, align 4
  %3 = load i32, ptr %a, align 4
  %4 = load i32, ptr %b, align 4
  %5 = sub i32 %3, %4
  %6 = load i32, ptr %offset, align 4
  %7 = add i32 %5, %6
  ret i32 %7
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Call", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_call.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_call_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define i32 @Lambda_call_apply(ptr %"arguments[0].cmp_0", ptr %"arguments[0].cmp_1", i32 noundef %"arguments[1].x", i32 noundef %"arguments[2].y") #0 {
entry:
  %cmp = alloca %struct.Lambda_call_Comparator, align 8
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %0 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 0
  store ptr %"arguments[0].cmp_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 1
  store ptr %"arguments[0].cmp_1", ptr %1, align 8
  store i32 %"arguments[1].x", ptr %x, align 4
  store i32 %"arguments[2].y", ptr %y, align 4
  %2 = load %struct.Lambda_call_Comparator, ptr %cmp, align 8
  %lambda_function_pointer = extractvalue %struct.Lambda_call_Comparator %2, 0
  %lambda_user_data = extractvalue %struct.Lambda_call_Comparator %2, 1
  %3 = load i32, ptr %x, align 4
  %4 = load i32, ptr %y, align 4
  %5 = call i32 %lambda_function_pointer(i32 noundef %3, i32 noundef %4, ptr noundef %lambda_user_data)
  ret i32 %5
}

; Function Attrs: convergent
define void @Lambda_call_main() #0 {
entry:
  %cmp = alloca %struct.Lambda_call_Comparator, align 8
  %result = alloca i32, align 4
  store { ptr, ptr } { ptr @Lambda_call_main__lambda0, ptr null }, ptr %cmp, align 8
  %0 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 0
  %1 = load ptr, ptr %0, align 8
  %2 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 1
  %3 = load ptr, ptr %2, align 8
  %4 = call i32 @Lambda_call_apply(ptr %1, ptr %3, i32 noundef 10, i32 noundef 3)
  store i32 %4, ptr %result, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_call_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Named Type", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_named_type.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_named_type_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_named_type_main() #0 {
entry:
  %cmp = alloca %struct.Lambda_named_type_Comparator, align 8
  %x = alloca %struct.Lambda_named_type_Comparator, align 8
  store { ptr, ptr } { ptr @Lambda_named_type_main__lambda0, ptr null }, ptr %cmp, align 8
  %0 = getelementptr inbounds %struct.Lambda_named_type_Comparator, ptr %x, i32 0, i32 0
  store ptr null, ptr %0, align 8
  %1 = getelementptr inbounds %struct.Lambda_named_type_Comparator, ptr %x, i32 0, i32 1
  store ptr null, ptr %1, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_named_type_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Multiple", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_multiple.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_multiple_Comparator = type { ptr, ptr }
%struct.Lambda_multiple_Mapper = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_multiple_main() #0 {
entry:
  %cmp1 = alloca %struct.Lambda_multiple_Comparator, align 8
  %cmp2 = alloca %struct.Lambda_multiple_Comparator, align 8
  %mapper1 = alloca %struct.Lambda_multiple_Mapper, align 8
  %mapper2 = alloca %struct.Lambda_multiple_Mapper, align 8
  store { ptr, ptr } { ptr @Lambda_multiple_main__lambda0, ptr null }, ptr %cmp1, align 8
  store { ptr, ptr } { ptr @Lambda_multiple_main__lambda1, ptr null }, ptr %cmp2, align 8
  store { ptr, ptr } { ptr @Lambda_multiple_main__lambda2, ptr null }, ptr %mapper1, align 8
  store { ptr, ptr } { ptr @Lambda_multiple_main__lambda3, ptr null }, ptr %mapper2, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_multiple_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

; Function Attrs: convergent
define private i32 @Lambda_multiple_main__lambda1(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = add i32 %0, %1
  ret i32 %2
}

; Function Attrs: convergent
define private i32 @Lambda_multiple_main__lambda2(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %x, align 4
  %1 = mul i32 %0, 2
  ret i32 %1
}

; Function Attrs: convergent
define private i32 @Lambda_multiple_main__lambda3(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %x, align 4
  %1 = add i32 %0, 1
  ret i32 %1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Nested", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_nested.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_nested_Outer = type { ptr, ptr }
%struct.Lambda_nested_main__lambda0__lambda0__environment = type { i32 }
%struct.Lambda_nested_Inner = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_nested_main() #0 {
entry:
  %outer = alloca %struct.Lambda_nested_Outer, align 8
  store { ptr, ptr } { ptr @Lambda_nested_main__lambda0, ptr null }, ptr %outer, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_nested_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  %main__lambda0__lambda0__environment = alloca %struct.Lambda_nested_main__lambda0__lambda0__environment, align 4
  %inner = alloca %struct.Lambda_nested_Inner, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = getelementptr inbounds nuw %struct.Lambda_nested_main__lambda0__lambda0__environment, ptr %main__lambda0__lambda0__environment, i32 0, i32 0
  store i32 %0, ptr %1, align 4
  %2 = insertvalue { ptr, ptr } { ptr @Lambda_nested_main__lambda0__lambda0, ptr undef }, ptr %main__lambda0__lambda0__environment, 1
  store { ptr, ptr } %2, ptr %inner, align 8
  %3 = load %struct.Lambda_nested_Inner, ptr %inner, align 8
  %lambda_function_pointer = extractvalue %struct.Lambda_nested_Inner %3, 0
  %lambda_user_data = extractvalue %struct.Lambda_nested_Inner %3, 1
  %4 = load i32, ptr %b, align 4
  %5 = call i32 %lambda_function_pointer(i32 noundef %4, ptr noundef %lambda_user_data)
  ret i32 %5
}

; Function Attrs: convergent
define private i32 @Lambda_nested_main__lambda0__lambda0(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  %a = alloca i32, align 4
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load ptr, ptr %user_data, align 8
  %1 = getelementptr inbounds %struct.Lambda_nested_main__lambda0__lambda0__environment, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 4
  store i32 %2, ptr %a, align 4
  %3 = load i32, ptr %x, align 4
  %4 = load i32, ptr %a, align 4
  %5 = add i32 %3, %4
  ret i32 %5
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Return Lambda", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_return_lambda.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_return_lambda_Mapper = type { ptr, ptr }

; Function Attrs: convergent
define { ptr, ptr } @Lambda_return_lambda_create_mapper() #0 {
entry:
  %0 = alloca %struct.Lambda_return_lambda_Mapper, align 8
  store { ptr, ptr } { ptr @Lambda_return_lambda_create_mapper__lambda0, ptr null }, ptr %0, align 8
  %1 = load { ptr, ptr }, ptr %0, align 8
  ret { ptr, ptr } %1
}

; Function Attrs: convergent
define void @Lambda_return_lambda_main() #0 {
entry:
  %0 = alloca %struct.Lambda_return_lambda_Mapper, align 8
  %mapper = alloca %struct.Lambda_return_lambda_Mapper, align 8
  %1 = call { ptr, ptr } @Lambda_return_lambda_create_mapper()
  %2 = getelementptr inbounds { ptr, ptr }, ptr %0, i32 0, i32 0
  %3 = extractvalue { ptr, ptr } %1, 0
  store ptr %3, ptr %2, align 8
  %4 = getelementptr inbounds { ptr, ptr }, ptr %0, i32 0, i32 1
  %5 = extractvalue { ptr, ptr } %1, 1
  store ptr %5, ptr %4, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %mapper, ptr align 8 %0, i64 16, i1 false)
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_return_lambda_create_mapper__lambda0(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %x, align 4
  %1 = mul i32 %0, 2
  ret i32 %1
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Block Body", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_block_body.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_block_body_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_block_body_main() #0 {
entry:
  %cmp = alloca %struct.Lambda_block_body_Comparator, align 8
  store { ptr, ptr } { ptr @Lambda_block_body_main__lambda0, ptr null }, ptr %cmp, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_block_body_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Inline Body", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_inline_body.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_inline_body_Comparator = type { ptr, ptr }
%struct.Lambda_inline_body_Mapper = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_inline_body_main() #0 {
entry:
  %cmp = alloca %struct.Lambda_inline_body_Comparator, align 8
  %mapper = alloca %struct.Lambda_inline_body_Mapper, align 8
  store { ptr, ptr } { ptr @Lambda_inline_body_main__lambda0, ptr null }, ptr %cmp, align 8
  store { ptr, ptr } { ptr @Lambda_inline_body_main__lambda1, ptr null }, ptr %mapper, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_inline_body_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

; Function Attrs: convergent
define private i32 @Lambda_inline_body_main__lambda1(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %x, align 4
  %1 = mul i32 %0, 2
  ret i32 %1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Explicit Types", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_explicit_types.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_explicit_types_Comparator = type { ptr, ptr }

; Function Attrs: convergent
define void @Lambda_explicit_types_main() #0 {
entry:
  %mapper = alloca { ptr, ptr }, align 8
  %identity = alloca { ptr, ptr }, align 8
  %cmp = alloca %struct.Lambda_explicit_types_Comparator, align 8
  store { ptr, ptr } { ptr @Lambda_explicit_types_main__lambda0, ptr null }, ptr %mapper, align 8
  store { ptr, ptr } { ptr @Lambda_explicit_types_main__lambda1, ptr null }, ptr %identity, align 8
  store { ptr, ptr } { ptr @Lambda_explicit_types_main__lambda2, ptr null }, ptr %cmp, align 8
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_explicit_types_main__lambda0(i32 noundef %"arguments[0].x", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %x = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].x", ptr %x, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %x, align 4
  %1 = mul i32 %0, 2
  ret i32 %1
}

; Function Attrs: convergent
define private i32 @Lambda_explicit_types_main__lambda1(i32 noundef %"arguments[0].value", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %value = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].value", ptr %value, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %value, align 4
  ret i32 %0
}

; Function Attrs: convergent
define private i32 @Lambda_explicit_types_main__lambda2(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %a, align 4
  %1 = load i32, ptr %b, align 4
  %2 = sub i32 %0, %1
  ret i32 %2
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Lambda Mixed", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_mixed.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Lambda_mixed_Comparator = type { ptr, ptr }
%struct.Lambda_mixed_main__lambda0__environment = type { i32 }
%struct.Lambda_mixed_Mapper = type { ptr, ptr }

; Function Attrs: convergent
define i32 @Lambda_mixed_apply(ptr %"arguments[0].cmp_0", ptr %"arguments[0].cmp_1", i32 noundef %"arguments[1].x", i32 noundef %"arguments[2].y") #0 {
entry:
  %cmp = alloca %struct.Lambda_mixed_Comparator, align 8
  %x = alloca i32, align 4
  %y = alloca i32, align 4
  %0 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 0
  store ptr %"arguments[0].cmp_0", ptr %0, align 8
  %1 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 1
  store ptr %"arguments[0].cmp_1", ptr %1, align 8
  store i32 %"arguments[1].x", ptr %x, align 4
  store i32 %"arguments[2].y", ptr %y, align 4
  %2 = load %struct.Lambda_mixed_Comparator, ptr %cmp, align 8
  %lambda_function_pointer = extractvalue %struct.Lambda_mixed_Comparator %2, 0
  %lambda_user_data = extractvalue %struct.Lambda_mixed_Comparator %2, 1
  %3 = load i32, ptr %x, align 4
  %4 = load i32, ptr %y, align 4
  %5 = call i32 %lambda_function_pointer(i32 noundef %3, i32 noundef %4, ptr noundef %lambda_user_data)
  ret i32 %5
}

; Function Attrs: convergent
define void @Lambda_mixed_main() #0 {
entry:
  %base = alloca i32, align 4
  %main__lambda0__environment = alloca %struct.Lambda_mixed_main__lambda0__environment, align 4
  %cmp = alloca %struct.Lambda_mixed_Comparator, align 8
  %mapped = alloca %struct.Lambda_mixed_Mapper, align 8
  %result = alloca i32, align 4
  store i32 100, ptr %base, align 4
  %0 = load i32, ptr %base, align 4
  %1 = getelementptr inbounds nuw %struct.Lambda_mixed_main__lambda0__environment, ptr %main__lambda0__environment, i32 0, i32 0
  store i32 %0, ptr %1, align 4
  %2 = insertvalue { ptr, ptr } { ptr @Lambda_mixed_main__lambda0, ptr undef }, ptr %main__lambda0__environment, 1
  store { ptr, ptr } %2, ptr %cmp, align 8
  store { ptr, ptr } { ptr @Lambda_mixed_main__lambda1, ptr null }, ptr %mapped, align 8
  %3 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 0
  %4 = load ptr, ptr %3, align 8
  %5 = getelementptr inbounds { ptr, ptr }, ptr %cmp, i32 0, i32 1
  %6 = load ptr, ptr %5, align 8
  %7 = call i32 @Lambda_mixed_apply(ptr %4, ptr %6, i32 noundef 10, i32 noundef 3)
  store i32 %7, ptr %result, align 4
  ret void
}

; Function Attrs: convergent
define private i32 @Lambda_mixed_main__lambda0(i32 noundef %"arguments[0].a", i32 noundef %"arguments[1].b", ptr noundef %"arguments[2].user_data") #0 {
entry:
  %a = alloca i32, align 4
  %b = alloca i32, align 4
  %user_data = alloca ptr, align 8
  %base = alloca i32, align 4
  store i32 %"arguments[0].a", ptr %a, align 4
  store i32 %"arguments[1].b", ptr %b, align 4
  store ptr %"arguments[2].user_data", ptr %user_data, align 8
  %0 = load ptr, ptr %user_data, align 8
  %1 = getelementptr inbounds %struct.Lambda_mixed_main__lambda0__environment, ptr %0, i32 0, i32 0
  %2 = load i32, ptr %1, align 4
  store i32 %2, ptr %base, align 4
  %3 = load i32, ptr %a, align 4
  %4 = load i32, ptr %b, align 4
  %5 = sub i32 %3, %4
  %6 = load i32, ptr %base, align 4
  %7 = add i32 %5, %6
  ret i32 %7
}

; Function Attrs: convergent
define private i32 @Lambda_mixed_main__lambda1(i32 noundef %"arguments[0].v", ptr noundef %"arguments[1].user_data") #0 {
entry:
  %v = alloca i32, align 4
  %user_data = alloca ptr, align 8
  store i32 %"arguments[0].v", ptr %v, align 4
  store ptr %"arguments[1].user_data", ptr %user_data, align 8
  %0 = load i32, ptr %v, align 4
  %1 = mul i32 %0, 2
  ret i32 %1
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Address Of Dereferenced Place", "[LLVM_IR]")
  {
    char const* const input_file = "address_of_dereferenced_place.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define ptr @Address_of_dereferenced_place_set_second(ptr noundef %"arguments[0].values", ptr noundef %"arguments[1].value") #0 {
entry:
  %values = alloca ptr, align 8
  %value = alloca ptr, align 8
  %element = alloca ptr, align 8
  %parenthesized = alloca ptr, align 8
  store ptr %"arguments[0].values", ptr %values, align 8
  store ptr %"arguments[1].value", ptr %value, align 8
  %0 = load ptr, ptr %values, align 8
  %array_element_pointer = getelementptr [4 x i32], ptr %0, i32 0, i32 1
  store ptr %array_element_pointer, ptr %element, align 8
  %1 = load ptr, ptr %element, align 8
  store i32 5, ptr %1, align 4
  %2 = load ptr, ptr %value, align 8
  store ptr %2, ptr %parenthesized, align 8
  %3 = load ptr, ptr %parenthesized, align 8
  store i32 6, ptr %3, align 4
  %4 = load ptr, ptr %value, align 8
  ret ptr %4
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Address Of Access On Call Result", "[LLVM_IR]")
  {
    char const* const input_file = "address_of_access_on_call_result.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
%struct.Address_of_access_on_call_result_Pair = type { i32, i32 }

; Function Attrs: convergent
define void @Address_of_access_on_call_result_set_values(ptr noundef %"arguments[0].raw", ptr noundef %"arguments[1].pairs") #0 {
entry:
  %raw = alloca ptr, align 8
  %pairs = alloca ptr, align 8
  %element = alloca ptr, align 8
  %direct = alloca ptr, align 8
  %second = alloca ptr, align 8
  store ptr %"arguments[0].raw", ptr %raw, align 8
  store ptr %"arguments[1].pairs", ptr %pairs, align 8
  %0 = load ptr, ptr %raw, align 8
  %1 = call ptr @Address_of_access_on_call_result_bytes(ptr noundef %0)
  %array_element_pointer = getelementptr i8, ptr %1, i64 3
  store ptr %array_element_pointer, ptr %element, align 8
  %2 = load ptr, ptr %element, align 8
  store i8 7, ptr %2, align 1
  %3 = load ptr, ptr %raw, align 8
  %array_element_pointer1 = getelementptr i8, ptr %3, i64 2
  store ptr %array_element_pointer1, ptr %direct, align 8
  %4 = load ptr, ptr %direct, align 8
  store i8 5, ptr %4, align 1
  %5 = load ptr, ptr %pairs, align 8
  %6 = call ptr @Address_of_access_on_call_result_get_second_pair(ptr noundef %5)
  %7 = getelementptr inbounds %struct.Address_of_access_on_call_result_Pair, ptr %6, i32 0, i32 1
  store ptr %7, ptr %second, align 8
  %8 = load ptr, ptr %second, align 8
  store i32 7, ptr %8, align 4
  ret void
}

; Function Attrs: convergent
define private ptr @Address_of_access_on_call_result_get_second_pair(ptr noundef %"arguments[0].pairs") #0 {
entry:
  %pairs = alloca ptr, align 8
  store ptr %"arguments[0].pairs", ptr %pairs, align 8
  %0 = load ptr, ptr %pairs, align 8
  %array_element_pointer = getelementptr [2 x %struct.Address_of_access_on_call_result_Pair], ptr %0, i32 0, i32 1
  ret ptr %array_element_pointer
}

; Function Attrs: convergent
define private ptr @Address_of_access_on_call_result_bytes(ptr noundef %"arguments[0].raw") #0 {
entry:
  %raw = alloca ptr, align 8
  store ptr %"arguments[0].raw", ptr %raw, align 8
  %0 = load ptr, ptr %raw, align 8
  ret ptr %0
}

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  TEST_CASE("Compile Index Array Returned By Value", "[LLVM_IR]")
  {
    char const* const input_file = "index_array_returned_by_value.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"(
; Function Attrs: convergent
define [64 x i8] @Index_array_returned_by_value_large_flags(i64 noundef %"arguments[0].first") #0 {
entry:
  %first = alloca i64, align 8
  %values = alloca [64 x i8], align 1
  store i64 %"arguments[0].first", ptr %first, align 8
  call void @llvm.memset.p0.i64(ptr align 1 %values, i8 0, i64 64, i1 false)
  %0 = load i64, ptr %first, align 8
  %array_element_pointer = getelementptr [64 x i8], ptr %values, i32 0, i64 %0
  store i8 1, ptr %array_element_pointer, align 1
  %1 = load [64 x i8], ptr %values, align 1
  ret [64 x i8] %1
}

; Function Attrs: convergent
define i1 @Index_array_returned_by_value_flag_at(i64 noundef %"arguments[0].index") #0 {
entry:
  %index = alloca i64, align 8
  %copy = alloca [4 x i8], align 1
  %array_value = alloca [4 x i8], align 1
  %array_value4 = alloca [64 x i8], align 1
  store i64 %"arguments[0].index", ptr %index, align 8
  %0 = call [4 x i8] @Index_array_returned_by_value_small_flags()
  store [4 x i8] %0, ptr %copy, align 1
  %1 = load i64, ptr %index, align 8
  %array_element_pointer = getelementptr [4 x i8], ptr %copy, i32 0, i64 %1
  %2 = load i8, ptr %array_element_pointer, align 1
  %3 = trunc i8 %2 to i1
  br i1 %3, label %logical_and_rhs1, label %logical_and_end2

logical_and_rhs:                                  ; preds = %logical_and_end2
  %4 = load i64, ptr %index, align 8
  %5 = load i64, ptr %index, align 8
  %6 = call [64 x i8] @Index_array_returned_by_value_large_flags(i64 noundef %5)
  store [64 x i8] %6, ptr %array_value4, align 1
  %array_element_pointer5 = getelementptr [64 x i8], ptr %array_value4, i32 0, i64 %4
  %7 = load i8, ptr %array_element_pointer5, align 1
  %8 = trunc i8 %7 to i1
  br label %logical_and_end

logical_and_end:                                  ; preds = %logical_and_rhs, %logical_and_end2
  %9 = phi i1 [ false, %logical_and_end2 ], [ %8, %logical_and_rhs ]
  %10 = zext i1 %9 to i8
  %11 = trunc i8 %10 to i1
  ret i1 %11

logical_and_rhs1:                                 ; preds = %entry
  %12 = load i64, ptr %index, align 8
  %13 = call [4 x i8] @Index_array_returned_by_value_small_flags()
  store [4 x i8] %13, ptr %array_value, align 1
  %array_element_pointer3 = getelementptr [4 x i8], ptr %array_value, i32 0, i64 %12
  %14 = load i8, ptr %array_element_pointer3, align 1
  %15 = trunc i8 %14 to i1
  br label %logical_and_end2

logical_and_end2:                                 ; preds = %logical_and_rhs1, %entry
  %16 = phi i1 [ false, %entry ], [ %15, %logical_and_rhs1 ]
  %17 = zext i1 %16 to i8
  %18 = trunc i8 %17 to i1
  br i1 %18, label %logical_and_rhs, label %logical_and_end
}

; Function Attrs: convergent
define private [4 x i8] @Index_array_returned_by_value_small_flags() #0 {
entry:
  %values = alloca [4 x i8], align 1
  %array_element_pointer = getelementptr [4 x i8], ptr %values, i32 0, i32 0
  store i8 0, ptr %array_element_pointer, align 1
  %array_element_pointer1 = getelementptr [4 x i8], ptr %values, i32 0, i32 1
  store i8 1, ptr %array_element_pointer1, align 1
  %array_element_pointer2 = getelementptr [4 x i8], ptr %values, i32 0, i32 2
  store i8 0, ptr %array_element_pointer2, align 1
  %array_element_pointer3 = getelementptr [4 x i8], ptr %values, i32 0, i32 3
  store i8 1, ptr %array_element_pointer3, align 1
  %0 = load [4 x i8], ptr %values, align 1
  ret [4 x i8] %0
}

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i64(ptr writeonly captures(none), i8, i64, i1 immarg) #1

attributes #0 = { convergent "no-trapping-math"="true" "stack-protector-buffer-size"="0" "target-features"="+cx8,+mmx,+sse,+sse2,+x87" }
attributes #1 = { nocallback nofree nounwind willreturn memory(argmem: write) }
)";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir, { .target_triple = "x86_64-pc-windows-msvc" });
  }

  // Clang gives a bare array of 17 to 64 bytes no class on SysV, which dropped the returned value.
  TEST_CASE("Compile Array Returned By Value x86_64-pc-linux-gnu", "[LLVM_IR]")
  {
    std::string const llvm_ir = create_llvm_ir_body("array_returned_by_value_sizes.iris", {}, { .target_triple = "x86_64-pc-linux-gnu" });
    INFO(llvm_ir);

    CHECK(llvm_ir.contains("define { i64, i64 } @Array_returned_by_value_sizes_bytes_16("));
    CHECK(llvm_ir.contains("call { i64, i64 } @Array_returned_by_value_sizes_bytes_16("));

    for (int const size : { 17, 64, 65 })
    {
      CHECK(llvm_ir.contains(std::format("define void @Array_returned_by_value_sizes_bytes_{}(ptr dead_on_unwind noalias writable sret([{} x i8])", size, size)));
      CHECK(llvm_ir.contains(std::format("call void @Array_returned_by_value_sizes_bytes_{}(ptr dead_on_unwind noalias writable sret([{} x i8])", size, size)));
    }
  }

  TEST_CASE("Compile Lambda Declaration Only", "[LLVM_IR][Lambda]")
  {
    char const* const input_file = "lambda_declaration.iris";

    std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const module_name_to_file_path_map
    {
    };

    char const* const expected_llvm_ir = R"()";

    test_create_llvm_module(input_file, module_name_to_file_path_map, expected_llvm_ir);
  }

  // Unoptimized builds keep every copy the code asks for, so a pipeline that binds elements by value
  // copies each one. Elements read only through their fields must be read in place instead.
  TEST_CASE("Pipelines do not copy elements in unoptimized builds", "[LLVM_IR][Pipeline]")
  {
    std::array<std::string_view, 5> const function_names
    {
      "count_alive",
      "sum_alive_mass",
      "sum_constant_mass",
      "any_heavy",
      "add_mass",
    };

    for (bool const enable_bounds_checks : { false, true })
    {
      Test_options const test_options
      {
        .enable_bounds_checks = enable_bounds_checks,
      };

      std::string const llvm_ir = create_llvm_ir_body("pipeline_no_copy.iris", {}, test_options);
      std::regex const element_copy{ R"(llvm\.memcpy[^\n]*i64 128, i1)" };

      for (std::string_view const function_name : function_names)
      {
        CAPTURE(function_name, enable_bounds_checks);

        std::optional<std::string> const function = get_function_definition(llvm_ir, std::format("Pipeline_no_copy_{}", function_name));
        REQUIRE(function.has_value());

        INFO(function.value());
        CHECK(!std::regex_search(function.value(), element_copy));
      }

      std::optional<std::string> const control = get_function_definition(llvm_ir, "Pipeline_no_copy_sum_mass_through_a_call");
      REQUIRE(control.has_value());
      INFO(control.value());
      CHECK(std::regex_search(control.value(), element_copy));
    }
  }

  // A pipeline is meant to cost nothing: after optimization it must be the very loop one would write
  // by hand. The two versions are in separate modules so that MergeFunctionsPass cannot fold one into
  // the other, and are compared after canonicalizing names.
  TEST_CASE("Pipelines compile to the same optimized code as the hand-written loops", "[LLVM_IR][Pipeline]")
  {
    std::array<std::string_view, 11> const function_names
    {
      "sum_of_even_squares",
      "weighted_sum",
      "count_large",
      "any_negative",
      "keep_positive",
      "sum_of_x",
      "sum_of_moving_z",
      "sum_of_even_rows",
      "advance",
      "sum_of_odd_cubes",
      "odd_squares",
    };

    for (bool const enable_bounds_checks : { false, true })
    {
      Test_options const test_options
      {
        .enable_bounds_checks = enable_bounds_checks,
        .is_optimized = true,
      };

      std::string const pipeline_llvm_ir = create_llvm_ir_body("pipeline_zero_cost.iris", {}, test_options);
      std::string const hand_written_llvm_ir = create_llvm_ir_body("pipeline_zero_cost_hand_written.iris", {}, test_options);

      for (std::string_view const function_name : function_names)
      {
        CAPTURE(function_name, enable_bounds_checks);

        std::string const pipeline_function_name = std::format("Pipeline_zero_cost_{}", function_name);
        std::string const hand_written_function_name = std::format("Pipeline_zero_cost_hand_written_{}", function_name);

        std::optional<std::string> const pipeline_function = get_function_definition(pipeline_llvm_ir, pipeline_function_name);
        std::optional<std::string> const hand_written_function = get_function_definition(hand_written_llvm_ir, hand_written_function_name);

        REQUIRE(pipeline_function.has_value());
        REQUIRE(hand_written_function.has_value());

        bool const is_same_code = are_same_function_code(pipeline_function.value(), pipeline_function_name, hand_written_function.value(), hand_written_function_name);
        INFO("Pipeline:\n" << pipeline_function.value() << "\nHand-written:\n" << hand_written_function.value());
        CHECK(is_same_code);
      }
    }
  }
}
