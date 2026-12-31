#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

import iris.core;
import iris.core.declarations;
import iris.c_header_exporter;
import iris.json_serializer.operators;
import iris.parser.convertor;

using iris::json::operators::operator<<;

#include <catch2/catch_all.hpp>

namespace iris::c
{
    static std::pmr::string get_module_namespace(
        std::string_view const core_module_name
    )
    {
        std::pmr::string module_namespace{core_module_name};
        std::replace(module_namespace.begin(), module_namespace.end(), '.', '_');
        return module_namespace;
    }

    static std::pmr::string create_expected_c_header_content(
        std::string_view const module_name,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths,
        std::string_view const content
    )
    {
        constexpr char const* const template_string =
            "#ifndef IRIS_HEADER_{}\n"
            "#define IRIS_HEADER_{}\n\n"
            "{}\n"
            "#ifdef __cplusplus\n"
            "extern \"C\" {{\n"
            "#endif\n"
            "{}\n"
            "#ifdef __cplusplus\n"
            "}}\n"
            "#endif\n\n"
            "#endif\n";

        std::stringstream include_stream;
        include_stream << "#include <iris_builtin.h>\n\n";

        std::filesystem::path const build_include_path = "build/include";
        for (std::pair<std::pmr::string const, std::filesystem::path> const& pair : dependencies_c_file_paths)
        {
            std::filesystem::path const relative_path = std::filesystem::relative(pair.second, build_include_path);
            include_stream << "#include <" << relative_path.generic_string() << ">\n";
        }

        if (!dependencies_c_file_paths.empty())
            include_stream << '\n';
        include_stream << "#include <stdint.h>\n";
        std::string const includes = include_stream.str();

        std::pmr::string const include_guard_name = get_module_namespace(module_name);
        return std::pmr::string{std::vformat(template_string, std::make_format_args(include_guard_name, include_guard_name, includes, content))};
    }

    static void test_c_exporter(
        std::string_view const source,
        std::pmr::unordered_map<std::pmr::string, std::string_view> const dependencies,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths,
        std::string_view const expected_content
    )
    {
        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        std::pmr::unordered_map<std::pmr::string, iris::Module> core_module_dependencies;
        core_module_dependencies.reserve(dependencies.size());

        for (std::pair<std::pmr::string const, std::string_view> const& dependency : dependencies)
        {
            std::optional<iris::Module> core_module_dependency = iris::parser::parse_and_convert_to_module(dependency.second, std::nullopt, {}, {});
            REQUIRE(core_module_dependency.has_value());

            core_module_dependencies[dependency.first] = std::move(core_module_dependency.value());
        }

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        for (std::pair<std::pmr::string const, iris::Module> const& pair : core_module_dependencies)
            iris::add_declarations(declaration_database, pair.second);
        iris::add_declarations(declaration_database, core_module.value());

        std::pmr::string const full_expected_content = create_expected_c_header_content(core_module->name, dependencies_c_file_paths, expected_content);

        Exported_c_header const exported_c_header = export_module_as_c_header(core_module.value(), declaration_database, dependencies_c_file_paths, "build/include", {}, {});
        CHECK(exported_c_header.content == full_expected_content);
    }

    static std::pmr::string export_c_header_content(
        std::string_view const source,
        std::pmr::unordered_map<std::pmr::string, std::string_view> const dependencies,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths,
        std::filesystem::path const& include_directory = "build/include"
    )
    {
        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        std::pmr::unordered_map<std::pmr::string, iris::Module> core_module_dependencies;
        core_module_dependencies.reserve(dependencies.size());

        for (std::pair<std::pmr::string const, std::string_view> const& dependency : dependencies)
        {
            std::optional<iris::Module> core_module_dependency = iris::parser::parse_and_convert_to_module(dependency.second, std::nullopt, {}, {});
            REQUIRE(core_module_dependency.has_value());

            core_module_dependencies[dependency.first] = std::move(core_module_dependency.value());
        }

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        for (std::pair<std::pmr::string const, iris::Module> const& pair : core_module_dependencies)
            iris::add_declarations(declaration_database, pair.second);
        iris::add_declarations(declaration_database, core_module.value());

        Exported_c_header const exported_c_header = export_module_as_c_header(core_module.value(), declaration_database, dependencies_c_file_paths, include_directory, {}, {});
        return exported_c_header.content;
    }

    static std::pmr::string create_c_type_instance_name_for_test(
        iris::Type_instance const& type_instance
    )
    {
        std::pmr::string const mangled_name = iris::mangle_type_instance_name(type_instance);
        std::string_view const separator = iris::get_mangled_instance_separator();

        std::string_view suffix = mangled_name;
        std::size_t const first_separator_location = mangled_name.find(separator);
        if (first_separator_location != std::string_view::npos)
            suffix = std::string_view{mangled_name}.substr(first_separator_location + separator.size());

        std::pmr::string result;
        result.reserve(type_instance.type_constructor.module_reference.name.size() + 1 + suffix.size());

        for (char const character : type_instance.type_constructor.module_reference.name)
            result.push_back(character == '.' ? '_' : character);

        result.push_back('_');

        for (char const character : suffix)
            result.push_back(character == '.' ? '_' : character);

        return result;
    }

