module iris.c_header_exporter;

import std;

import iris.core;
import iris.core.declarations;
import iris.core.formatter;
import iris.core.lifetimes;
import iris.core.types;

namespace iris::c
{
    static bool contains_declaration(
        std::span<iris::Declaration const> const declarations,
        iris::Declaration const& declaration
    )
    {
        for (iris::Declaration const& element : declarations)
        {
            if (element.data == declaration.data)
                return true;
        }

        return false;
    }

    static void add_alias_type_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration
    );

    static void add_struct_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration
    );

    static void add_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Union_declaration const& declaration
    );

    static void add_lambda_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    );

    static void add_type_reference_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Type_reference const& type_reference
    )
    {
        if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(type_reference.data);
            if (!constant_array_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, core_module, constant_array_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& optional_type = std::get<iris::Optional_type>(type_reference.data);
            if (!optional_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, core_module, optional_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            if (!fixed_capacity_array_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, core_module, fixed_capacity_array_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.data);
            if (custom_type_reference.module_reference.name == core_module.name)
            {
                std::optional<Alias_type_declaration const*> const alias_type = find_alias_type_declaration(core_module, custom_type_reference.name);
                if (alias_type.has_value())
                {
                    add_alias_type_declaration(sorted_declarations, core_module, *alias_type.value());
                    return;
                }

                std::optional<Struct_declaration const*> const struct_type = find_struct_declaration(core_module, custom_type_reference.name);
                if (struct_type.has_value())
                {
                    add_struct_declaration(sorted_declarations, core_module, *struct_type.value());
                    return;
                }

                std::optional<Union_declaration const*> const union_type = find_union_declaration(core_module, custom_type_reference.name);
                if (union_type.has_value())
                {
                    add_union_declaration(sorted_declarations, core_module, *union_type.value());
                    return;
                }

                std::optional<Lambda_declaration const*> const lambda_type = find_lambda_declaration(core_module, custom_type_reference.name);
                if (lambda_type.has_value())
                {
                    add_lambda_declaration(sorted_declarations, core_module, *lambda_type.value());
                    return;
                }
            }
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& function_pointer_type = std::get<iris::Function_pointer_type>(type_reference.data);
            for (iris::Type_reference const& type : function_pointer_type.type.input_parameter_types)
                add_type_reference_declaration(sorted_declarations, core_module, type);
            for (iris::Type_reference const& type : function_pointer_type.type.output_parameter_types)
                add_type_reference_declaration(sorted_declarations, core_module, type);
        }
        else if (std::holds_alternative<iris::Lambda_type>(type_reference.data))
        {
            iris::Lambda_type const& lambda_type = std::get<iris::Lambda_type>(type_reference.data);
            for (iris::Type_reference const& type : lambda_type.input_parameter_types)
                add_type_reference_declaration(sorted_declarations, core_module, type);
            for (iris::Type_reference const& type : lambda_type.output_parameter_types)
                add_type_reference_declaration(sorted_declarations, core_module, type);
        }
    }

    static void add_alias_type_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        if (!declaration.type.empty())
            add_type_reference_declaration(sorted_declarations, core_module, declaration.type[0]);
        
        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_struct_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& member_type : declaration.member_types)
            add_type_reference_declaration(sorted_declarations, core_module, member_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Union_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& member_type : declaration.member_types)
            add_type_reference_declaration(sorted_declarations, core_module, member_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_lambda_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& parameter_type : declaration.input_parameter_types)
            add_type_reference_declaration(sorted_declarations, core_module, parameter_type);

        for (iris::Type_reference const& parameter_type : declaration.output_parameter_types)
            add_type_reference_declaration(sorted_declarations, core_module, parameter_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    static std::pmr::vector<iris::Declaration> sort_declarations(
        iris::Module const& core_module,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> sorted_declarations{temporaries_allocator};

        for (iris::Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
        {
            sorted_declarations.push_back(iris::Declaration{.data = &declaration});
        }

        for (iris::Enum_declaration const& declaration : core_module.internal_declarations.enum_declarations)
        {
            sorted_declarations.push_back(iris::Declaration{.data = &declaration});
        }

        for (iris::Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            add_alias_type_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Alias_type_declaration const& declaration : core_module.internal_declarations.alias_type_declarations)
        {
            add_alias_type_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
        {
            add_lambda_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Lambda_declaration const& declaration : core_module.internal_declarations.lambda_declarations)
        {
            add_lambda_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
        {
            add_struct_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Struct_declaration const& declaration : core_module.internal_declarations.struct_declarations)
        {
            add_struct_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Union_declaration const& declaration : core_module.export_declarations.union_declarations)
        {
            add_union_declaration(sorted_declarations, core_module, declaration);
        }

        for (iris::Union_declaration const& declaration : core_module.internal_declarations.union_declarations)
        {
            add_union_declaration(sorted_declarations, core_module, declaration);
        }

        return std::pmr::vector<iris::Declaration>{sorted_declarations.begin(), sorted_declarations.end(), output_allocator};
    }

    using String_stream = std::basic_stringstream<char, std::char_traits<char>, std::pmr::polymorphic_allocator<char>>;

    static void write_module_namespace(
        String_stream& stream,
        std::string_view const core_module_name
    )
    {
        for (char const character : core_module_name)
        {
            if (character == '.')
                stream << "_";
            else
                stream << character;
        }
    }

    static void write_header_start(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const suffix
    )
    {
        stream << "#ifndef ";
        write_module_namespace(stream, core_module_name);
        stream << suffix;
        stream << "\n#define ";
        write_module_namespace(stream, core_module_name);
        stream << suffix;
        stream << "\n\n";
    }

    static void write_header_end(
        String_stream& stream
    )
    {
        stream << "#endif\n";
    }

    static void write_includes(
        String_stream& stream,
        iris::Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& dependencies_c_file_paths,
        std::filesystem::path const& include_directory
    )
    {
        stream << "#include <iris_builtin.h>\n\n";

        for (iris::Import_module_with_alias const& import_module : core_module.dependencies.alias_imports)
        {
            auto const location = dependencies_c_file_paths.find(import_module.module_name);
            if (location != dependencies_c_file_paths.end())
            {
                std::filesystem::path const relative_path = std::filesystem::relative(location->second, include_directory);
                stream << "#include <";
                stream << relative_path.generic_string();
                stream << ">\n";
            }
        }
        if (!core_module.dependencies.alias_imports.empty())
            stream << '\n';

        stream << "#include <stdint.h>\n\n";
    }

    static void write_extern_c_begin(
        String_stream& stream
    )
    {
        stream << "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
    }

    static void write_extern_c_end(
        String_stream& stream
    )
    {
        stream << "#ifdef __cplusplus\n}\n#endif\n\n";
    }

    static void write_c_declaration_name(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name
    )
    {
        if (unique_name.has_value())
        {
            stream << unique_name.value();
            return;
        }

        write_module_namespace(stream, core_module_name);

        stream << '_';
        stream << declaration_name;
    }

    static void write_iris_meta_comment(
        String_stream& stream,
        std::string_view const module_name,
        std::string_view const declaration_name,
        std::string_view const declaration_kind,
        std::optional<std::string_view> const data = std::nullopt,
        std::span<std::pmr::string const> const raw_pointer_members = {}
    )
    {
        stream << "/** IRIS_META v=1 module=";
        stream << module_name;
        stream << " name=";
        stream << declaration_name;
        stream << " kind=";
        stream << declaration_kind;
        if (!raw_pointer_members.empty())
        {
            stream << " raw_pointer_members=";
            for (std::size_t index = 0; index < raw_pointer_members.size(); ++index)
            {
                if (index > 0)
                    stream << ' ';
                stream << raw_pointer_members[index];
            }
        }
        // `data=` stays last: its value may contain spaces.
        if (data.has_value())
        {
            stream << " data=";
            stream << data.value();
        }
        stream << " */\n";
    }

    static std::optional<std::string_view> get_declaration_type(iris::Declaration const& declaration)
    {
        if (std::holds_alternative<Struct_declaration const*>(declaration.data))
            return "struct";
        else if (std::holds_alternative<Union_declaration const*>(declaration.data))
            return "union";
        else if (std::holds_alternative<Lambda_declaration const*>(declaration.data))
            return "struct";
        else
            return std::nullopt;
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    );

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    );

    // IRIS_NONNULL and IRIS_NULLABLE come from iris_builtin.h and are empty unless
    // IRIS_ENABLE_NULLABILITY is defined.
    static void write_c_pointer_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Pointer_type const& pointer_type,
        std::optional<std::string_view> const variable_name,
        std::string_view const nullability
    )
    {
        write_c_type_name(stream, declaration_database, pointer_type.element_type, std::nullopt);
        if (!pointer_type.is_mutable)
            stream << " const";
        stream << "* " << nullability;

        if (variable_name.has_value())
            stream << ' ' << variable_name.value();
    }

    static void write_fundamental_type_name(
        String_stream& stream,
        iris::Fundamental_type const value
    )
    {
        switch (value)
        {
            case iris::Fundamental_type::Bool: {
                stream << "bool";
                break;
            }
            case iris::Fundamental_type::Byte: {
                stream << "uint8_t";
                break;
            }
            case iris::Fundamental_type::Float16: {
                stream << "_float16";
                break;
            }
            case iris::Fundamental_type::Float32: {
                stream << "float";
                break;
            }
            case iris::Fundamental_type::Float64: {
                stream << "double";
                break;
            }
            case iris::Fundamental_type::String_view: {
                stream << "String_view";
                break;
            }
            case iris::Fundamental_type::Any_type: {
                stream << "void* IRIS_NULLABLE";
                break;
            }
            case iris::Fundamental_type::C_bool: {
                stream << "bool";
                break;
            }
            case iris::Fundamental_type::C_char: {
                stream << "char";
                break;
            }
            case iris::Fundamental_type::C_schar: {
                stream << "schar";
                break;
            }
            case iris::Fundamental_type::C_uchar: {
                stream << "uchar";
                break;
            }
            case iris::Fundamental_type::C_short: {
                stream << "short";
                break;
            }
            case iris::Fundamental_type::C_ushort: {
                stream << "ushort";
                break;
            }
            case iris::Fundamental_type::C_int: {
                stream << "int";
                break;
            }
            case iris::Fundamental_type::C_uint: {
                stream << "unsigned int";
                break;
            }
            case iris::Fundamental_type::C_long: {
                stream << "long";
                break;
            }
            case iris::Fundamental_type::C_ulong: {
                stream << "unsigned long";
                break;
            }
            case iris::Fundamental_type::C_longlong: {
                stream << "long long";
                break;
            }
            case iris::Fundamental_type::C_ulonglong: {
                stream << "unsigned long long";
                break;
            }
            case iris::Fundamental_type::C_longdouble: {
                stream << "long double";
                break;
            }
            case iris::Fundamental_type::C_string: {
                stream << "C_string";
                break;
            }
        }
    }

    static void write_integer_type_name(
        String_stream& stream,
        iris::Integer_type const& value
    )
    {
        if (!value.is_signed)
            stream << "u";
        stream << "int";
        stream << value.number_of_bits;
        stream << "_t";
    }

    static void write_decimal_type_name(
        String_stream& stream,
        iris::Decimal_type const& value
    )
    {
        stream << "Decimal";
        stream << value.scale;
    }

    static void write_array_slice_type_name(
        String_stream& stream,
        std::span<iris::Type_reference const> const array_slice_element_type,
        std::function<void(String_stream&, std::string_view, std::string_view)> const& write_declaration_name
    )
    {
        auto const write_array_slice_element_type = [&](std::span<iris::Type_reference const> const type_reference) -> void
        {
            if (type_reference.empty())
            {
                stream << "void";
                return;
            }

            if (std::holds_alternative<iris::Custom_type_reference>(type_reference[0].data))
            {
                iris::Custom_type_reference const custom_type_reference = std::get<iris::Custom_type_reference>(type_reference[0].data);
                write_declaration_name(stream, custom_type_reference.module_reference.name, custom_type_reference.name);
            }
            else if (std::holds_alternative<iris::Fundamental_type>(type_reference[0].data))
            {
                iris::Fundamental_type const fundamental_type = std::get<iris::Fundamental_type>(type_reference[0].data);
                std::string_view const type_name = format_fundamental_type(fundamental_type);
                stream << type_name;
            }
            else if (std::holds_alternative<iris::Integer_type>(type_reference[0].data))
            {
                iris::Integer_type const integer_type = std::get<iris::Integer_type>(type_reference[0].data);
                std::pmr::string const type_name = iris::format_integer_type(integer_type);
                stream << type_name;
            }
            else
            {
                throw std::runtime_error{"C Header Exporter: Array_slice type not implemented yet!"};
            }
        };

        stream << "Array_slice_";
        write_array_slice_element_type(array_slice_element_type);
    }

    static std::pmr::string create_c_type_instance_name(
        iris::Type_instance const& type_instance
    )
    {
        std::pmr::string const mangled_name = iris::mangle_type_instance_name(type_instance);
        std::string_view const separator = iris::get_mangled_instance_separator();

        std::string_view suffix = mangled_name;
        std::size_t const first_separator_location = mangled_name.find(separator);
        if (first_separator_location != std::string_view::npos)
        {
            suffix = std::string_view{mangled_name}.substr(first_separator_location + separator.size());
        }

        std::pmr::string result;
        result.reserve(type_instance.type_constructor.module_reference.name.size() + 1 + suffix.size());

        for (char const character : type_instance.type_constructor.module_reference.name)
        {
            result.push_back(character == '.' ? '_' : character);
        }

        result.push_back('_');

        for (char const character : suffix)
        {
            result.push_back(character == '.' ? '_' : character);
        }

        return result;
    }

    static std::optional<iris::Declaration> find_alias_for_type_instance(
        iris::Declaration_database const& declaration_database,
        iris::Type_instance const& type_instance
    )
    {
        for (auto const& module_pair : declaration_database.map)
        {
            for (auto const& declaration_pair : module_pair.second)
            {
                iris::Declaration const& declaration = declaration_pair.second;
                if (!std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
                    continue;

                iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
                if (alias_type_declaration.type.empty())
                    continue;

                if (!std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                    continue;

                iris::Type_instance const& alias_type_instance = std::get<iris::Type_instance>(alias_type_declaration.type[0].data);
                if (alias_type_instance == type_instance)
                    return declaration;
            }
        }

        return std::nullopt;
    }

    static void write_c_type_instance_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_instance const& type_instance
    )
    {
        std::optional<iris::Declaration> const alias_declaration = find_alias_for_type_instance(declaration_database, type_instance);
        if (alias_declaration.has_value())
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(alias_declaration->data);
            std::optional<std::string_view> const unique_name = iris::get_declaration_unique_name(alias_declaration.value());
            write_c_declaration_name(stream, alias_declaration->module_name, alias_type_declaration.name, unique_name);
            return;
        }

        std::pmr::string const type_instance_name = create_c_type_instance_name(type_instance);
        stream << type_instance_name;
    }

    static void write_c_array_slice_type_name(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        std::span<iris::Type_reference const> const array_slice_element_type
    )
    {
        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Type_instance>(array_slice_element_type[0].data))
        {
            iris::Type_instance const& type_instance = std::get<iris::Type_instance>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            write_c_type_instance_name(stream, declaration_database, type_instance);
            return;
        }

        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Decimal_type>(array_slice_element_type[0].data))
        {
            iris::Decimal_type const& decimal_type = std::get<iris::Decimal_type>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            write_decimal_type_name(stream, decimal_type);
            return;
        }

        auto const write_declaration_name = [&](String_stream& stream, std::string_view const module_name, std::string_view const declaration_name) -> void 
        {
            std::optional<Declaration> const declaration = find_declaration(declaration_database, module_name, declaration_name);
            std::optional<std::string_view> const unique_name = declaration.has_value() ? get_declaration_unique_name(declaration.value()) : std::optional<std::string_view>{std::nullopt};
            write_c_declaration_name(stream, module_name, declaration_name, unique_name);
        };

        write_array_slice_type_name(stream, array_slice_element_type, write_declaration_name);
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (type_reference.empty())
        {
            stream << "void";
            return;
        }

        return write_c_type_name(stream, declaration_database, type_reference[0], variable_name);
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            iris::Array_slice_type const& data = std::get<iris::Array_slice_type>(type_reference.data);
            stream << "struct ";
            write_c_array_slice_type_name(stream, declaration_database, data.element_type);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& data = std::get<iris::Optional_type>(type_reference.data);

            // Optional::<*T> is the bare pointer at the ABI level, so it is spelled as the pointer.
            if (iris::is_optional_represented_as_pointer(type_reference))
            {
                if (iris::is_c_string_type_reference(data.value_type[0]))
                {
                    stream << "Optional_C_string";
                    if (variable_name.has_value())
                        stream << ' ' << variable_name.value();
                    return;
                }

                write_c_pointer_type_name(stream, declaration_database, std::get<iris::Pointer_type>(data.value_type[0].data), variable_name, "IRIS_NULLABLE");
                return;
            }

            stream << "struct " << iris::mangle_optional_type_name(data.value_type);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& data = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            stream << "struct " << iris::mangle_fixed_capacity_array_type_name(data.value_type, data.capacity);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Simd_type>(type_reference.data))
        {
            // A GCC/Clang vector, which the C ABI passes in vector registers like Iris does. MSVC
            // has no portable equivalent. A native width depends on the target CPU, which a header
            // cannot know, so only explicit widths are exported.
            iris::Simd_type const& data = std::get<iris::Simd_type>(type_reference.data);
            if (!data.lane_count.has_value())
                throw std::runtime_error{"C Header Exporter: Simd types with the native width cannot be exported. Use an explicit width such as Simd::<Float32, 4>."};

            write_c_type_name(stream, declaration_database, data.element_type, std::nullopt);
            stream << " __attribute__((vector_size(" << data.lane_count.value() << " * sizeof(";
            write_c_type_name(stream, declaration_database, data.element_type, std::nullopt);
            stream << "))))";

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Simd_mask_type>(type_reference.data))
        {
            throw std::runtime_error{"C Header Exporter: Simd_mask types cannot be exported."};
        }
        else if (std::holds_alternative<iris::Builtin_type_reference>(type_reference.data))
        {
            iris::Builtin_type_reference const& data = std::get<iris::Builtin_type_reference>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& data = std::get<iris::Constant_array_type>(type_reference.data);
            write_c_type_name(stream, declaration_database, data.value_type, std::nullopt);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();

            stream << '[' << data.size << ']';
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type_reference.data);
            std::optional<Declaration> const declaration = find_declaration(declaration_database, data.module_reference.name, data.name);
            std::optional<Declaration> const underlying_declaration = find_underlying_declaration(declaration_database, data.module_reference.name, data.name);

            if (
                declaration.has_value() &&
                std::holds_alternative<iris::Alias_type_declaration const*>(declaration->data)
            )
            {
                iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration->data);
                if (!alias_type_declaration.type.empty() && std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                    stream << "struct ";
            }
            else if (underlying_declaration.has_value())
            {
                std::optional<std::string_view> const declaration_type = get_declaration_type(underlying_declaration.value());
                if (declaration_type.has_value())
                    stream << declaration_type.value() << " ";
            }

            std::optional<std::string_view> const unique_name = declaration.has_value() ? get_declaration_unique_name(declaration.value()) : std::optional<std::string_view>{std::nullopt};
            write_c_declaration_name(stream, data.module_reference.name, data.name, unique_name);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Fundamental_type>(type_reference.data))
        {
            iris::Fundamental_type const& data = std::get<iris::Fundamental_type>(type_reference.data);
            write_fundamental_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& data = std::get<iris::Function_pointer_type>(type_reference.data);
            write_c_type_name(stream, declaration_database, data.type.output_parameter_types, std::nullopt);
            // clang expects the nullability of every pointer in a header that has any.
            stream << "(* IRIS_NULLABLE";
            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
            stream << ")(";
            for (std::size_t index = 0; index < data.input_parameter_names.size(); ++index)
            {
                std::string_view const input_parameter_name = data.input_parameter_names[index];
                iris::Type_reference const& input_parameter_type = data.type.input_parameter_types[index];
                write_c_type_name(stream, declaration_database, input_parameter_type, input_parameter_name);

                if (index + 1 < data.input_parameter_names.size())
                    stream << ", ";
            }
            stream << ")";
        }
        else if (std::holds_alternative<iris::Integer_type>(type_reference.data))
        {
            iris::Integer_type const& data = std::get<iris::Integer_type>(type_reference.data);
            write_integer_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Null_pointer_type>(type_reference.data))
        {
            iris::Null_pointer_type const& data = std::get<iris::Null_pointer_type>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Parameter_type>(type_reference.data))
        {
            iris::Parameter_type const& data = std::get<iris::Parameter_type>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
        {
            iris::Pointer_type const& data = std::get<iris::Pointer_type>(type_reference.data);
            write_c_pointer_type_name(stream, declaration_database, data, variable_name, "IRIS_NONNULL");
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            iris::Type_instance const& data = std::get<iris::Type_instance>(type_reference.data);
            stream << "struct ";
            write_c_type_instance_name(stream, declaration_database, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Decimal_type>(type_reference.data))
        {
            iris::Decimal_type const& data = std::get<iris::Decimal_type>(type_reference.data);
            write_decimal_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }

        // TODO
    }

    // Emits `struct Optional_<T> { <T> value; bool has_value; };` or
    // `struct Fixed_capacity_array_<T>_<N> { <T> values[N]; uint64_t length; };`. Both the member
    // names and their types come from the same synthetic declaration the compiler lays out, so the
    // exported header and the compiled type cannot drift apart.
    // Two headers can use the same type, so each struct has its own include guard.
    void write_c_builtin_struct(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& builtin_type_reference
    )
    {
        std::optional<iris::Struct_declaration> const struct_declaration = iris::try_get_builtin_struct_declaration(builtin_type_reference);
        if (!struct_declaration.has_value())
            return;

        stream << "#ifndef IRIS_DEFINED_" << struct_declaration->name << '\n';
        stream << "#define IRIS_DEFINED_" << struct_declaration->name << '\n';
        stream << "struct " << struct_declaration->name << "\n{\n";

        for (std::size_t member_index = 0; member_index < struct_declaration->member_names.size(); ++member_index)
        {
            stream << "    ";
            write_c_type_name(stream, declaration_database, struct_declaration->member_types[member_index], struct_declaration->member_names[member_index]);
            stream << ";\n";
        }

        stream << "};\n#endif\n\n";
    }

    // Collects the per-type builtin records that type_reference uses, each after the records its
    // members use, so that a C struct is always written after the structs it contains.
    static void collect_c_builtin_struct_type_references(
        std::pmr::vector<iris::Type_reference>& output_types,
        std::pmr::vector<std::pmr::string>& output_names,
        iris::Type_reference const& type_reference
    )
    {
        iris::visit_type_references_recursively(
            type_reference,
            [&](iris::Type_reference const& nested_type_reference) -> bool
            {
                bool const is_optional_record =
                    std::holds_alternative<iris::Optional_type>(nested_type_reference.data) &&
                    !iris::is_optional_represented_as_pointer(nested_type_reference);
                bool const is_fixed_capacity_array = std::holds_alternative<iris::Fixed_capacity_array_type>(nested_type_reference.data);
                if (!is_optional_record && !is_fixed_capacity_array)
                    return false;

                std::optional<iris::Struct_declaration> const struct_declaration = iris::try_get_builtin_struct_declaration(nested_type_reference);
                if (!struct_declaration.has_value())
                    return false;

                if (std::find(output_names.begin(), output_names.end(), struct_declaration->name) != output_names.end())
                    return false;

                for (iris::Type_reference const& member_type : struct_declaration->member_types)
                    collect_c_builtin_struct_type_references(output_types, output_names, member_type);

                output_types.push_back(nested_type_reference);
                output_names.push_back(struct_declaration->name);
                return false;
            }
        );
    }

    void write_c_array_slice_struct(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const declaration_type,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::pmr::string> const unique_name
    )
    {
        iris::Type_reference const element_type = iris::create_custom_type_reference(core_module_name, declaration_name);

        stream << "struct ";
        
        write_c_array_slice_type_name(stream, declaration_database, {&element_type, 1});
        stream << "\n{\n";
        
        // An enum is a typedef, so its name has no 'struct' or 'union' before it.
        stream << "    ";
        if (!declaration_type.empty())
            stream << declaration_type << " ";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        // IRIS_COUNTED_BY comes from iris_builtin.h and is empty unless IRIS_ENABLE_COUNTED_BY is defined.
        // The data of an empty slice is null.
        stream << "* IRIS_NULLABLE data IRIS_COUNTED_BY(size);\n";

        stream << "    uint64_t size;\n";

        stream << "};\n\n";
    }

    void write_c_struct_or_union_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const declaration_type,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::pmr::string> const unique_name,
        std::span<std::pmr::string const> const member_names,
        std::span<iris::Type_reference const> const member_types,
        std::span<std::optional<std::uint32_t> const> const member_bit_fields
    )
    {
        std::pmr::vector<std::pmr::string> raw_pointer_members;
        for (std::size_t member_index = 0; member_index < member_names.size(); ++member_index)
        {
            if (std::holds_alternative<iris::Pointer_type>(member_types[member_index].data))
                raw_pointer_members.push_back(member_names[member_index]);
        }

        write_iris_meta_comment(stream, core_module_name, declaration_name, declaration_type, std::nullopt, raw_pointer_members);
        stream << declaration_type << " ";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        stream << "\n{\n";
        
        for (std::size_t member_index = 0; member_index < member_names.size(); ++member_index)
        {
            iris::Type_reference const& member_type = member_types[member_index];

            stream << "    ";
            write_c_type_name(stream, declaration_database, member_type, member_names[member_index]);
            if (!member_bit_fields.empty() && member_bit_fields[member_index].has_value())
                stream << " : " << member_bit_fields[member_index].value();
            stream << ";\n";
        }
        
        stream << "};\n\n";
        
        write_c_array_slice_struct(stream, declaration_database, declaration_type, core_module_name, declaration_name, unique_name);
    }

    void write_c_enum_declaration(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        std::string_view const core_module_name,
        iris::Enum_declaration const& declaration
    )
    {
        // The values are written as numbers, since the expressions in Iris can use names that C does not have.
        std::optional<std::pmr::vector<std::int32_t>> const numbers = iris::evaluate_enum_values(declaration_database, core_module_name, declaration, {});
        if (!numbers.has_value())
            throw Export_error{ std::format("Cannot export the enum '{}' to a C header. Its values can only use integer constants, operators and casts.", declaration.name), declaration.source_location };

        write_iris_meta_comment(stream, core_module_name, declaration.name, "enum");
        stream << "typedef enum ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
        stream << "\n{\n";

        for (std::size_t index = 0; index < declaration.values.size(); ++index)
        {
            std::int32_t const number = numbers.value()[index];

            stream << "    ";
            write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
            stream << '_' << declaration.values[index].name << " = ";
            // In C, -2147483648 is a minus sign and a number that does not fit in an int.
            if (number == std::numeric_limits<std::int32_t>::min())
                stream << "-2147483647 - 1";
            else
                stream << number;
            stream << ",\n";
        }

        stream << "} ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
        stream << ";\n\n";

        write_c_array_slice_struct(stream, declaration_database, "", core_module_name, declaration.name, declaration.unique_name);
    }

    // The `data=` payload of a lambda's IRIS_META comment: the signature as it was written in Iris,
    // which is what the importer reads back to rebuild the Lambda_declaration. The C struct below it
    // is the ABI, and cannot be inverted into Iris types on its own (Int32 and C_int are both int32_t).
    // Types of other modules have the full module name, because the reader does not know the aliases.
    static std::pmr::string create_lambda_signature_text(
        iris::Module_dependencies const& dependencies,
        iris::Lambda_declaration const& declaration
    )
    {
        std::pmr::string result;

        iris::Module_dependencies full_names = dependencies;
        for (iris::Import_module_with_alias& import_module : full_names.alias_imports)
            import_module.alias = import_module.module_name;

        auto const add_parameters = [&full_names, &result](
            std::span<std::pmr::string const> const parameter_names,
            std::span<iris::Type_reference const> const parameter_types
        ) -> void
        {
            result += "(";

            for (std::size_t index = 0; index < parameter_names.size(); ++index)
            {
                result += parameter_names[index];
                result += ": ";
                result += iris::format_type_reference(full_names, parameter_types[index], {}, {});

                if (index + 1 < parameter_names.size())
                    result += ", ";
            }

            result += ")";
        };

        add_parameters(declaration.input_parameter_names, declaration.input_parameter_types);
        result += " -> ";
        add_parameters(declaration.output_parameter_names, declaration.output_parameter_types);

        return result;
    }

    void write_c_lambda_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    )
    {
        std::pmr::string const signature_text = create_lambda_signature_text(core_module.dependencies, declaration);

        write_iris_meta_comment(stream, core_module.name, declaration.name, "lambda", signature_text);

        stream << "struct ";
        write_c_declaration_name(stream, core_module.name, declaration.name, declaration.unique_name);
        stream << "\n{\n";

        // A lambda value is a function pointer plus the environment it was created with, and the
        // generated function takes that environment as a trailing parameter.
        stream << "    ";
        write_c_type_name(stream, declaration_database, declaration.output_parameter_types, std::nullopt);
        stream << " (* IRIS_NULLABLE function_pointer)(";

        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_c_type_name(stream, declaration_database, declaration.input_parameter_types[index], declaration.input_parameter_names[index]);
            stream << ", ";
        }

        stream << "void* IRIS_NULLABLE user_data);\n";
        stream << "    void* IRIS_NULLABLE user_data;\n";
        stream << "};\n\n";

        write_c_array_slice_struct(stream, declaration_database, "struct", core_module.name, declaration.name, declaration.unique_name);
    }

    void write_c_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Module const& core_module,
        iris::Declaration const& declaration
    )
    {
        std::string_view const core_module_name = core_module.name;

        if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
            if (!alias_type_declaration.type.empty() && std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
            {
                iris::Type_instance const& type_instance = std::get<iris::Type_instance>(alias_type_declaration.type[0].data);
                iris::Declaration_instance_storage const storage = iris::instantiate_type_instance(declaration_database, type_instance);
                iris::Struct_declaration const& instantiated = std::get<iris::Struct_declaration>(storage.data);
                write_c_struct_or_union_declaration(
                    stream,
                    declaration_database,
                    "struct",
                    core_module_name,
                    alias_type_declaration.name,
                    std::nullopt,
                    instantiated.member_names,
                    instantiated.member_types,
                    instantiated.member_bit_fields
                );
            }
        }
        else if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
        {
            write_c_enum_declaration(stream, declaration_database, core_module_name, *std::get<iris::Enum_declaration const*>(declaration.data));
        }
        else if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
        {
            iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration.data);
            write_c_struct_or_union_declaration(
                stream, 
                declaration_database,
                "struct",
                core_module_name, 
                struct_declaration.name,
                struct_declaration.unique_name,
                struct_declaration.member_names,
                struct_declaration.member_types,
                struct_declaration.member_bit_fields
            );
        }
        else if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
        {
            iris::Union_declaration const& union_declaration = *std::get<iris::Union_declaration const*>(declaration.data);
            write_c_struct_or_union_declaration(
                stream, 
                declaration_database, 
                "union",
                core_module_name, 
                union_declaration.name,
                union_declaration.unique_name,
                union_declaration.member_names,
                union_declaration.member_types,
                {}
            );
        }
        else if (std::holds_alternative<iris::Lambda_declaration const*>(declaration.data))
        {
            iris::Lambda_declaration const& lambda_declaration = *std::get<iris::Lambda_declaration const*>(declaration.data);
            write_c_lambda_declaration(stream, declaration_database, core_module, lambda_declaration);
        }
    }

    // Visits the types that the C declaration written by write_c_declaration uses.
    static void visit_c_declaration_type_references(
        iris::Declaration_database const& declaration_database,
        iris::Declaration const& declaration,
        std::function<bool(iris::Type_reference const&)> const& visitor
    )
    {
        if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
        {
            iris::visit_type_references(*std::get<iris::Struct_declaration const*>(declaration.data), visitor);
        }
        else if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
        {
            iris::visit_type_references(*std::get<iris::Union_declaration const*>(declaration.data), visitor);
        }
        else if (std::holds_alternative<iris::Lambda_declaration const*>(declaration.data))
        {
            iris::visit_type_references(*std::get<iris::Lambda_declaration const*>(declaration.data), visitor);
        }
        else if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
            if (alias_type_declaration.type.empty() || !std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                return;

            iris::Declaration_instance_storage const storage = iris::instantiate_type_instance(declaration_database, std::get<iris::Type_instance>(alias_type_declaration.type[0].data));
            iris::visit_type_references(std::get<iris::Struct_declaration>(storage.data), visitor);
        }
    }

    void write_c_function_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const core_module_name,
        iris::Function_declaration const& declaration
    )
    {
        write_iris_meta_comment(stream, core_module_name, declaration.name, "function");
        write_c_type_name(stream, declaration_database, declaration.type.output_parameter_types, std::nullopt);

        stream << " ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);

        Pointer_type_cache pointer_types{declaration_database};
        std::pmr::vector<std::size_t> const result_dependencies = get_result_dependencies(declaration, pointer_types);

        stream << '(';
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_c_type_name(stream, declaration_database, declaration.type.input_parameter_types[index], declaration.input_parameter_names[index]);

            // IRIS_LIFETIMEBOUND comes from iris_builtin.h and is empty unless IRIS_ENABLE_LIFETIMEBOUND is defined.
            if (std::ranges::contains(result_dependencies, index))
                stream << " IRIS_LIFETIMEBOUND";

            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << ");\n";
    }

    static void write_c_global_variable_declaration(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Global_variable_declaration const& declaration
    )
    {
        for (iris::Expression const& expr : declaration.initial_value.expressions)
        {
            if (!std::holds_alternative<iris::Instance_call_expression>(expr.data))
                continue;

            iris::Instance_call_expression const& instance_call = std::get<iris::Instance_call_expression>(expr.data);
            auto [key, function_expression] = iris::create_instance_call_expression_value(
                declaration_database,
                core_module.name,
                instance_call,
                declaration.initial_value
            );

            // Emit the global as an extern function pointer
            write_iris_meta_comment(stream, core_module.name, declaration.name, "global");
            stream << "extern ";
            write_c_type_name(stream, declaration_database, function_expression.declaration.type.output_parameter_types, std::nullopt);
            stream << "(* IRIS_NULLABLE ";
            write_c_declaration_name(stream, core_module.name, declaration.name, declaration.unique_name);
            stream << ")(";
            for (std::size_t index = 0; index < function_expression.declaration.input_parameter_names.size(); ++index)
            {
                write_c_type_name(stream, declaration_database, function_expression.declaration.type.input_parameter_types[index], function_expression.declaration.input_parameter_names[index]);
                if (index + 1 < function_expression.declaration.input_parameter_names.size())
                    stream << ", ";
            }
            stream << ");\n";
            return;
        }
    }

    Exported_c_header export_module_as_c_header(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& dependencies_c_file_paths,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> const declarations = sort_declarations(core_module, temporaries_allocator, temporaries_allocator);

        String_stream stream{std::ios_base::in | std::ios_base::out, temporaries_allocator};

        write_header_start(stream, core_module.name, "");
        write_includes(stream, core_module, dependencies_c_file_paths, include_directory);
        write_extern_c_begin(stream);

        // Every distinct Optional::<T> and Fixed_capacity_array::<T, N> needs its own C struct, written
        // after T and before anything that names it. Optionals of pointers are skipped: they are
        // spelled as the bare pointer.
        std::pmr::vector<iris::Type_reference> builtin_type_references{temporaries_allocator};
        std::pmr::vector<std::pmr::string> builtin_type_names{temporaries_allocator};
        std::size_t written_builtin_type_count = 0;

        auto const collect_builtin_types = [&](iris::Type_reference const& type_reference) -> bool
        {
            collect_c_builtin_struct_type_references(builtin_type_references, builtin_type_names, type_reference);
            return false;
        };

        auto const write_new_builtin_structs = [&]() -> void
        {
            for (; written_builtin_type_count < builtin_type_references.size(); ++written_builtin_type_count)
                write_c_builtin_struct(stream, declaration_database, builtin_type_references[written_builtin_type_count]);
        };

        for (iris::Declaration const& declaration : declarations)
        {
            // The declarations are sorted, so the types that these structs contain were written already.
            visit_c_declaration_type_references(declaration_database, declaration, collect_builtin_types);
            write_new_builtin_structs();
            write_c_declaration(stream, declaration_database, core_module, declaration);
        }

        // The rest is only used by functions and global variables.
        iris::visit_type_references(
            core_module,
            [&](std::string_view const, iris::Type_reference const& type_reference) -> bool { return collect_builtin_types(type_reference); }
        );
        write_new_builtin_structs();

        for (iris::Function_declaration const& declaration : core_module.export_declarations.function_declarations)
            write_c_function_declaration(stream, declaration_database, core_module.name, declaration);

        if (!core_module.export_declarations.function_declarations.empty())
            stream << '\n';

        for (iris::Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
            write_c_global_variable_declaration(stream, declaration_database, core_module, declaration);

        if (!core_module.export_declarations.global_variable_declarations.empty())
            stream << '\n';

        write_extern_c_end(stream);
        write_header_end(stream);

        std::string_view const content = stream.view();
        return {
            .content = std::pmr::string{content.begin(), content.end(), output_allocator}
        };
    }

    static void write_cpp_module_namespace(
        String_stream& stream,
        std::string_view const core_module_name
    )
    {
        for (char const character : core_module_name)
        {
            if (character == '.')
                stream << "::";
            else
                stream << character;
        }
    }

    static void write_cpp_type(
        String_stream& stream,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    );

    static void write_cpp_type(
        String_stream& stream,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    );

    static void write_cpp_array_slice_type_name(
        String_stream& stream,
        std::span<iris::Type_reference const> const array_slice_element_type
    )
    {
        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Type_instance>(array_slice_element_type[0].data))
        {
            iris::Type_instance const& type_instance = std::get<iris::Type_instance>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            stream << create_c_type_instance_name(type_instance);
            return;
        }

        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Decimal_type>(array_slice_element_type[0].data))
        {
            iris::Decimal_type const& decimal_type = std::get<iris::Decimal_type>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            write_decimal_type_name(stream, decimal_type);
            return;
        }

        auto const write_declaration_name = [&](String_stream& stream, std::string_view const module_name, std::string_view const declaration_name) -> void 
        {
            iris::Type_reference const type_reference = iris::create_custom_type_reference(module_name, declaration_name);
            write_cpp_type(stream, type_reference, std::nullopt);
        };

        write_array_slice_type_name(stream, array_slice_element_type, write_declaration_name);
    }

    static void write_cpp_type(
        String_stream& stream,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (type_reference.empty())
        {
            stream << "void";
            return;
        }

        return write_cpp_type(stream, type_reference[0], variable_name);
    }

    static void write_cpp_type(
        String_stream& stream,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            iris::Array_slice_type const& data = std::get<iris::Array_slice_type>(type_reference.data);
            write_cpp_array_slice_type_name(stream, data.element_type);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Builtin_type_reference>(type_reference.data))
        {
            iris::Builtin_type_reference const& data = std::get<iris::Builtin_type_reference>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& data = std::get<iris::Constant_array_type>(type_reference.data);
            write_cpp_type(stream, data.value_type, std::nullopt);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();

            stream << '[' << data.size << ']';
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type_reference.data);
            stream << data.name;

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Fundamental_type>(type_reference.data))
        {
            iris::Fundamental_type const& data = std::get<iris::Fundamental_type>(type_reference.data);
            write_fundamental_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& data = std::get<iris::Function_pointer_type>(type_reference.data);
            write_cpp_type(stream, data.type.output_parameter_types, std::nullopt);
            stream << "(*";
            if (variable_name.has_value())
                stream << variable_name.value();
            stream << ")(";
            for (std::size_t index = 0; index < data.input_parameter_names.size(); ++index)
            {
                std::string_view const input_parameter_name = data.input_parameter_names[index];
                iris::Type_reference const& input_parameter_type = data.type.input_parameter_types[index];
                write_cpp_type(stream, input_parameter_type, input_parameter_name);

                if (index + 1 < data.input_parameter_names.size())
                    stream << ", ";
            }
            stream << ")";
        }
        else if (std::holds_alternative<iris::Integer_type>(type_reference.data))
        {
            iris::Integer_type const& data = std::get<iris::Integer_type>(type_reference.data);
            write_integer_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Null_pointer_type>(type_reference.data))
        {
            iris::Null_pointer_type const& data = std::get<iris::Null_pointer_type>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Parameter_type>(type_reference.data))
        {
            iris::Parameter_type const& data = std::get<iris::Parameter_type>(type_reference.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
        {
            iris::Pointer_type const& data = std::get<iris::Pointer_type>(type_reference.data);
            write_cpp_type(stream, data.element_type, std::nullopt);
            if (!data.is_mutable)
                stream << " const";
            stream << "*";

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            iris::Type_instance const& data = std::get<iris::Type_instance>(type_reference.data);
            stream << create_c_type_instance_name(data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Decimal_type>(type_reference.data))
        {
            iris::Decimal_type const& data = std::get<iris::Decimal_type>(type_reference.data);
            write_decimal_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }

        // TODO
    }

    void write_cpp_using_array_slice(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name
    )
    {
        iris::Type_reference const element_type = iris::create_custom_type_reference(core_module_name, declaration_name);
        
        stream << "    using ";
        write_cpp_array_slice_type_name(stream, {&element_type, 1});
        stream << " = ::";

        auto const write_declaration_name = [&](String_stream& stream, std::string_view const module_name, std::string_view const declaration_name) -> void 
        {
            write_c_declaration_name(stream, module_name, declaration_name, unique_name);
        };
        write_array_slice_type_name(stream, {&element_type, 1}, write_declaration_name);

        stream << ";\n";
    }

    void write_cpp_using_declaration(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name,
        bool const write_builtin_structs
    )
    {
        stream << "    using " << declaration_name << " = ::";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        stream << ";\n";

        if (write_builtin_structs)
        {
            write_cpp_using_array_slice(stream, core_module_name, declaration_name, unique_name);
        }
    }

    void write_cpp_function_declaration(
        String_stream& stream,
        std::string_view const core_module_name,
        iris::Function_declaration const& declaration
    )
    {
        stream << "    inline auto " << declaration.name << "(";
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_cpp_type(stream, declaration.type.input_parameter_types[index], declaration.input_parameter_names[index]);
            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << ") -> ";
        
        write_cpp_type(stream, declaration.type.output_parameter_types, std::nullopt);
        
        stream << " { ";
        if (!declaration.type.output_parameter_types.empty())
            stream << "return ";
        stream << "::";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
        stream << "(";
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            stream << declaration.input_parameter_names[index];
            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << "); }";
        stream << "\n";
    }

    static void write_cpp_global_variable_declaration(
        String_stream& stream,
        std::string_view const core_module_name,
        iris::Global_variable_declaration const& declaration
    )
    {
        for (iris::Expression const& expr : declaration.initial_value.expressions)
        {
            if (!std::holds_alternative<iris::Instance_call_expression>(expr.data))
                continue;

            stream << "    inline auto& " << declaration.name << " = ::";
            write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
            stream << ";\n";
            return;
        }
    }

    Exported_cpp_header export_module_as_cpp_header(
        iris::Module const& core_module,
        std::filesystem::path const& c_header_file_path,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> const declarations = sort_declarations(core_module, temporaries_allocator, temporaries_allocator);

        String_stream stream{std::ios_base::in | std::ios_base::out, temporaries_allocator};

        write_header_start(stream, core_module.name, "_HPP");
        std::filesystem::path const relative_path = std::filesystem::relative(c_header_file_path, include_directory);
        stream << "#include <" << relative_path.generic_string() << ">\n\n";

        stream << "namespace ";
        write_cpp_module_namespace(stream, core_module.name);
        stream << "\n{\n";

        for (iris::Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, false);

        for (iris::Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Union_declaration const& declaration : core_module.export_declarations.union_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        if (!core_module.export_declarations.function_declarations.empty())
            stream << '\n';

        for (iris::Function_declaration const& declaration : core_module.export_declarations.function_declarations)
            write_cpp_function_declaration(stream, core_module.name, declaration);

        if (!core_module.export_declarations.global_variable_declarations.empty())
            stream << '\n';

        for (iris::Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
            write_cpp_global_variable_declaration(stream, core_module.name, declaration);

        stream << "}\n\n";

        write_header_end(stream);

        std::string_view const content = stream.view();
        return {
            .content = std::pmr::string{content.begin(), content.end(), output_allocator}
        };
    }
}