    static std::pmr::string create_expected_cpp_header_content(
        std::string_view const module_name,
        std::filesystem::path const& c_header_file_path,
        std::string_view const content
    )
    {
        constexpr char const* const template_string =
            "#ifndef IRIS_HEADER_{}\n"
            "#define IRIS_HEADER_{}\n\n"
            "#include <{}>\n"
            "{}\n"
            "#endif\n";

        std::pmr::string const include_guard_name = get_module_namespace(module_name) + "_HPP";
        std::filesystem::path const relative_path = std::filesystem::relative(c_header_file_path, "build/include");
        std::string const relative_path_string = relative_path.generic_string();
        return std::pmr::string{std::vformat(template_string, std::make_format_args(include_guard_name, include_guard_name, relative_path_string, content))};
    }

    static void test_cpp_exporter(
        std::string_view const source,
        std::filesystem::path const& c_header_file_path,
        std::string_view const expected_content
    )
    {
        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        std::pmr::string const full_expected_content = create_expected_cpp_header_content(core_module->name, c_header_file_path, expected_content);

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, core_module.value());

        Exported_cpp_header const exported_cpp_header = export_module_as_cpp_header(core_module.value(), declaration_database, c_header_file_path, "build/include", {}, {});
        CHECK(exported_cpp_header.content == full_expected_content);
    }

    TEST_CASE("Export C_string type", "[C_header_exporter][C_string]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export function get_name(prefix: C_string, suffix: Optional::<C_string>) -> (result: C_string);
export function find_name(names: *C_string) -> (result: Optional::<C_string>);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=get_name kind=function */
C_string my_namespace_get_name(C_string prefix, Optional_C_string suffix);
/** IRIS_META v=1 module=my.namespace name=find_name kind=function */
Optional_C_string my_namespace_find_name(C_string const* IRIS_NONNULL names IRIS_LIFETIMEBOUND);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export the lifetime dependencies of functions", "[C_header_exporter][Lifetimes]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export function pick(a: *Int32, count: Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a;
export function get_first(values: Array_slice::<Int32>, index: Uint64) -> (result: *Int32);
export function find(name: String_view) -> (result: *Int32)
    where result is_independent;
export function read(value: *Int32) -> (result: Int32);
export function dereference(value: **Int32) -> (result: *Int32)
    where result depends_on *value;
export function missing_clause(a: *Int32, b: *Int32) -> (result: *Int32);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=pick kind=function */
int32_t const* IRIS_NONNULL my_namespace_pick(int32_t const* IRIS_NONNULL a IRIS_LIFETIMEBOUND, int32_t count, int32_t const* IRIS_NONNULL b);
/** IRIS_META v=1 module=my.namespace name=get_first kind=function */
int32_t const* IRIS_NONNULL my_namespace_get_first(struct Array_slice_Int32 values IRIS_LIFETIMEBOUND, uint64_t index);
/** IRIS_META v=1 module=my.namespace name=find kind=function */
int32_t const* IRIS_NONNULL my_namespace_find(String_view name);
/** IRIS_META v=1 module=my.namespace name=read kind=function */
int32_t my_namespace_read(int32_t const* IRIS_NONNULL value);
/** IRIS_META v=1 module=my.namespace name=dereference kind=function */
int32_t const* IRIS_NONNULL my_namespace_dereference(int32_t const* IRIS_NONNULL const* IRIS_NONNULL value);
/** IRIS_META v=1 module=my.namespace name=missing_clause kind=function */
int32_t const* IRIS_NONNULL my_namespace_missing_clause(int32_t const* IRIS_NONNULL a, int32_t const* IRIS_NONNULL b);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export enums", "[C_header_exporter][Enum]")
    {
        std::string_view const source = R"RAW(module my.namespace;

enum Internal
{
    A,
    B,
}

export enum Kind
{
    Circle = 1,
    Box,
    Both = Circle + Box * 2,
    Flag = 1 << 4,
    After_flag,
    Negative = -3,
    Inverted = ~(1 | 2),
    Hexadecimal = 0x10,
    With_suffix = 7i32,
}

@unique_name("Named")
export enum With_unique_name
{
    Lowest = -2147483648,
}

export struct Holder
{
    kind: Kind = Kind.Circle;
    kinds: Array_slice::<Kind> = {};
    maybe_kind: Optional::<Kind> = {};
}
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});

        auto const check_contains = [&](std::string_view const expected) -> void
        {
            CAPTURE(expected, content);
            CHECK(content.find(expected) != std::pmr::string::npos);
        };

        check_contains(R"RAW(
/** IRIS_META v=1 module=my.namespace name=Kind kind=enum */
typedef enum my_namespace_Kind
{
    my_namespace_Kind_Circle = 1,
    my_namespace_Kind_Box = 2,
    my_namespace_Kind_Both = 5,
    my_namespace_Kind_Flag = 16,
    my_namespace_Kind_After_flag = 17,
    my_namespace_Kind_Negative = -3,
    my_namespace_Kind_Inverted = -4,
    my_namespace_Kind_Hexadecimal = 16,
    my_namespace_Kind_With_suffix = 7,
} my_namespace_Kind;

struct Array_slice_my_namespace_Kind
{
    my_namespace_Kind* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW");
        check_contains("    my_namespace_Internal_A = 0,\n    my_namespace_Internal_B = 1,\n");
        check_contains("typedef enum Named\n{\n    Named_Lowest = -2147483647 - 1,\n} Named;\n");
        check_contains("    my_namespace_Kind kind;\n    struct Array_slice_my_namespace_Kind kinds;\n    struct Optional_my_namespace_Kind maybe_kind;\n");

        // C needs the enum before the struct that contains it.
        CHECK(content.find("typedef enum my_namespace_Kind") < content.find("struct Optional_my_namespace_Kind"));
    }

    TEST_CASE("Enum values can use constants of the module and of its imports", "[C_header_exporter][Enum]")
    {
        std::string_view const source = R"RAW(module my.namespace;

import my.constants as constants;

var g_first = 10;

export enum Kind
{
    First = g_first,
    Second = constants.g_second + 1,
}
)RAW";

        std::string_view const constants = R"RAW(module my.constants;

export var g_second = 20;
)RAW";

        std::pmr::string const content = export_c_header_content(source, { { "my.constants", constants } }, { { "my.constants", "build/include/my/constants.h" } });
        CAPTURE(content);
        CHECK(content.find("    my_namespace_Kind_First = 10,\n    my_namespace_Kind_Second = 21,\n") != std::pmr::string::npos);
    }

    TEST_CASE("Exporting an enum whose values cannot be evaluated is an error", "[C_header_exporter][Enum]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export enum Kind
{
    First = 1 / 0,
}
)RAW";

        CHECK_THROWS_AS(export_c_header_content(source, {}, {}), iris::c::Export_error);
    }

    TEST_CASE("Optional and Fixed_capacity_array structs come after the types they contain", "[C_header_exporter][Optional]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export struct Holder
{
    points: Fixed_capacity_array::<Point, 4> = {};
}

export struct Point
{
    x: Int32 = 0;
}

export function find() -> (point: Optional::<Holder>);
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CAPTURE(content);

        std::array<std::string_view, 5> const expected_order
        {
            "\nstruct my_namespace_Point\n",
            "\nstruct Fixed_capacity_array_my_namespace_Point_4\n",
            "\nstruct my_namespace_Holder\n",
            "\nstruct Optional_my_namespace_Holder\n",
            " my_namespace_find(",
        };

        std::size_t position = 0;
        for (std::string_view const text : expected_order)
        {
            CAPTURE(text);
            position = content.find(text, position);
            REQUIRE(position != std::pmr::string::npos);
        }
    }

    TEST_CASE("Export aliases as typedefs", "[C_header_exporter][Alias]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export using Numbers = Constant_array::<Int32, 4>;
export using Callback = function<(node: *Node) -> (result: Id)>;
export using Id = Uint32;
// These have no C type, so they are left out.
export using Wide = Soa_array_view::<Node>;
export using Wide_2 = Wide;

export struct Node
{
    id: Id = 0u32;
    callback: Callback = null;
    ids: Array_slice::<Id> = {};
}
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CAPTURE(content);

        std::array<std::string_view, 6> const expected_order
        {
            "/** IRIS_META v=1 module=my.namespace name=Numbers kind=alias */\ntypedef int32_t my_namespace_Numbers[4];\n",
            "\nstruct my_namespace_Node;\n",
            "/** IRIS_META v=1 module=my.namespace name=Id kind=alias */\ntypedef uint32_t my_namespace_Id;\n",
            "/** IRIS_META v=1 module=my.namespace name=Callback kind=alias */\ntypedef my_namespace_Id(",
            "my_namespace_Callback)(struct my_namespace_Node const* IRIS_NONNULL node);\n",
            "    my_namespace_Id id;\n    my_namespace_Callback callback;\n    struct Array_slice_my_namespace_Id ids;\n",
        };

        for (std::string_view const text : expected_order)
        {
            CAPTURE(text);
            std::size_t const position = content.find(text);
            REQUIRE(position != std::pmr::string::npos);
            CHECK(content.find(text, position + 1) == std::pmr::string::npos);
        }

        CHECK(!content.contains("Wide"));

        // The types that an alias uses come first.
        CHECK(content.find("name=Id kind=alias") < content.find("name=Callback kind=alias"));
        CHECK(content.find("\nstruct my_namespace_Node;\n") < content.find("name=Callback kind=alias"));
    }

    TEST_CASE("The include guard is not the name of a declaration, member or parameter", "[C_header_exporter]")
    {
        std::string_view const source = R"(module shapes;

export struct Drawing
{
    shapes: Int32 = 0;
}

export function count(shapes: Int32) -> (result: Int32)
{
    return shapes;
}
)";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CHECK(content.starts_with("#ifndef IRIS_HEADER_shapes\n#define IRIS_HEADER_shapes\n"));
        CHECK(content.find("#define shapes\n") == std::pmr::string::npos);
        CHECK(content.find("int32_t shapes;") != std::pmr::string::npos);
        CHECK(content.find("int32_t shapes)") != std::pmr::string::npos);
    }

    TEST_CASE("Declare a struct before the first function that uses it", "[C_header_exporter]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export struct Table
{
    visit: function<(node: *Node) -> ()> = null;
    next: Optional::<*Table> = {};
}

export struct Node
{
    x: Int32 = 0;
}
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CAPTURE(content);

        std::size_t const position = content.find("\nstruct my_namespace_Node;\n");
        REQUIRE(position != std::pmr::string::npos);
        CHECK(position < content.find("\nstruct my_namespace_Table\n{\n"));
        CHECK(content.find("\nstruct my_namespace_Table;\n") == std::pmr::string::npos);
    }

    TEST_CASE("Export functions with every type to a C++ header", "[C_header_exporter][Cpp_header]")
    {
        std::string_view const source = R"RAW(module my.namespace;

import my.library as library;

export using Id = Uint32;

export struct Node
{
    x: Int32 = 0;
}

export function get(id: Id, count: Optional::<Int32>, node: Optional::<*Node>, nodes: Array_slice::<Node>, ids: Array_slice::<Id>) -> (result: Fixed_capacity_array::<Node, 2>);
export function use(box: *library.Box, boxes: Array_slice::<library.Box>, vector: Simd::<Float32, 4>) -> ();
)RAW";

        std::string_view const library_source = R"RAW(module my.library;

export struct Box
{
    x: Int32 = 0;
}
)RAW";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());
        std::optional<iris::Module> const library_module = iris::parser::parse_and_convert_to_module(library_source, std::nullopt, {}, {});
        REQUIRE(library_module.has_value());

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, library_module.value());
        iris::add_declarations(declaration_database, core_module.value());

        Exported_cpp_header const header = export_module_as_cpp_header(core_module.value(), declaration_database, "build/include/my/module.h", "build/include", {}, {});
        CAPTURE(header.content);

        CHECK(header.content.contains("    using Id = ::my_namespace_Id;\n"));
        CHECK(header.content.contains("inline auto get(Id id, ::Optional_Int32 count, Node const* node, Array_slice_Node nodes, ::Array_slice_my_namespace_Id ids) -> ::Fixed_capacity_array_my_namespace_Node_2 {"));
        CHECK(header.content.contains("inline auto use(::my_library_Box const* box, ::Array_slice_my_library_Box boxes, "));
        CHECK(header.content.contains(" vector) -> void {"));
    }

    TEST_CASE("Export tagged unions to C headers", "[C_header_exporter][Tagged_union]")
    {
        std::string_view const source = R"RAW(module my.namespace;

import my.library as library;

export tagged_union Shape
{
    none;
    circle: Float32;
    box: library.Box;
}

@unique_name("My_command")
export tagged_union Command: library.Kind
{
    Quit;
    Draw: Shape;
}
)RAW";

        std::string_view const library_source = R"RAW(module my.library;

export enum Kind
{
    Quit = 3,
    Draw,
}

export struct Box
{
    x: Int32 = 0;
}
)RAW";

        std::pmr::string const content = export_c_header_content(source, { { "my.library", library_source } }, { { "my.library", "build/include/my/library.h" } });
        CAPTURE(content);

        CHECK(content.contains(R"RAW(/** IRIS_META v=1 module=my.namespace name=Shape kind=tagged_union data=Shape_tag { none; circle: Float32; box: my.library.Box; } */
struct my_namespace_Shape
{
    my_namespace_Shape_tag tag;
    union
    {
        float circle;
        struct my_library_Box box;
    } value;
};
)RAW"));
        CHECK(content.contains(R"RAW(/** IRIS_META v=1 module=my.namespace name=Command kind=tagged_union data=my.library.Kind { Quit; Draw: Shape; } */
struct My_command
{
    my_library_Kind tag;
    union
    {
        struct my_namespace_Shape Draw;
    } value;
};
)RAW"));
    }

    TEST_CASE("Exporting a type that C does not have is an error", "[C_header_exporter]")
    {
        std::string_view const type = GENERATE("Wide", "Soa_array::<Node, 4>", "Soa_array_view::<Node>", "Simd_mask::<Float32, 4>");
        CAPTURE(type);

        std::string const source = std::format("module my.namespace;\n\nexport struct Node\n{{\n    x: Int32 = 0;\n}}\n\nexport using Wide = Soa_array_view::<Node>;\n\nexport function take(value: {}) -> ();\n", type);

        try
        {
            export_c_header_content(source, {}, {});
            FAIL("Expected an error.");
        }
        catch (iris::c::Export_error const& error)
        {
            CHECK(std::string_view{error.what()}.starts_with("Cannot export"));
            REQUIRE(error.source_location.has_value());
            CHECK(error.source_location->range.start.line == 10);
        }
    }

    TEST_CASE("Export slices of every type", "[C_header_exporter][Array_slice]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export function take(
    floats: Array_slice::<Float32>,
    integers: Array_slice::<Int32>,
    pointers: Array_slice::<*mutable Int32>,
    slices: Array_slice::<Array_slice::<Float32>>,
    arrays: Array_slice::<Constant_array::<Int32, 2>>,
    optionals: Array_slice::<Optional::<Int32>>
) -> ();
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CAPTURE(content);

        auto const check_struct = [&](std::string_view const name, std::string_view const data) -> void
        {
            std::string const expected = std::format("#ifndef IRIS_DEFINED_{0}\n#define IRIS_DEFINED_{0}\nstruct {0}\n{{\n    {1} IRIS_COUNTED_BY(size);\n    uint64_t size;\n}};\n#endif\n", name, data);
            CAPTURE(expected);
            CHECK(content.find(expected) != std::pmr::string::npos);
        };

        check_struct("Array_slice_Float32", "float* IRIS_NULLABLE data");
        check_struct("Array_slice_mutable_pointer_to_Int32", "int32_t* IRIS_NONNULL* IRIS_NULLABLE data");
        check_struct("Array_slice_Array_slice_Float32", "struct Array_slice_Float32* IRIS_NULLABLE data");
        check_struct("Array_slice_Constant_array_Int32_2", "int32_t (* IRIS_NULLABLE data)[2]");
        check_struct("Array_slice_Optional_Int32", "struct Optional_Int32* IRIS_NULLABLE data");

        // iris_builtin.h has the slices of integers.
        CHECK(content.find("struct Array_slice_Int32\n") == std::pmr::string::npos);
        CHECK(content.find("struct Array_slice_Int32 integers") != std::pmr::string::npos);
    }

    TEST_CASE("Types that contain slices of later types come after a forward declaration", "[C_header_exporter][Array_slice]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export struct Node
{
    children: Array_slice::<Node> = {};
    maybe_children: Array_slice::<Optional::<Node>> = {};
}
)RAW";

        std::pmr::string const content = export_c_header_content(source, {}, {});
        CAPTURE(content);

        std::array<std::string_view, 6> const expected_order
        {
            "\nstruct my_namespace_Node;\n",
            "\nstruct Array_slice_my_namespace_Node\n{\n",
            "\nstruct Optional_my_namespace_Node;\n",
            "\nstruct Array_slice_Optional_my_namespace_Node\n{\n",
            "\nstruct my_namespace_Node\n{\n",
            "\nstruct Optional_my_namespace_Node\n{\n",
        };

        std::size_t position = 0;
        for (std::string_view const text : expected_order)
        {
            CAPTURE(text);
            position = content.find(text, position);
            REQUIRE(position != std::pmr::string::npos);
            CHECK(content.find(text, position + 1) == std::pmr::string::npos);
        }
    }

    TEST_CASE("Exporting a slice that has no C type is an error", "[C_header_exporter][Array_slice]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export function take(callbacks: Array_slice::<function<(a: Int32) -> ()>>) -> ();
)RAW";

        try
        {
            export_c_header_content(source, {}, {});
            FAIL("Expected an error.");
        }
        catch (iris::c::Export_error const& error)
        {
            CHECK(std::string_view{error.what()}.starts_with("Cannot export a slice of 'function<"));
            REQUIRE(error.source_location.has_value());
            CHECK(error.source_location->range.start.line == 3);
        }
    }

    TEST_CASE("Export Optional type", "[C_header_exporter][Optional]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export struct My_struct
{
    a: Optional::<Int32> = {};
    b: Optional::<*Int32> = {};
    c: *Int32 = null;
}
)RAW";

        std::string_view const expected = R"RAW(
#ifndef IRIS_DEFINED_Optional_Int32
#define IRIS_DEFINED_Optional_Int32
struct Optional_Int32
{
    int32_t value;
    bool has_value;
};
#endif

/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct raw_pointer_members=c */
struct my_namespace_My_struct
{
    struct Optional_Int32 a;
    int32_t const* IRIS_NULLABLE b;
    int32_t const* IRIS_NONNULL c;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(source, {}, {}, expected);
    }

    TEST_CASE("Export Fixed_capacity_array type", "[C_header_exporter][Fixed_capacity_array]")
    {
        std::string_view const source = R"RAW(module my.namespace;

export struct My_struct
{
    a: Fixed_capacity_array::<Int32, 4> = {};
    b: Fixed_capacity_array::<Optional::<Int32>, 2> = {};
}
)RAW";

        std::string_view const expected = R"RAW(
#ifndef IRIS_DEFINED_Fixed_capacity_array_Int32_4
#define IRIS_DEFINED_Fixed_capacity_array_Int32_4
struct Fixed_capacity_array_Int32_4
{
    int32_t values[4];
    uint64_t length;
};
#endif

#ifndef IRIS_DEFINED_Optional_Int32
#define IRIS_DEFINED_Optional_Int32
struct Optional_Int32
{
    int32_t value;
    bool has_value;
};
#endif

#ifndef IRIS_DEFINED_Fixed_capacity_array_Optional_Int32_2
#define IRIS_DEFINED_Fixed_capacity_array_Optional_Int32_2
struct Fixed_capacity_array_Optional_Int32_2
{
    struct Optional_Int32 values[2];
    uint64_t length;
};
#endif

/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    struct Fixed_capacity_array_Int32_4 a;
    struct Fixed_capacity_array_Optional_Int32_2 b;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(source, {}, {}, expected);
    }

    TEST_CASE("Export structs")
    {
        std::string_view const input = R"RAW(module my.namespace;
export struct My_struct
{
    a: Int32 = 0u64;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    int32_t a;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        std::string_view const cpp_expected = R"RAW(
namespace my::namespace
{
    using My_struct = ::my_namespace_My_struct;
    using Array_slice_My_struct = ::Array_slice_my_namespace_My_struct;
}
)RAW";

        test_c_exporter(input, {}, {}, expected);
        test_cpp_exporter(input, "input.h", cpp_expected);
    }

    TEST_CASE("Export structs with bitfields")
    {
        std::string_view const input = R"RAW(module my.namespace;
export struct Entity
{
    index: Uint32 = 0u32;
    archetype: Uint32 : 8 = 0u32;
    generation: Uint32 : 24 = 0u32;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Entity kind=struct */
struct my_namespace_Entity
{
    uint32_t index;
    uint32_t archetype : 8;
    uint32_t generation : 24;
};

struct Array_slice_my_namespace_Entity
{
    struct my_namespace_Entity* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export functions")
    {
        std::string_view const input = R"RAW(module my.namespace;
export struct My_struct
{
    a: Int32 = 0;
}

function my_private_function() -> ();

export function my_public_function(a: My_struct, b: *My_struct) -> (result: My_struct);
export function my_public_function_2() -> ();
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    int32_t a;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=my_public_function kind=function */
struct my_namespace_My_struct my_namespace_my_public_function(struct my_namespace_My_struct a, struct my_namespace_My_struct const* IRIS_NONNULL b);
/** IRIS_META v=1 module=my.namespace name=my_public_function_2 kind=function */
void my_namespace_my_public_function_2();
)RAW";

        std::string_view const cpp_expected = R"RAW(
namespace my::namespace
{
    using My_struct = ::my_namespace_My_struct;
    using Array_slice_My_struct = ::Array_slice_my_namespace_My_struct;

    inline auto my_public_function(My_struct a, My_struct const* b) -> My_struct { return ::my_namespace_my_public_function(a, b); }
    inline auto my_public_function_2() -> void { ::my_namespace_my_public_function_2(); }
}
)RAW";

        test_c_exporter(input, {}, {}, expected);
        test_cpp_exporter(input, "input.h", cpp_expected);
    }

    TEST_CASE("Export Constant_array")
    {
        std::string_view const input = R"RAW(module my.namespace;
export struct My_struct
{
    a: Constant_array::<Int32, 4> = [0, 1, 2, 3];
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    int32_t a[4];
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Array_slice")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct My_struct
{
    elements: Array_slice::<Int32> = {};
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    struct Array_slice_Int32 elements;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Function Pointers")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct Allocator
{
    allocate: function<(size: Uint64, alignment: Uint64) -> (memory: *mutable Void)> = null;
    deallocate: function<(memory: *mutable Void) -> ()> = null;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Allocator kind=struct */
struct my_namespace_Allocator
{
    void* IRIS_NONNULL(* IRIS_NULLABLE allocate)(uint64_t size, uint64_t alignment);
    void(* IRIS_NULLABLE deallocate)(void* IRIS_NONNULL memory);
};

struct Array_slice_my_namespace_Allocator
{
    struct my_namespace_Allocator* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export declarations in the correct order")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct My_node
{
    parent: *My_node = null;
}

export struct My_struct_a
{
    b: My_struct_b = {};
}

export struct My_struct_b
{
    v: Int32 = 0;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_node kind=struct raw_pointer_members=parent */
struct my_namespace_My_node
{
    struct my_namespace_My_node const* IRIS_NONNULL parent;
};

struct Array_slice_my_namespace_My_node
{
    struct my_namespace_My_node* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=My_struct_b kind=struct */
struct my_namespace_My_struct_b
{
    int32_t v;
};

struct Array_slice_my_namespace_My_struct_b
{
    struct my_namespace_My_struct_b* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=My_struct_a kind=struct */
struct my_namespace_My_struct_a
{
    struct my_namespace_My_struct_b b;
};

struct Array_slice_my_namespace_My_struct_a
{
    struct my_namespace_My_struct_a* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports includes")
    {
        std::string_view const module_a = R"RAW(module my_library.module_a;
export struct My_struct
{
    a: Int32 = 0;
}
)RAW";

        std::string_view const input = R"RAW(module my.namespace;

import my_library.module_a as ma;

export struct My_struct
{
    b: ma.My_struct = {};
}
)RAW";

        std::pmr::unordered_map<std::pmr::string, std::string_view> const dependencies
        {
            { "my_library.module_a", module_a }
        };

        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths
        {
            { "my_library.module_a", std::filesystem::path{"build/include/my_library/module_a.h"} }
        };

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=My_struct kind=struct */
struct my_namespace_My_struct
{
    struct my_library_module_a_My_struct b;
};

struct Array_slice_my_namespace_My_struct
{
    struct my_namespace_My_struct* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, dependencies, dependencies_c_file_paths, expected);
    }

    TEST_CASE("Exports instantiated types")
    {
        std::string_view const input = R"RAW(module my.namespace;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export using Vector3f32 = Vector3::<Float32>;

export struct Transformf32
{
    translation: Vector3f32 = {};
}
)RAW";

        std::pmr::unordered_map<std::pmr::string, std::string_view> const dependencies
        {
        };

        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths
        {
        };

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Vector3f32 kind=struct */
struct my_namespace_Vector3f32
{
    float x;
    float y;
    float z;
};

struct Array_slice_my_namespace_Vector3f32
{
    struct my_namespace_Vector3f32* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=Transformf32 kind=struct */
struct my_namespace_Transformf32
{
    struct my_namespace_Vector3f32 translation;
};

struct Array_slice_my_namespace_Transformf32
{
    struct my_namespace_Transformf32* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, dependencies, dependencies_c_file_paths, expected);
    }

    TEST_CASE("Exports function constructor globals as C function pointers")
    {
        std::string_view const input = R"RAW(module my_namespace;

export function_constructor foo(Value_type: Type)
{
    return function(value: Value_type) -> ()
    {
    };
}

export var bar = foo::<Float32>;
)RAW";

        std::pmr::unordered_map<std::pmr::string, std::string_view> const dependencies
        {
        };

        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths
        {
        };

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my_namespace name=bar kind=global */
extern void(* IRIS_NULLABLE my_namespace_bar)(float value);
)RAW";

        std::string_view const cpp_expected = R"RAW(
namespace my_namespace
{

    inline auto& bar = ::my_namespace_bar;
}
)RAW";

        test_c_exporter(input, dependencies, dependencies_c_file_paths, expected);
        test_cpp_exporter(input, "input.h", cpp_expected);
    }

    TEST_CASE("Exports Type_instance in direct struct members")
    {
        std::string_view const input = R"RAW(module my.namespace;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export struct Transformf32
{
    translation: Vector3::<Float32> = {};
}
)RAW";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(input, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Type_instance const& type_instance = std::get<iris::Type_instance>(core_module->export_declarations.struct_declarations[0].member_types[0].data);
        std::pmr::string const type_instance_name = create_c_type_instance_name_for_test(type_instance);

        std::pmr::string const expected = std::pmr::string{std::format(
            R"RAW(
/** IRIS_META v=1 module=my.namespace name=Transformf32 kind=struct */
struct my_namespace_Transformf32
{{
    struct {} translation;
}};

struct Array_slice_my_namespace_Transformf32
{{
    struct my_namespace_Transformf32* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
}};
)RAW",
            type_instance_name
        )};

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports Type_instance in function signatures")
    {
        std::string_view const input = R"RAW(module my.namespace;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export function make_vector() -> (value: Vector3::<Float32>);
export function process_vector(value: Vector3::<Float32>) -> (result: Vector3::<Float32>);
)RAW";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(input, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Type_instance const& type_instance = std::get<iris::Type_instance>(core_module->export_declarations.function_declarations[0].type.output_parameter_types[0].data);
        std::pmr::string const type_instance_name = create_c_type_instance_name_for_test(type_instance);

        std::pmr::string const expected = std::pmr::string{std::format(
            R"RAW(
/** IRIS_META v=1 module=my.namespace name=make_vector kind=function */
struct {} my_namespace_make_vector();
/** IRIS_META v=1 module=my.namespace name=process_vector kind=function */
struct {} my_namespace_process_vector(struct {} value);
)RAW",
            type_instance_name,
            type_instance_name,
            type_instance_name
        )};

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports Type_instance inside Array_slice")
    {
        std::string_view const input = R"RAW(module my.namespace;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export struct Buffer
{
    elements: Array_slice::<Vector3::<Float32>> = {};
}
)RAW";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(input, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Array_slice_type const& array_slice_type = std::get<iris::Array_slice_type>(core_module->export_declarations.struct_declarations[0].member_types[0].data);
        iris::Type_instance const& type_instance = std::get<iris::Type_instance>(array_slice_type.element_type[0].data);
        std::pmr::string const type_instance_name = create_c_type_instance_name_for_test(type_instance);

        std::pmr::string const expected = std::pmr::string{std::format(
            R"RAW(
/** IRIS_META v=1 module=my.namespace name=Buffer kind=struct */
struct my_namespace_Buffer
{{
    struct Array_slice_{} elements;
}};

struct Array_slice_my_namespace_Buffer
{{
    struct my_namespace_Buffer* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
}};
)RAW",
            type_instance_name
        )};

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Prefers alias name when Type_instance alias exists")
    {
        std::string_view const input = R"RAW(module my.namespace;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export using Vector3f32 = Vector3::<Float32>;

export function process_vector(value: Vector3f32) -> (result: Vector3f32);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Vector3f32 kind=struct */
struct my_namespace_Vector3f32
{
    float x;
    float y;
    float z;
};

struct Array_slice_my_namespace_Vector3f32
{
    struct my_namespace_Vector3f32* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=process_vector kind=function */
struct my_namespace_Vector3f32 my_namespace_process_vector(struct my_namespace_Vector3f32 value);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports IRIS_META comments for struct and function declarations")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct Camera
{
    id: Int32 = 0;
}

export function create_camera() -> (result: Camera);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Camera kind=struct */
struct my_namespace_Camera
{
    int32_t id;
};

struct Array_slice_my_namespace_Camera
{
    struct my_namespace_Camera* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=create_camera kind=function */
struct my_namespace_Camera my_namespace_create_camera();
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports IRIS_META comments for global variables")
    {
        std::string_view const input = R"RAW(module my.namespace;

export function_constructor make_callback(Value_type: Type)
{
    return function(value: Value_type) -> ()
    {
    };
}

export var on_update = make_callback::<Float32>;
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=on_update kind=global */
extern void(* IRIS_NULLABLE my_namespace_on_update)(float value);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Decimal types in struct members")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct Price_info
{
    amount: Decimal7 = 0d7;
    tax: Decimal4 = 0d4;
    small: Decimal2 = 0d2;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Price_info kind=struct */
struct my_namespace_Price_info
{
    Decimal7 amount;
    Decimal4 tax;
    Decimal2 small;
};

struct Array_slice_my_namespace_Price_info
{
    struct my_namespace_Price_info* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Decimal types in function signatures")
    {
        std::string_view const input = R"RAW(module my.namespace;

export function calculate(price: Decimal7, quantity: Decimal2) -> (total: Decimal7);
export function format_decimal(value: Decimal4) -> ();
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=calculate kind=function */
Decimal7 my_namespace_calculate(Decimal7 price, Decimal2 quantity);
/** IRIS_META v=1 module=my.namespace name=format_decimal kind=function */
void my_namespace_format_decimal(Decimal4 value);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Decimal types in Array_slice")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct Price_buffer
{
    prices: Array_slice::<Decimal7> = {};
}
)RAW";

        std::string_view const expected = R"RAW(
#ifndef IRIS_DEFINED_Array_slice_Decimal7
#define IRIS_DEFINED_Array_slice_Decimal7
struct Array_slice_Decimal7
{
    Decimal7* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
#endif

/** IRIS_META v=1 module=my.namespace name=Price_buffer kind=struct */
struct my_namespace_Price_buffer
{
    struct Array_slice_Decimal7 prices;
};

struct Array_slice_my_namespace_Price_buffer
{
    struct my_namespace_Price_buffer* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Decimal types in C++ header")
    {
        std::string_view const input = R"RAW(module my.namespace;

export struct Price_info
{
    amount: Decimal7 = 0d7;
    tax: Decimal4 = 0d4;
}

export function calculate(price: Decimal7, quantity: Decimal2) -> (total: Decimal7);
)RAW";

        std::string_view const cpp_expected = R"RAW(
namespace my::namespace
{
    using Price_info = ::my_namespace_Price_info;
    using Array_slice_Price_info = ::Array_slice_my_namespace_Price_info;

    inline auto calculate(Decimal7 price, Decimal2 quantity) -> Decimal7 { return ::my_namespace_calculate(price, quantity); }
}
)RAW";

        test_cpp_exporter(input, "input.h", cpp_expected);
    }

    TEST_CASE("Export Lambda - Lambda declaration exports as struct with function pointer and user_data", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Comparator(a: Int32, b: Int32) -> (result: Int32);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (* IRIS_NULLABLE function_pointer)(int32_t a, int32_t b, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Comparator
{
    struct my_namespace_Comparator* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Lambda with multiple parameter types exports correctly", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Predicate(value: Float32, name: String_view) -> (result: Bool);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Predicate kind=lambda data=(value: Float32, name: String_view) -> (result: Bool) */
struct my_namespace_Predicate
{
    bool (* IRIS_NULLABLE function_pointer)(float value, String_view name, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Predicate
{
    struct my_namespace_Predicate* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Lambda with no parameters and no return type exports correctly", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Callback() -> ();
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Callback kind=lambda data=() -> () */
struct my_namespace_Callback
{
    void (* IRIS_NULLABLE function_pointer)(void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Callback
{
    struct my_namespace_Callback* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Functions accepting lambda types generate proper C signatures", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export function filter(values: *Int32, count: Uint64, predicate: Comparator) -> ();
export function apply(cmp: Comparator, x: Int32, y: Int32) -> (result: Int32);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (* IRIS_NULLABLE function_pointer)(int32_t a, int32_t b, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Comparator
{
    struct my_namespace_Comparator* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=filter kind=function */
void my_namespace_filter(int32_t const* IRIS_NONNULL values, uint64_t count, struct my_namespace_Comparator predicate);
/** IRIS_META v=1 module=my.namespace name=apply kind=function */
int32_t my_namespace_apply(struct my_namespace_Comparator cmp, int32_t x, int32_t y);
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Multiple lambda declarations with different signatures", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Comparator(a: Int32, b: Int32) -> (result: Int32);
export lambda Predicate(value: Float32) -> (result: Bool);
export lambda Callback() -> ();
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (* IRIS_NULLABLE function_pointer)(int32_t a, int32_t b, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Comparator
{
    struct my_namespace_Comparator* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=Predicate kind=lambda data=(value: Float32) -> (result: Bool) */
struct my_namespace_Predicate
{
    bool (* IRIS_NULLABLE function_pointer)(float value, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Predicate
{
    struct my_namespace_Predicate* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=Callback kind=lambda data=() -> () */
struct my_namespace_Callback
{
    void (* IRIS_NULLABLE function_pointer)(void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Callback
{
    struct my_namespace_Callback* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Lambda in struct member exports correctly", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export struct Sorter
{
    compare: Comparator = null;
    data: *Int32 = null;
    count: Uint64 = 0u64;
}
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (* IRIS_NULLABLE function_pointer)(int32_t a, int32_t b, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Comparator
{
    struct my_namespace_Comparator* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};

/** IRIS_META v=1 module=my.namespace name=Sorter kind=struct raw_pointer_members=data */
struct my_namespace_Sorter
{
    struct my_namespace_Comparator compare;
    int32_t const* IRIS_NONNULL data;
    uint64_t count;
};

struct Array_slice_my_namespace_Sorter
{
    struct my_namespace_Sorter* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Export Lambda - Lambda with pointer and reference parameter types", "[C_header_exporter][Lambda]")
    {
        std::string_view const input = R"RAW(module my.namespace;

export lambda Processor(value: *Int32, count: Uint64) -> (result: Bool);
)RAW";

        std::string_view const expected = R"RAW(
/** IRIS_META v=1 module=my.namespace name=Processor kind=lambda data=(value: *Int32, count: Uint64) -> (result: Bool) */
struct my_namespace_Processor
{
    bool (* IRIS_NULLABLE function_pointer)(int32_t const* IRIS_NONNULL value, uint64_t count, void* IRIS_NULLABLE user_data);
    void* IRIS_NULLABLE user_data;
};

struct Array_slice_my_namespace_Processor
{
    struct my_namespace_Processor* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
)RAW";

        test_c_exporter(input, {}, {}, expected);
    }

    TEST_CASE("Exports includes relative to any include directory", "[C_header_exporter]")
    {
        std::string_view const module_a = R"RAW(module my_library.module_a;

export struct My_struct
{
    a: Int32 = 0;
}
)RAW";

        std::string_view const input = R"RAW(module my.namespace;

import my_library.module_a as ma;

export struct My_struct
{
    b: ma.My_struct = {};
}
)RAW";

        // Not named build, and not under the current directory.
        std::filesystem::path const include_directory = std::filesystem::temp_directory_path() / "c_header_exporter" / "other" / "include";

        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const dependencies_c_file_paths
        {
            { "my_library.module_a", include_directory / "my_library" / "module_a.h" }
        };

        std::pmr::string const content = export_c_header_content(input, { { "my_library.module_a", module_a } }, dependencies_c_file_paths, include_directory);
        CAPTURE(content);
        CHECK(content.contains("#include <my_library/module_a.h>\n"));
        CHECK(!content.contains(".."));
    }

    TEST_CASE("Exports C++ header that includes its C header relative to any include directory", "[C_header_exporter]")
    {
        std::string_view const input = R"RAW(module my.module;

export struct My_struct
{
    a: Int32 = 0;
}
)RAW";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(input, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        // Not named build, and not under the current directory.
        std::filesystem::path const include_directory = std::filesystem::temp_directory_path() / "c_header_exporter" / "other" / "include";
        std::filesystem::path const c_header_file_path = include_directory / "my" / "module.h";

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, core_module.value());

        Exported_cpp_header const exported_cpp_header = export_module_as_cpp_header(core_module.value(), declaration_database, c_header_file_path, include_directory, {}, {});
        CAPTURE(exported_cpp_header.content);
        CHECK(exported_cpp_header.content.contains("#include <my/module.h>\n"));
        CHECK(!exported_cpp_header.content.contains(".."));
    }
}
