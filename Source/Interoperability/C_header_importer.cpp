module;

#include <assert.h>
#include <stdio.h>

#include <clang-c/Index.h>

module iris.c_header_converter;

import std;

import iris.binary_serializer;
import iris.c_macro_parser;
import iris.core;
import iris.core.declarations;
import iris.core.expressions;
import iris.core.lifetimes;
import iris.core.types;
import iris.parser.convertor;
import iris.parser.type_name_parser;

namespace iris::c
{
    static constexpr bool g_debug = false;

    iris::Statement create_default_value(
        Type_reference const& value_type,
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database
    );

    struct String
    {
        String(CXString&& value) noexcept :
            value{ std::move(value) }
        {
        }
        ~String() noexcept
        {
            clang_disposeString(value);
        }

        std::string_view string_view() const noexcept
        {
            if (value.data == nullptr)
                return std::string_view{};

            return clang_getCString(value);
        }

        CXString value;
    };

    struct Evaluation_result
    {
        Evaluation_result(CXEvalResult value) noexcept :
            value{ value }
        {
        }
        ~Evaluation_result() noexcept
        {
            if (value != nullptr)
                clang_EvalResult_dispose(value);
        }

        CXEvalResult value;
    };

    struct Header_source_location
    {
        CXFile file;
        iris::Source_range_location source_location;
    };

    using Macro_replacement_text_entries = std::pmr::vector<Macro_replacement_text_entry>;
    using Macro_replacement_text_entries_cache = std::unordered_map<std::filesystem::path, std::optional<Macro_replacement_text_entries>>;

    struct Import_visitor_context
    {
        C_declarations* declarations;
        Macro_replacement_text_entries_cache* macro_replacement_text_entries_cache;
    };

    Header_source_location get_cursor_source_location(
        CXCursor const cursor
    )
    {
        CXSourceLocation const cursor_location = clang_getCursorLocation(cursor);

        CXFile file = {};
        unsigned line = 0;
        unsigned column = 0;
        unsigned offset = 0;
        clang_getExpansionLocation(
            cursor_location,
            &file,
            &line,
            &column,
            &offset
        );

        std::optional<String> file_name;
        if (file != nullptr)
        {
            file_name = clang_File_tryGetRealPathName(file);
            if (!file_name.has_value())
                file_name = clang_getFileName(file);
        }

        std::optional<std::filesystem::path> file_path = file_name.has_value() ? file_name->string_view() : std::optional<std::filesystem::path>{};

        return Header_source_location
        {
            .file = file,
            .source_location = iris::create_source_range_location(
                std::move(file_path),
                line,
                column,
                line,
                column + 1
            ),
        };
    }

    iris::Source_position get_source_position(Header_source_location const& header_source_location)
    {
        return {.line = header_source_location.source_location.range.start.line, .column = header_source_location.source_location.range.start.column };
    }

    struct Iris_meta_comment
    {
        std::pmr::string module_name;
        std::pmr::string declaration_name;
        std::pmr::string kind;
        std::optional<std::pmr::string> data;
        // Members that were a plain *T in Iris. Every other pointer member is rebuilt as Optional::<*T>.
        std::pmr::vector<std::pmr::string> raw_pointer_members;
        // Slices that were `mutable` or `owned` in Iris. C uses the same struct for all slices.
        std::pmr::vector<std::pmr::string> mutable_slices;
        std::pmr::vector<std::pmr::string> owned_slices;
    };

    std::optional<std::string_view> find_iris_meta_field(
        std::string_view const raw_comment,
        std::string_view const key
    )
    {
        std::size_t const start = raw_comment.find(key);
        if (start == std::string_view::npos)
            return std::nullopt;

        std::size_t value_begin = start + key.size();
        std::size_t value_end = value_begin;
        while (value_end < raw_comment.size())
        {
            char const character = raw_comment[value_end];
            if (std::isspace(character) || character == '*' || character == '/')
                break;

            value_end += 1;
        }

        if (value_begin == value_end)
            return std::nullopt;

        return raw_comment.substr(value_begin, value_end - value_begin);
    }

    // Fields such as `raw_pointer_members=` hold a space-separated list, so unlike the single-valued fields
    // they run to the next field or to the end of the comment.
    std::pmr::vector<std::pmr::string> find_iris_meta_list(
        std::string_view const raw_comment,
        std::string_view const key
    )
    {
        std::pmr::vector<std::pmr::string> result;

        std::size_t const start = raw_comment.find(key);
        if (start == std::string_view::npos)
            return result;

        std::string_view value = raw_comment.substr(start + key.size());

        std::size_t const comment_end = value.rfind("*/");
        if (comment_end != std::string_view::npos)
            value = value.substr(0, comment_end);

        std::size_t offset = 0;
        while (offset < value.size())
        {
            while (offset < value.size() && std::isspace(static_cast<unsigned char>(value[offset])))
                offset += 1;

            std::size_t const name_begin = offset;
            while (offset < value.size() && !std::isspace(static_cast<unsigned char>(value[offset])))
                offset += 1;

            std::string_view const name = value.substr(name_begin, offset - name_begin);
            if (name.contains('='))
                break;

            if (!name.empty())
                result.push_back(std::pmr::string{name});
        }

        return result;
    }

    // `data=` is the last field of the comment and its value contains spaces, so unlike the other
    // fields it runs to the end of the comment rather than to the next space.
    std::optional<std::string_view> find_iris_meta_data_field(
        std::string_view const raw_comment
    )
    {
        std::size_t const start = raw_comment.find("data=");
        if (start == std::string_view::npos)
            return std::nullopt;

        std::string_view value = raw_comment.substr(start + 5);

        std::size_t const comment_end = value.rfind("*/");
        if (comment_end != std::string_view::npos)
            value = value.substr(0, comment_end);

        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
            value.remove_suffix(1);

        if (value.empty())
            return std::nullopt;

        return value;
    }

    std::optional<Iris_meta_comment> parse_iris_meta_comment(CXCursor const cursor)
    {
        String const raw_comment_string = clang_Cursor_getRawCommentText(cursor);
        std::string_view const raw_comment = raw_comment_string.string_view();
        if (raw_comment.find("IRIS_META") == std::string_view::npos)
            return std::nullopt;

        std::optional<std::string_view> const module_name = find_iris_meta_field(raw_comment, "module=");
        std::optional<std::string_view> const declaration_name = find_iris_meta_field(raw_comment, "name=");
        std::optional<std::string_view> const kind = find_iris_meta_field(raw_comment, "kind=");
        if (!module_name.has_value() || !declaration_name.has_value() || !kind.has_value())
            return std::nullopt;

        std::optional<std::string_view> const data = find_iris_meta_data_field(raw_comment);

        return Iris_meta_comment
        {
            .module_name = std::pmr::string{*module_name},
            .declaration_name = std::pmr::string{*declaration_name},
            .kind = std::pmr::string{*kind},
            .data = data.has_value() ? std::optional<std::pmr::string>{std::pmr::string{*data}} : std::nullopt,
            .raw_pointer_members = find_iris_meta_list(raw_comment, " raw_pointer_members="),
            .mutable_slices = find_iris_meta_list(raw_comment, " mutable_slices="),
            .owned_slices = find_iris_meta_list(raw_comment, " owned_slices=")
        };
    }

    // Special_slices in C_header_exporter.cpp has the format of the names.
    static void set_special_slices(
        std::optional<Iris_meta_comment> const& metadata,
        std::string_view const name,
        iris::Type_reference& type
    )
    {
        if (!metadata.has_value() || (metadata->mutable_slices.empty() && metadata->owned_slices.empty()))
            return;

        std::size_t index = 0;
        iris::visit_array_slice_types(type, [&](iris::Array_slice_type& slice) -> void
        {
            std::string const slice_name = index == 0 ? std::string{name} : std::format("{}.{}", name, index);
            slice.is_mutable = std::ranges::contains(metadata->mutable_slices, std::string_view{slice_name});
            slice.is_owned = std::ranges::contains(metadata->owned_slices, std::string_view{slice_name});
            index += 1;
        });
    }

    static void set_special_slices(
        std::optional<Iris_meta_comment> const& metadata,
        std::span<std::pmr::string const> const names,
        std::span<iris::Type_reference> const types
    )
    {
        for (std::size_t index = 0; index < names.size() && index < types.size(); ++index)
            set_special_slices(metadata, names[index], types[index]);
    }

    std::optional<iris::Fundamental_type> to_fundamental_type(CXTypeKind const type_kind) noexcept
    {
        switch (type_kind)
        {
        case CXType_Bool:
            return iris::Fundamental_type::C_bool;
        case CXType_Char_U:
        case CXType_Char_S:
            return iris::Fundamental_type::C_char;
        case CXType_UChar:
            return iris::Fundamental_type::C_uchar;
        case CXType_UShort:
            return iris::Fundamental_type::C_ushort;
        case CXType_UInt:
            return iris::Fundamental_type::C_uint;
        case CXType_ULong:
            return iris::Fundamental_type::C_ulong;
        case CXType_ULongLong:
            return iris::Fundamental_type::C_ulonglong;
        case CXType_SChar:
            return iris::Fundamental_type::C_schar;
        case CXType_Short:
            return iris::Fundamental_type::C_short;
        case CXType_Int:
            return iris::Fundamental_type::C_int;
        case CXType_Long:
            return iris::Fundamental_type::C_long;
        case CXType_LongLong:
            return iris::Fundamental_type::C_longlong;
        case CXType_Float:
            return iris::Fundamental_type::Float32;
        case CXType_Double:
            return iris::Fundamental_type::Float64;
        case CXType_Half:
        case CXType_Float16:
            return iris::Fundamental_type::Float16;
            case CXType_LongDouble:
            return iris::Fundamental_type::C_longdouble;
        default:
            return std::nullopt;
        }
    }

    bool is_integer(CXTypeKind const type_kind)
    {
        switch (type_kind)
        {
        case CXType_Char16:
        case CXType_Char32:
            return true;
        default:
            return false;
        }
    }

    iris::Integer_type create_integer_type(CXTypeKind const type_kind)
    {
        switch (type_kind)
        {
        case CXType_Char16:
            return iris::Integer_type
            {
                .number_of_bits = 16,
                .is_signed = true
            };
        case CXType_Char32:
            return iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = true
            };
        default:
            throw std::runtime_error{ "Type is not integer!" };
        }
    }

    iris::Integer_type create_integer_type_from_clang_type(CXType const type)
    {
        bool const is_signed = [kind = type.kind]() -> bool
        {
            switch (kind)
            {
            case CXType_Char_S:
            case CXType_SChar:
            case CXType_Short:
            case CXType_Int:
            case CXType_Long:
            case CXType_LongLong:
                return true;
            default:
                return false;
            }
        }();

        long long const size_in_bytes = clang_Type_getSizeOf(type);
        std::uint32_t const number_of_bits = static_cast<std::uint32_t>(size_in_bytes * 8);

        return iris::Integer_type
        {
            .number_of_bits = number_of_bits,
            .is_signed = is_signed
        };
    }

    std::string_view find_enum_name(std::string_view const spelling)
    {
        std::size_t begin_word = 0;

        for (std::size_t i = 0; i < spelling.size(); ++i)
        {
            char const character = spelling[i];
            if (character == ' ' || (i + 1) == spelling.size())
            {
                std::size_t const end_word = character == ' ' ? i - begin_word : (i + 1) - begin_word;
                std::string_view const word = spelling.substr(begin_word, end_word);

                if (word != "enum" && word != "const")
                {
                    return word;
                }

                begin_word = i + 1;
            }
        }

        throw std::runtime_error("Could not find enum name!");
    }

    std::optional<iris::Type_reference> create_type_reference(C_declarations const& declarations, CXCursor cursor, CXType type);

    // The C_string and Optional_C_string typedefs of iris_builtin.h say that a char const* is
    // null-terminated, which plain char const* does not.
    std::optional<iris::Type_reference> get_c_string_typedef_type_reference(std::string_view const typedef_name, CXType const type)
    {
        if (typedef_name != "C_string" && typedef_name != "Optional_C_string")
            return std::nullopt;

        CXType const canonical_type = clang_getCanonicalType(type);
        if (canonical_type.kind != CXType_Pointer)
            return std::nullopt;

        CXType const pointee_type = clang_getPointeeType(canonical_type);
        if (pointee_type.kind != CXType_Char_S && pointee_type.kind != CXType_Char_U)
            return std::nullopt;
        if (!clang_isConstQualifiedType(pointee_type))
            return std::nullopt;

        if (typedef_name == "C_string")
            return iris::create_c_string_type_reference();

        return iris::create_optional_type_reference({ iris::create_c_string_type_reference() });
    }

    // The Iris type of the structs that the exporter writes for Array_slice, Optional and Fixed_capacity_array.
    // The type inside is read from the members, because the name of the struct does not have all of it.
    static std::optional<iris::Type_reference> create_iris_builtin_type_reference(
        C_declarations const& declarations,
        CXType const struct_type,
        std::string_view const struct_name
    )
    {
        bool const is_array_slice = struct_name.starts_with("Array_slice_");
        bool const is_optional = struct_name.starts_with("Optional_");
        bool const is_fixed_capacity_array = struct_name.starts_with("Fixed_capacity_array_");
        if (!is_array_slice && !is_optional && !is_fixed_capacity_array)
            return std::nullopt;

        std::pmr::vector<CXCursor> members;
        clang_Type_visitFields(
            struct_type,
            [](CXCursor const member, CXClientData const client_data) -> CXVisitorResult
            {
                static_cast<std::pmr::vector<CXCursor>*>(client_data)->push_back(member);
                return CXVisit_Continue;
            },
            &members
        );

        auto const find_member = [&](std::string_view const name) -> std::optional<CXCursor>
        {
            for (CXCursor const& member : members)
            {
                String const member_name = { clang_getCursorSpelling(member) };
                if (member_name.string_view() == name)
                    return member;
            }
            return std::nullopt;
        };

        std::optional<CXCursor> const value_member = find_member(is_optional ? "value" : (is_array_slice ? "data" : "values"));
        std::optional<CXCursor> const other_member = find_member(is_optional ? "has_value" : (is_array_slice ? "size" : "length"));
        if (members.size() != 2 || !value_member.has_value() || !other_member.has_value())
            return std::nullopt;

        // The nullability is around the type of the member.
        CXType member_type = clang_getCursorType(value_member.value());
        while (member_type.kind == CXType_Attributed)
            member_type = clang_Type_getModifiedType(member_type);

        if (is_array_slice)
        {
            if (member_type.kind != CXType_Pointer)
                return std::nullopt;

            std::optional<iris::Type_reference> element_type = create_type_reference(declarations, value_member.value(), clang_getPointeeType(member_type));
            return iris::Type_reference
            {
                .data = iris::Array_slice_type
                {
                    .element_type = element_type.has_value() ? std::pmr::vector<iris::Type_reference>{std::move(*element_type)} : std::pmr::vector<iris::Type_reference>{},
                    .is_mutable = false,
                }
            };
        }

        if (is_optional)
        {
            std::optional<iris::Type_reference> value_type = create_type_reference(declarations, value_member.value(), clang_getCursorType(value_member.value()));
            if (!value_type.has_value())
                return std::nullopt;
            return iris::create_optional_type_reference({ std::move(*value_type) });
        }

        if (member_type.kind != CXType_ConstantArray)
            return std::nullopt;

        std::optional<iris::Type_reference> value_type = create_type_reference(declarations, value_member.value(), clang_getArrayElementType(member_type));
        if (!value_type.has_value())
            return std::nullopt;

        return iris::Type_reference
        {
            .data = iris::Fixed_capacity_array_type
            {
                .value_type = { std::move(*value_type) },
                .capacity = static_cast<std::uint64_t>(clang_getArraySize(member_type)),
            }
        };
    }

    std::optional<iris::Type_reference> create_array_parameter_type_reference(C_declarations const& declarations, CXCursor const cursor, CXType const array_type)
    {
        CXType const element_type = clang_getArrayElementType(array_type);
        std::optional<iris::Type_reference> element_type_reference = create_type_reference(declarations, cursor, element_type);

        iris::Pointer_type pointer_type
        {
            .element_type = element_type_reference.has_value() ? std::pmr::vector<iris::Type_reference>{std::move(*element_type_reference)} : std::pmr::vector<iris::Type_reference>{},
            .is_mutable = !clang_isConstQualifiedType(element_type)
        };

        return iris::Type_reference
        {
            .data = std::move(pointer_type)
        };
    }

    iris::Function_type create_function_type(C_declarations const& declarations, CXCursor const cursor, CXType const function_type)
    {
        CXType const result_type = clang_getResultType(function_type);
        std::optional<iris::Type_reference> result_type_reference = create_type_reference(declarations, cursor, result_type);
        std::pmr::vector<iris::Type_reference> output_parameter_types =
            result_type_reference.has_value() ?
            std::pmr::vector<iris::Type_reference>{*result_type_reference} :
            std::pmr::vector<iris::Type_reference>{};

        int const number_of_arguments = clang_getNumArgTypes(function_type);

        std::pmr::vector<iris::Type_reference> input_parameter_types;
        input_parameter_types.reserve(number_of_arguments);

        for (int argument_index = 0; argument_index < number_of_arguments; ++argument_index)
        {
            CXType const argument_type = clang_getArgType(function_type, argument_index);

            // In C, a parameter declared as an array is a pointer to its first element, so the
            // callee writes through it into the caller's array.
            std::optional<iris::Type_reference> parameter_type =
                argument_type.kind == CXType_ConstantArray ?
                create_array_parameter_type_reference(declarations, cursor, argument_type) :
                create_type_reference(declarations, cursor, argument_type);
            if (!parameter_type.has_value())
            {
                throw std::runtime_error{ "Parameter type is void which is invalid!" };
            }

            input_parameter_types.push_back(std::move(*parameter_type));
        }

        bool const is_variadic = clang_isFunctionTypeVariadic(function_type) == 1;

        iris::Function_type h_function_type
        {
            .input_parameter_types = std::move(input_parameter_types),
            .output_parameter_types = std::move(output_parameter_types),
            .is_variadic = is_variadic
        };

        return h_function_type;
    }

    iris::Function_pointer_type create_function_pointer_type(C_declarations const& declarations, CXCursor const cursor, CXType const function_type)
    {
        iris::Function_type h_function_type = create_function_type(declarations, cursor, function_type);

        int const number_of_arguments = clang_getNumArgTypes(function_type);

        std::pmr::vector<std::pmr::string> input_parameter_names;
        input_parameter_names.reserve(number_of_arguments);

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            std::pmr::vector<std::pmr::string>* const input_parameter_names = reinterpret_cast<std::pmr::vector<std::pmr::string>*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_ParmDecl)
            {
                String const input_parameter_spelling = clang_getCursorSpelling(current_cursor);
                std::string_view const input_parameter_name = input_parameter_spelling.string_view();
                std::pmr::string name = !input_parameter_name.empty() ? std::pmr::string{ input_parameter_name } : std::pmr::string{ std::format("parameter_{}", input_parameter_names->size()) };

                input_parameter_names->push_back(std::move(name));
            }

            return CXChildVisit_Continue;
        };

        clang_visitChildren(
            cursor,
            visitor,
            &input_parameter_names
        );

        CXType const result_type = clang_getResultType(function_type);
        std::optional<iris::Type_reference> result_type_reference = create_type_reference(declarations, cursor, result_type);
        std::pmr::vector<std::pmr::string> output_parameter_names;
        if (result_type_reference.has_value())
            output_parameter_names.emplace_back("result");

        iris::Function_pointer_type h_function_pointer_type
        {
            .type = std::move(h_function_type),
            .input_parameter_names = std::move(input_parameter_names),
            .output_parameter_names = std::move(output_parameter_names),
        };

        return h_function_pointer_type;
    }

    std::string_view remove_type(std::string_view const string)
    {
        if (string.starts_with("const "))
        {
            return remove_type(string.substr(6));
        }

        if (string.starts_with("enum "))
        {
            return string.substr(5);
        }
        else if (string.starts_with("struct "))
        {
            return string.substr(7);
        }
        else if (string.starts_with("union "))
        {
            return string.substr(6);
        }
        else
        {
            return string;
        }
    }

    std::optional<iris::Type_reference> create_type_reference(C_declarations const& declarations, CXCursor const cursor, CXType const type)
    {
        {
            std::optional<iris::Fundamental_type> const fundamental_type =
                to_fundamental_type(type.kind);

            if (fundamental_type)
            {
                return iris::Type_reference
                {
                    .data = *fundamental_type
                };
            }

            if (is_integer(type.kind))
            {
                iris::Integer_type const integer_type = create_integer_type(type.kind);

                return iris::Type_reference
                {
                    .data = integer_type
                };
            }
        }

        switch (type.kind)
        {
        case CXType_Auto:
        {
            CXCursor const initializer_cursor = clang_Cursor_getVarDeclInitializer(cursor);

            if (clang_Cursor_isNull(initializer_cursor))
                return std::nullopt;

            CXType const result_type = clang_getCursorType(initializer_cursor);
            if (result_type.kind == CXType_Auto)
                return std::nullopt;
            
            return create_type_reference(declarations, initializer_cursor, result_type);
        }
        case CXType_Complex:
        {
            std::cerr << "Warning: ignoring _Complex type\n";
            return std::nullopt;
        }
        case CXType_Dependent:
        {
            std::cerr << "Warning: ignoring dependent type\n";
            return std::nullopt;
        }
        case CXType_IncompleteArray:
        case CXType_Pointer:
        {
            CXType const pointee_type = type.kind == CXType_Pointer ? clang_getPointeeType(type) : clang_getArrayElementType(type);

            CXCursor const pointee_declaration = clang_getTypeDeclaration(pointee_type);

            std::optional<Type_reference> element_type = create_type_reference(declarations, cursor, pointee_type);
            if (element_type.has_value() && std::holds_alternative<Function_pointer_type>(element_type->data))
                return element_type;

            bool const is_const = clang_isConstQualifiedType(pointee_type);

            iris::Type_reference pointer_type
            {
                .data = iris::Pointer_type
                {
                    .element_type = element_type.has_value() ? std::pmr::vector<Type_reference>{std::move(*element_type)} : std::pmr::vector<Type_reference>{},
                    .is_mutable = !is_const
                }
            };

            // An array is never null.
            if (type.kind == CXType_IncompleteArray)
                return pointer_type;

            // C gives no guarantee that a pointer isn't null, so Iris code must check. A _Nonnull
            // pointer is a CXType_Attributed, which removes the Optional.
            return iris::create_optional_type_reference({ std::move(pointer_type) });
        }
        case CXType_Attributed:
        {
            CXType const modified_type = clang_Type_getModifiedType(type);
            std::optional<iris::Type_reference> type_reference = create_type_reference(declarations, cursor, modified_type);

            if (!type_reference.has_value() || clang_Type_getNullability(type) != CXTypeNullability_NonNull)
                return type_reference;

            // '_Nonnull' on a typedef of a pointer: the alias may be null, so use the type it names.
            if (std::holds_alternative<iris::Custom_type_reference>(type_reference->data))
                type_reference = create_type_reference(declarations, cursor, clang_getCanonicalType(modified_type));

            if (type_reference.has_value() && iris::is_optional_represented_as_pointer(type_reference.value()))
                return iris::get_optional_value_type(type_reference.value());

            return type_reference;
        }
        case CXType_Enum:
        {
            String const enum_type_spelling = clang_getTypeSpelling(type);
            std::string_view const enum_type_name = find_enum_name(enum_type_spelling.string_view());

            auto const location = std::find_if(
                declarations.enum_declarations.begin(),
                declarations.enum_declarations.end(),
                [enum_type_name](iris::Enum_declaration const& declaration) -> bool { return declaration.name == enum_type_name; }
            );

            if (location == declarations.enum_declarations.end())
            {
                auto const metadata_location = declarations.metadata_by_c_name.find(std::pmr::string{enum_type_name});
                if (metadata_location != declarations.metadata_by_c_name.end())
                {
                    return iris::create_custom_type_reference(metadata_location->second.module_name, metadata_location->second.declaration_name);
                }

                std::string const message = std::format("Could not find enum with name '{}'\n", enum_type_name);
                std::cerr << message;
                throw std::runtime_error{ message };
            }

            iris::Enum_declaration const& declaration = *location;

            iris::Custom_type_reference reference
            {
                .module_reference = {
                    .name = declarations.module_name
                },
                .name = declaration.name
            };

            return iris::Type_reference
            {
                .data = std::move(reference)
            };
        }
        case CXType_Typedef:
        case CXType_Unexposed:
        {
            String const type_spelling = { clang_getTypedefName(type) };
            std::string_view const typedef_name = type_spelling.string_view();

            std::optional<iris::Type_reference> c_string_type_reference = get_c_string_typedef_type_reference(typedef_name, type);
            if (c_string_type_reference.has_value())
                return std::move(c_string_type_reference.value());

            if (typedef_name.starts_with("__builtin_"))
            {
                iris::Builtin_type_reference reference
                {
                    .value = std::pmr::string{typedef_name}
                };

                return iris::Type_reference
                {
                    .data = std::move(reference)
                };
            }

            auto const location = std::find_if(
                declarations.alias_type_declarations.begin(),
                declarations.alias_type_declarations.end(),
                [typedef_name](iris::Alias_type_declaration const& declaration) -> bool { return declaration.name == typedef_name; }
            );

            if (location == declarations.alias_type_declarations.end())
            {
                auto const metadata_location = declarations.metadata_by_c_name.find(std::pmr::string{typedef_name});
                if (metadata_location != declarations.metadata_by_c_name.end())
                {
                    return iris::create_custom_type_reference(metadata_location->second.module_name, metadata_location->second.declaration_name);
                }

                CXType const canonical_type = clang_getCanonicalType(type);
                return create_type_reference(declarations, cursor, canonical_type);
            }

            iris::Alias_type_declaration const& declaration = *location;

            iris::Custom_type_reference reference
            {
                .module_reference = {
                    .name = declarations.module_name
                },
                .name = declaration.name
            };

            return iris::Type_reference
            {
                .data = std::move(reference)
            };
        }
        case CXType_FunctionProto:
        {
            iris::Function_pointer_type function_pointer_type = create_function_pointer_type(declarations, cursor, type);
            return iris::Type_reference
            {
                .data = std::move(function_pointer_type)
            };
        }
        case CXType_Record:
        {
            String const type_spelling = { clang_getTypeSpelling(type) };
            std::string_view const type_spelling_string = type_spelling.string_view();
            std::string_view type_name = remove_type(type_spelling_string);

            auto const location = declarations.metadata_by_c_name.find(std::pmr::string{type_name});
            if (location != declarations.metadata_by_c_name.end())
            {
                return iris::create_custom_type_reference(location->second.module_name, location->second.declaration_name);
            }

            if (declarations.is_iris_declaration)
            {
                std::optional<iris::Type_reference> builtin_type = create_iris_builtin_type_reference(declarations, type, type_name);
                if (builtin_type.has_value())
                    return builtin_type;
            }

            return iris::create_custom_type_reference(declarations.module_name, type_name);
        }
        case CXType_Void:
        {
            return std::nullopt;
        }
        case CXType_NullPtr:
        {
            // C23 nullptr_t (declared by clang's stddef.h) has the same representation as void*.
            return iris::Type_reference
            {
                .data = iris::Pointer_type
                {
                    .element_type = {},
                    .is_mutable = true
                }
            };
        }
        case CXType_Elaborated:
        {
            CXType const named_type = clang_Type_getNamedType(type);
            return create_type_reference(declarations, cursor, named_type);
        }
        case CXType_ConstantArray:
        {
            CXType const element_type = clang_getArrayElementType(type);
            long long const size = clang_getArraySize(type);

            std::optional<iris::Type_reference> element_type_reference = create_type_reference(declarations, cursor, element_type);

            if (!element_type_reference.has_value())
            {
                std::string const message = "Element type of an array cannot be void!";
                std::cerr << message << '\n';
                throw std::runtime_error{ message };
            }

            iris::Constant_array_type reference
            {
                .value_type = {std::move(*element_type_reference)},
                .size = static_cast<std::uint64_t>(size)
            };

            return iris::Type_reference
            {
                .data = std::move(reference)
            };
        }
        case CXType_Vector:
        case CXType_ExtVector:
        {
            std::optional<iris::Type_reference> element_type_reference = create_type_reference(declarations, cursor, clang_getElementType(type));
            if (!element_type_reference.has_value())
                return std::nullopt;

            return iris::Type_reference
            {
                .data = iris::Simd_type
                {
                    .element_type = {std::move(*element_type_reference)},
                    .lane_count = static_cast<std::uint64_t>(clang_getNumElements(type))
                }
            };
        }
        case CXType_Float128:
        {
            std::cerr << "Warning: ignoring Float128 type\n";
            return std::nullopt;
        }
        default:
        {
            Header_source_location const source_location = get_cursor_source_location(cursor);
            String const file_path = { clang_getFileName(source_location.file) };

            String const type_spelling = { clang_getTypeSpelling(type) };
            String const type_kind_spelling = { clang_getTypeKindSpelling(type.kind) };

            std::cerr << std::format("{}: Line {} Column {} Did not recognize type.kind '{}'! Type name is '{}\n", file_path.string_view(), source_location.source_location.range.start.line, source_location.source_location.range.start.column, type_kind_spelling.string_view(), type_spelling.string_view());
            throw std::runtime_error{ "Did not recognize type.kind!" };
        }
        }
    }

    std::optional<iris::Alias_type_declaration> create_alias_type_declaration(C_declarations& declarations, CXCursor const cursor)
    {
        CXType const type = clang_getCursorType(cursor);
        String const type_spelling = { clang_getTypeSpelling(type) };
        std::string_view const type_name = type_spelling.string_view();

        CXType const underlying_type = clang_getTypedefDeclUnderlyingType(cursor);
        String const underlying_type_spelling = { clang_getTypeSpelling(underlying_type) };
        std::string_view const underlying_type_name = remove_type(underlying_type_spelling.string_view());

        if (type_name == underlying_type_name)
            return std::nullopt;

        if (get_c_string_typedef_type_reference(type_name, type).has_value())
            return std::nullopt;

        std::pmr::string declaration_name = std::pmr::string{type_name};
        std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(cursor);
        if (metadata.has_value())
        {
            declaration_name = metadata->declaration_name;

            declarations.metadata_by_c_name[std::pmr::string{type_name}] = Imported_declaration_metadata
            {
                .module_name = std::pmr::string{metadata->module_name},
                .declaration_name = std::pmr::string{metadata->declaration_name},
                .kind = std::pmr::string{metadata->kind}
            };
        }

        std::optional<iris::Type_reference> underlying_type_reference = create_type_reference(declarations, cursor, underlying_type);

        std::pmr::vector<iris::Type_reference> alias_type;
        if (underlying_type_reference.has_value())
        {
            set_special_slices(metadata, "type", *underlying_type_reference);
            alias_type.push_back(*underlying_type_reference);
        }

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        return iris::Alias_type_declaration
        {
            .name = declaration_name,
            .unique_name = declaration_name,
            .type = std::move(alias_type),
            .source_location = cursor_location.source_location,
        };
    }

    iris::Enum_declaration create_enum_declaration(C_declarations& declarations, CXCursor const cursor)
    {
        using Enum_values = std::pmr::vector<iris::Enum_value>;

        CXType const enum_type = clang_getCursorType(cursor);

        String const enum_type_spelling = clang_getTypeSpelling(enum_type);
        std::string_view const enum_type_name = find_enum_name(enum_type_spelling.string_view());

        std::pmr::string declaration_name = std::pmr::string{enum_type_name};
        std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(cursor);
        if (metadata.has_value())
        {
            declaration_name = metadata->declaration_name;

            declarations.metadata_by_c_name[std::pmr::string{enum_type_name}] = Imported_declaration_metadata
            {
                .module_name = std::pmr::string{metadata->module_name},
                .declaration_name = std::pmr::string{metadata->declaration_name},
                .kind = std::pmr::string{metadata->kind}
            };
        }

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Enum_values* const values = reinterpret_cast<Enum_values*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_EnumConstantDecl)
            {
                String const enum_constant_spelling = clang_getCursorSpelling(current_cursor);
                std::string_view const enum_constant_name = enum_constant_spelling.string_view();

                CXType const underlying_type = clang_getEnumDeclIntegerType(parent);
                iris::Integer_type const integer_type = create_integer_type_from_clang_type(underlying_type);

                std::pmr::string const enum_constant_value_str = integer_type.is_signed
                    ? std::pmr::string{std::to_string(clang_getEnumConstantDeclValue(current_cursor))}
                    : std::pmr::string{std::to_string(clang_getEnumConstantDeclUnsignedValue(current_cursor))};

                iris::Statement statement_value
                {
                    .expressions = {
                        iris::Expression
                        {
                            .data = iris::Constant_expression
                            {
                                .type = {
                                    .data = integer_type
                                },
                                .data = enum_constant_value_str
                            }
                        }
                    }
                };

                values->push_back(
                    iris::Enum_value
                    {
                        .name = std::pmr::string{enum_constant_name},
                        .value = std::move(statement_value)
                    }
                );
            }

            return CXChildVisit_Continue;
        };

        Enum_values values;

        clang_visitChildren(
            cursor,
            visitor,
            &values
        );

        // The exporter puts the name of the enum before the name of each value.
        if (metadata.has_value())
        {
            std::pmr::string const prefix = std::pmr::string{enum_type_name} + "_";
            for (iris::Enum_value& value : values)
            {
                if (value.name.starts_with(prefix))
                    value.name.erase(0, prefix.size());
            }

            declarations.iris_enum_names.insert(declaration_name);
        }

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        return iris::Enum_declaration
        {
            .name = declaration_name,
            .unique_name = declaration_name,
            .values = std::move(values),
            .source_location = cursor_location.source_location,
        };
    }

    iris::Forward_declaration create_forward_declaration(C_declarations const& declarations, CXCursor const cursor)
    {
        CXType const type = clang_getCursorType(cursor);
        String const type_spelling = { clang_getTypeSpelling(type) };
        std::string_view const type_name = remove_type(type_spelling.string_view());

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        return iris::Forward_declaration
        {
            .name = std::pmr::string{type_name},
            .unique_name = std::pmr::string{type_name},
            .source_location = cursor_location.source_location,
        };
    }

    std::pmr::vector<std::pmr::string> create_input_parameter_names(CXCursor const cursor)
    {
        int const number_of_arguments = clang_Cursor_getNumArguments(cursor);

        std::pmr::vector<std::pmr::string> parameter_names;
        parameter_names.reserve(number_of_arguments);

        for (int argument_index = 0; argument_index < number_of_arguments; ++argument_index)
        {
            CXCursor const argument_cursor = clang_Cursor_getArgument(cursor, argument_index);
            String const argument_name = { clang_getCursorSpelling(argument_cursor) };

            parameter_names.push_back(std::pmr::string{ argument_name.string_view() });
        }

        return parameter_names;
    }

    std::pmr::vector<std::pmr::string> create_output_parameter_names(std::size_t const number_of_outputs)
    {
        if (number_of_outputs == 0)
        {
            return {};
        }

        return std::pmr::vector<std::pmr::string>{"result"};
    }

    std::pmr::vector<iris::Source_position> create_input_parameter_source_positions(
        CXCursor const cursor
    )
    {
        int const number_of_arguments = clang_Cursor_getNumArguments(cursor);

        std::pmr::vector<iris::Source_position> parameter_source_positions;
        parameter_source_positions.reserve(number_of_arguments);

        for (int argument_index = 0; argument_index < number_of_arguments; ++argument_index)
        {
            CXCursor const argument_cursor = clang_Cursor_getArgument(cursor, argument_index);

            Header_source_location const cursor_location = get_cursor_source_location(
                argument_cursor
            );

            parameter_source_positions.push_back(get_source_position(cursor_location));
        }

        return parameter_source_positions;
    }

    std::pmr::vector<iris::Source_position> create_output_parameter_source_positions(
        CXCursor const cursor,
        std::size_t const number_of_outputs
    )
    {
        if (number_of_outputs == 0)
            return {};

        CXType const return_type = clang_getResultType(clang_getCursorType(cursor));
        CXCursor const return_type_cursor = clang_getTypeDeclaration(return_type);

        CXSourceRange const cursor_extent = clang_getCursorExtent(cursor);
        CXSourceLocation const start_location = clang_getRangeStart(cursor_extent);

        CXFile file = {};
        unsigned line = 0;
        unsigned column = 0;
        clang_getFileLocation(
            start_location,
            &file,
            &line,
            &column,
            nullptr
        );

        return
        {
            {
                .line = line,
                .column = column,
            }
        };
    }

    std::string_view get_line_without_comments(std::string_view const line, bool const is_multi_line_comment)
    {
        std::size_t begin_index = 0;

        if (is_multi_line_comment && line.size() >= 2)
        {
            if (line.starts_with("/**"))
                begin_index = 3;
            else if (line.starts_with("/*"))
                begin_index = 2;
            else if (line.starts_with(" */"))
                begin_index = 3;
            else if (line.starts_with(" *"))
                begin_index = 2;
        }

        std::string_view const rest_of_line{line.begin() + begin_index, line.end()};
        if (rest_of_line.starts_with(" "))
            return rest_of_line.substr(1);

        return rest_of_line;
    }

    bool is_whitespace_or_newline(char const character)
    {
        switch (character)
        {
        case ' ':
        case '\t':
        case '\r':
        case '\n':
            return true;
        default:
            return false;
        }
    }
    
    bool is_empty_line(std::string_view const line)
    {
        return std::ranges::all_of(line, is_whitespace_or_newline);
    }

    std::pmr::string remove_whitespace_or_new_line_characters(std::string_view const text)
    {
        std::size_t start_index = 0;
        if (text.starts_with(" "))
            start_index += 1;

        std::pmr::string output;
        output.reserve(text.size());

        for (std::size_t index = start_index; index < text.size(); ++index)
        {
            char const character = text[index];

            if (character == '\n' || character == '\r')
            {
                if (index + 1 < text.size() && text[index + 1] != ' ')
                    output.push_back(' ');
                
                continue;
            }
            
            output.push_back(character);
        }

        return output;
    }

    bool is_input_parameter_line_comment(std::string_view const line)
    {
        return line.starts_with("\\param") || line.starts_with("@param");
    }

    bool is_output_parameter_line_comment(std::string_view const line)
    {
        return line.starts_with("\\return") || line.starts_with("@return");
    }

    bool is_parameter_line_comment(std::string_view const line)
    {
        return is_input_parameter_line_comment(line) || is_output_parameter_line_comment(line);
    }

    std::pmr::string format_input_parameter_line_comment(std::string_view const line)
    {
        constexpr std::size_t begin_parameter_name_index = 7;
        std::size_t const end_parameter_name_index = line.find_first_of(" ", begin_parameter_name_index);
        std::string_view const parameter_name = line.substr(begin_parameter_name_index, end_parameter_name_index - begin_parameter_name_index);

        std::string_view const rest_of_line = line.substr(end_parameter_name_index + 1);

        std::string const formatted_line = std::format("@input_parameter {}: {}", parameter_name, rest_of_line);
        return std::pmr::string{formatted_line};
    }

    std::pmr::string format_output_parameter_line_comment(std::string_view const line)
    {
        std::string_view const rest_of_line = line.substr(8);

        std::string const formatted_line = std::format("@output_parameter result: {}", rest_of_line);
        return std::pmr::string{formatted_line};
    }

    std::pair<std::optional<std::pmr::string>, std::size_t> get_continuous_text(
        std::span<std::pmr::string const> const lines,
        std::size_t const line_index,
        bool const is_multi_line_comment
    )
    {
        std::stringstream stream;

        std::size_t current_line_index = line_index;
        while (current_line_index < lines.size())
        {
            std::pmr::string const& line = lines[current_line_index];
            std::string_view const line_without_comments = get_line_without_comments(line, is_multi_line_comment);

            if (line_without_comments.find("IRIS_META") != std::string_view::npos)
            {
                current_line_index += 1;
                continue;
            }

            if (is_empty_line(line_without_comments))
            {
                current_line_index += 1;    
                break;
            }
            else if (is_parameter_line_comment(line_without_comments) && current_line_index > line_index)
            {
                break;
            }

            stream << line_without_comments;

            current_line_index += 1;
        }

        std::string const result = stream.str();
        if (result.empty())
            return std::make_pair(std::optional<std::pmr::string>{}, current_line_index);

        std::pmr::string const clean_line = remove_whitespace_or_new_line_characters(result);

        return std::make_pair(std::optional<std::pmr::string>{std::pmr::string{clean_line}}, current_line_index);
    }

    std::optional<std::pmr::string> create_function_comment(
        CXCursor const cursor
    )
    {
        String const raw_comment_string = clang_Cursor_getRawCommentText(cursor);
        std::string_view const raw_comment = raw_comment_string.string_view();
        if (raw_comment.empty())
            return std::nullopt;

        bool const is_multi_line_comment = raw_comment.starts_with("/*");

        std::pmr::string short_description;
        std::pmr::string long_description;
        std::pmr::vector<std::pmr::string> input_parameter_descriptions;
        std::pmr::vector<std::pmr::string> output_parameter_descriptions;

        std::size_t new_lines = 0;

        std::pmr::vector<std::pmr::string> lines;
        for (auto const& line : std::views::split(raw_comment, '\n'))
            lines.push_back(std::pmr::string{line.begin(), line.end()});

        std::size_t line_index = 0;
        while (line_index < lines.size())
        {
            std::pair<std::optional<std::pmr::string>, std::size_t> const result = get_continuous_text(lines, line_index, is_multi_line_comment);

            std::optional<std::pmr::string> const continuous_text = result.first;
            if (continuous_text.has_value())
            {
                if (short_description.empty())
                {
                    short_description = *continuous_text;
                }
                else if (is_input_parameter_line_comment(*continuous_text))
                {
                    input_parameter_descriptions.push_back(*continuous_text);
                }
                else if (is_output_parameter_line_comment(*continuous_text))
                {
                    output_parameter_descriptions.push_back(*continuous_text);
                }
                else
                {
                    if (!long_description.empty())
                        long_description += "\n\n";
                    long_description += *continuous_text;
                }
            }
            
            line_index = result.second;
        }

        std::stringstream stream;

        if (!short_description.empty())
        {
            stream << short_description << '\n';
            if (!long_description.empty() || (input_parameter_descriptions.size() + output_parameter_descriptions.size()) > 0)
                stream << '\n';
        }

        if (!long_description.empty())
        {
            stream << long_description << '\n';
            if ((input_parameter_descriptions.size() + output_parameter_descriptions.size()) > 0)
                stream << '\n';
        }

        for (std::pmr::string const& comment : input_parameter_descriptions)
        {
            if (!comment.empty())
            {
                std::pmr::string formatted_comment = format_input_parameter_line_comment(comment);
                stream << formatted_comment << '\n';
            }
        }

        for (std::pmr::string const& comment : output_parameter_descriptions)
        {
            if (!comment.empty())
            {
                std::pmr::string formatted_comment = format_output_parameter_line_comment(comment);
                stream << formatted_comment << '\n';
            }
        }

        return std::pmr::string{stream.str()};
    }

    // libclang has no cursor kind for the attribute, which may also come from a macro, so its name is looked
    // for in the parameter as clang prints it.
    static bool is_lifetimebound(CXCursor const parameter_cursor)
    {
        auto const visitor = [](CXCursor const child, CXCursor, CXClientData const client_data) -> CXChildVisitResult
        {
            if (clang_getCursorKind(child) != CXCursor_UnexposedAttr)
                return CXChildVisit_Continue;

            *static_cast<bool*>(client_data) = true;
            return CXChildVisit_Break;
        };

        bool has_unexposed_attribute = false;
        clang_visitChildren(parameter_cursor, visitor, &has_unexposed_attribute);
        if (!has_unexposed_attribute)
            return false;

        CXPrintingPolicy const policy = clang_getCursorPrintingPolicy(parameter_cursor);
        String const text = { clang_getCursorPrettyPrinted(parameter_cursor, policy) };
        clang_PrintingPolicy_dispose(policy);
        return text.string_view().contains("lifetimebound");
    }

    iris::Function_declaration create_function_declaration(C_declarations const& declarations, CXCursor const cursor)
    {
        String const cursor_spelling = { clang_getCursorSpelling(cursor) };
        std::pmr::string function_name = std::pmr::string{cursor_spelling.string_view()};

        std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(cursor);
        if (metadata.has_value())
        {
            function_name = metadata->declaration_name;
        }

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        CXType const function_type = clang_getCursorType(cursor);

        iris::Function_type h_function_type = create_function_type(declarations, cursor, function_type);

        std::pmr::vector<std::pmr::string> input_parameter_names = create_input_parameter_names(cursor);
        std::pmr::vector<std::pmr::string> output_parameter_names = create_output_parameter_names(h_function_type.output_parameter_types.size());

        std::pmr::vector<iris::Source_position> input_parameter_source_positions = create_input_parameter_source_positions(cursor);
        std::pmr::vector<iris::Source_position> output_parameter_source_positions = create_output_parameter_source_positions(cursor, h_function_type.output_parameter_types.size());

        std::optional<std::pmr::string> comment = create_function_comment(cursor);

        set_special_slices(metadata, input_parameter_names, h_function_type.input_parameter_types);
        if (!h_function_type.output_parameter_types.empty())
            set_special_slices(metadata, "return", h_function_type.output_parameter_types[0]);

        iris::Function_declaration declaration
        {
            .name = function_name,
            // The symbol of the function, which is not its Iris name if Iris exported it.
            .unique_name = std::pmr::string{cursor_spelling.string_view()},
            .type = std::move(h_function_type),
            .input_parameter_names = std::move(input_parameter_names),
            .output_parameter_names = std::move(output_parameter_names),
            .linkage = iris::Linkage::External,
            .comment = std::move(comment),
            .source_location = cursor_location.source_location,
            .input_parameter_source_positions = std::move(input_parameter_source_positions),
            .output_parameter_source_positions = std::move(output_parameter_source_positions),
            .lifetime_checking = iris::Lifetime_checking::Trusted,
        };

        for (int argument_index = 0; argument_index < clang_Cursor_getNumArguments(cursor); ++argument_index)
        {
            if (is_lifetimebound(clang_Cursor_getArgument(cursor, argument_index)))
                iris::add_result_dependency(declaration, static_cast<std::size_t>(argument_index));
        }

        return declaration;
    }

    std::optional<std::pmr::string> get_cached_macro_replacement_text(
        std::string_view const macro_name,
        iris::Source_range_location const& source_location,
        Macro_replacement_text_entries_cache& replacement_text_entries_cache
    )
    {
        if (!source_location.file_path.has_value())
            return std::nullopt;

        std::filesystem::path const& file_path = source_location.file_path.value();

        auto location = replacement_text_entries_cache.find(file_path);
        if (location == replacement_text_entries_cache.end())
        {
            auto const loaded_entries = get_macro_replacement_text_entries(file_path);
            location = replacement_text_entries_cache.insert_or_assign(file_path, loaded_entries).first;
        }

        if (!location->second.has_value())
            return get_macro_replacement_text(macro_name, source_location);

        for (Macro_replacement_text_entry const& entry : *location->second)
        {
            if (entry.line != source_location.range.start.line || entry.name != macro_name)
                continue;

            if (!entry.replacement_text.has_value())
                return std::nullopt;

            return entry.replacement_text;
        }

        return std::nullopt;
    }

    C_macro_declaration create_macro_declaration(
        CXCursor const cursor,
        Macro_replacement_text_entries_cache& replacement_text_entries_cache
    )
    {
        String const macro_spelling = { clang_getCursorSpelling(cursor) };
        std::string_view const macro_name = macro_spelling.string_view();

        bool const is_function_like = clang_Cursor_isMacroFunctionLike(cursor) != 0;

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        C_macro_declaration macro
        {
            .name = std::pmr::string{ macro_name },
            .is_function_like = is_function_like,
            .replacement_text = get_cached_macro_replacement_text(macro_name, cursor_location.source_location, replacement_text_entries_cache),
            .source_location = cursor_location.source_location,
        };

        return macro;
    }

    std::optional<iris::Statement> get_global_variable_initial_value(CXCursor const cursor, iris::Type_reference const& type)
    {
        CXCursor const initializer_cursor = clang_Cursor_getVarDeclInitializer(cursor);

        if (!clang_Cursor_isNull(initializer_cursor))
        {
            Evaluation_result const evaluation_result = clang_Cursor_Evaluate(initializer_cursor);
            if (evaluation_result.value != nullptr)
            {
                switch (clang_EvalResult_getKind(evaluation_result.value))
                {
                case CXEval_Int:
                {
                    if (clang_EvalResult_isUnsignedInt(evaluation_result.value) != 0)
                    {
                        unsigned long long const value = clang_EvalResult_getAsUnsigned(evaluation_result.value);
                        return iris::create_statement(
                            {
                                iris::create_constant_expression(
                                    type,
                                    std::to_string(value)
                                )
                            }
                        );
                    }
                    else
                    {
                        long long const value = clang_EvalResult_getAsLongLong(evaluation_result.value);
                        return iris::create_statement(
                            {
                                iris::create_constant_expression(
                                    type,
                                    std::to_string(value)
                                )
                            }
                        );
                    }
                }
                case CXEval_Float:
                {
                    double const value = clang_EvalResult_getAsDouble(evaluation_result.value);
                    return iris::create_statement(
                        {
                            iris::create_constant_expression(
                                type,
                                std::to_string(value)
                            )
                        }
                    );
                    break;
                }
                case CXEval_StrLiteral:
                {
                    char const* const value = clang_EvalResult_getAsStr(evaluation_result.value);
                    return iris::create_statement(
                        {
                            iris::create_constant_expression(
                                type,
                                value
                            )
                        }
                    );
                    break;
                }
                default:
                {
                    break;
                }
                }
            }
        }

        return std::nullopt;
    }

    void set_global_variable_default_values(
        iris::Module const& core_module,
        iris::Module_declarations& declarations,
        iris::Declaration_database const& declaration_database
    )
    {
        for (iris::Global_variable_declaration& global_variable_declaration : declarations.global_variable_declarations)
        {
            if (global_variable_declaration.initial_value == iris::Statement{})
            {
                if (!global_variable_declaration.type.has_value())
                    throw std::runtime_error{std::format("Cannot deduce type of global variable '{}'", global_variable_declaration.name)};

                iris::Statement default_value = create_default_value(*global_variable_declaration.type, core_module, declaration_database);
                global_variable_declaration.initial_value = std::move(default_value);
            }
        }
    }

    std::optional<iris::Global_variable_declaration> create_global_variable_declaration(C_declarations const& declarations, CXCursor const cursor, bool const is_macro)
    {
        String const cursor_spelling = { clang_getCursorSpelling(cursor) };
        std::string_view const variable_name = cursor_spelling.string_view();

        CXType const variable_type = clang_getCursorType(cursor);
        bool const is_const = clang_isConstQualifiedType(variable_type);

        std::optional<iris::Type_reference> type_reference = create_type_reference(declarations, cursor, variable_type);
        if (!type_reference.has_value())
            return std::nullopt;

        set_special_slices(parse_iris_meta_comment(cursor), "type", type_reference.value());

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        std::optional<iris::Statement> initial_value = get_global_variable_initial_value(cursor, type_reference.value());

        // A string literal is null-terminated, and so is a macro that expands to one.
        if (initial_value.has_value() && iris::is_optional_represented_as_pointer(type_reference.value()) && iris::is_c_string(iris::get_optional_value_type(type_reference.value()).value()))
        {
            if (initial_value->expressions.size() == 1 && std::holds_alternative<iris::Constant_expression>(initial_value->expressions[0].data))
            {
                std::get<iris::Constant_expression>(initial_value->expressions[0].data).type = iris::create_c_string_type_reference();
                if (is_macro)
                    type_reference = iris::create_c_string_type_reference();
            }
        }

        auto const calculate_global_type = [&]() -> iris::Global_variable_type 
        {
            if (is_macro)
                return iris::Global_variable_type::Macro;

            CX_StorageClass const storage_class = clang_Cursor_getStorageClass(cursor);
            if (storage_class == CX_SC_Static)
                return iris::Global_variable_type::Macro;
            else if (is_const)
                return iris::Global_variable_type::Constant;
            else
                return iris::Global_variable_type::Mutable;
        };

        iris::Global_variable_type const global_type = calculate_global_type();

        return iris::Global_variable_declaration
        {
            .name = std::pmr::string{variable_name},
            .unique_name = std::pmr::string{variable_name},
            .type = std::move(*type_reference),
            .initial_value = initial_value.has_value() ? std::move(*initial_value) : iris::Statement{},
            .global_type = global_type,
            .comment = std::nullopt,
            .source_location = cursor_location.source_location,
        };
    }

    bool is_unnamed_type(CXType const type)
    {
        if (type.kind == CXType_Elaborated)
        {
            CXType const named_type = clang_Type_getNamedType(type);
            CXCursor const declaration_cursor = clang_getTypeDeclaration(named_type);
            
            return clang_Cursor_isAnonymous(declaration_cursor);
        }

        CXCursor const cursor = clang_getTypeDeclaration(type);
        return clang_Cursor_isAnonymous(cursor);
    }

    bool is_unnamed_type(CXCursor const cursor)
    {
        return is_unnamed_type(clang_getCursorType(cursor));
    }

    bool is_unnamed_or_anonymous_type(CXCursor const cursor)
    {
        return clang_Cursor_isAnonymousRecordDecl(cursor) || is_unnamed_type(cursor);
    }

    std::pmr::string create_declaration_name(C_declarations const& declarations, CXCursor const cursor)
    {
        bool const is_anonymous = clang_Cursor_isAnonymousRecordDecl(cursor);
        if (is_anonymous || is_unnamed_type(cursor))
        {
            std::pmr::string module_name_prefix = declarations.module_name;
            std::replace(module_name_prefix.begin(), module_name_prefix.end(), '.', '_');

            std::uint32_t const anonymous_id = declarations.unnamed_count;

            return std::pmr::string{ std::format("_{}_Anonymous_{}", module_name_prefix, anonymous_id) };
        }

        String const cursor_spelling = { clang_getCursorSpelling(cursor) };
        std::string_view const declaration_name = cursor_spelling.string_view();
        return std::pmr::string{ declaration_name };
    }

    std::optional<std::pmr::string> find_named_field_with_type(CXCursor const cursor, CXType const anonymous_type)
    {
        struct Client_data
        {
            CXType type_to_find;
            bool found = false;
            std::pmr::string found_field_name;
        };

        Client_data client_data
        {
            .type_to_find = anonymous_type,
        };

        auto const visitor = [](CXCursor const current_cursor, CXCursor const parent, CXClientData const client_data) -> CXChildVisitResult
        {
            Client_data* const data = reinterpret_cast<Client_data*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);
            if (cursor_kind == CXCursor_FieldDecl)
            {
                CXType const cursor_type = clang_getCursorType(current_cursor);
                if (cursor_type.kind == CXType_Elaborated)
                {
                    CXType const named_type = clang_Type_getNamedType(cursor_type);

                    if (clang_equalTypes(named_type, data->type_to_find) != 0)
                    {
                        String const field_spelling = clang_getCursorSpelling(current_cursor);
                        std::string_view const field_name = field_spelling.string_view();

                        data->found = true;
                        data->found_field_name = std::pmr::string{ field_name };
                        return CXChildVisit_Break;
                    }
                }
            }

            return CXChildVisit_Continue;
        };

        clang_visitChildren(
            cursor,
            visitor,
            &client_data
        );

        if (client_data.found)
            return std::move(client_data.found_field_name);
        else
            return std::nullopt;
    }

    std::pmr::string create_member_name_that_has_unnamed_type(CXCursor current_cursor, CXCursor parent, std::span<std::pmr::string const> const member_names)
    {
        /*CXType const unnamed_type = clang_getCursorType(current_cursor);
        std::optional<std::pmr::string> named_field = find_named_field_with_type(parent, unnamed_type);
        if (named_field.has_value())
            return *named_field;*/

        std::size_t anonymous_member_count = std::count_if(member_names.begin(), member_names.end(), [](std::string_view const member_name) -> bool { return member_name.starts_with("anonymous_"); });
        return std::pmr::string{ std::format("anonymous_{}", anonymous_member_count) };
    }

    // Reads the Iris signature carried in a lambda's `data=` metadata, for example
    // `(a: Int32, box: my_library.shapes.Box) -> (result: Int32)`. The C struct underneath it is only
    // the ABI: it cannot say whether an `int32_t` was written as `Int32` or `C_int`, so the signature is
    // read from the metadata rather than reconstructed from the fields.
    //
    // The Iris parser reads it as part of a small module, which imports every module that a type names.
    static std::optional<iris::Module> parse_iris_meta_declaration(
        std::string_view const module_name,
        std::string_view const declaration_start,
        std::string_view const signature,
        std::string_view const declaration_end
    )
    {
        auto const is_name_character = [](char const character) -> bool
        {
            return std::isalnum(static_cast<unsigned char>(character)) || character == '_' || character == '.';
        };

        std::pmr::vector<std::string_view> imported_modules;
        std::string text;

        std::size_t index = 0;
        while (index < signature.size())
        {
            std::size_t const begin = index;
            while (index < signature.size() && is_name_character(signature[index]))
                index += 1;

            std::string_view const name = signature.substr(begin, index - begin);
            std::size_t const separator = name.rfind('.');
            if (separator != std::string_view::npos)
            {
                std::string_view const imported_module = name.substr(0, separator);
                auto location = std::find(imported_modules.begin(), imported_modules.end(), imported_module);
                if (location == imported_modules.end())
                    location = imported_modules.insert(imported_modules.end(), imported_module);

                text += std::format("imported_module_{}.{}", std::distance(imported_modules.begin(), location), name.substr(separator + 1));
            }
            else
            {
                text += name;
            }

            if (index < signature.size())
            {
                text += signature[index];
                index += 1;
            }
        }

        std::string source = std::format("module {};\n", module_name);
        for (std::size_t module_index = 0; module_index < imported_modules.size(); ++module_index)
            source += std::format("import {} as imported_module_{};\n", imported_modules[module_index], module_index);
        source += std::format("export {}{}{}\n", declaration_start, text, declaration_end);

        return iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
    }

    static std::optional<iris::Lambda_declaration> parse_lambda_signature(
        std::string_view const module_name,
        std::string_view const lambda_name,
        std::string_view const signature
    )
    {
        std::optional<iris::Module> core_module = parse_iris_meta_declaration(module_name, std::format("lambda {}", lambda_name), signature, ";");
        if (!core_module.has_value() || core_module->export_declarations.lambda_declarations.size() != 1)
            return std::nullopt;

        return std::move(core_module->export_declarations.lambda_declarations[0]);
    }

    static std::optional<iris::Lambda_declaration> create_lambda_declaration(
        CXCursor const cursor,
        Iris_meta_comment const& metadata
    )
    {
        if (!metadata.data.has_value())
            return std::nullopt;

        std::optional<iris::Lambda_declaration> signature = parse_lambda_signature(metadata.module_name, metadata.declaration_name, metadata.data.value());
        if (!signature.has_value())
            return std::nullopt;

        Header_source_location const cursor_location = get_cursor_source_location(cursor);

        return iris::Lambda_declaration
        {
            .name = metadata.declaration_name,
            .unique_name = metadata.declaration_name,
            .input_parameter_types = std::move(signature->input_parameter_types),
            .output_parameter_types = std::move(signature->output_parameter_types),
            .input_parameter_names = std::move(signature->input_parameter_names),
            .output_parameter_names = std::move(signature->output_parameter_names),
            .comment = std::nullopt,
            .source_location = cursor_location.source_location,
        };
    }

    static std::vector<CXCursor> get_child_cursors(CXCursor const cursor, CXCursorKind const kind)
    {
        struct Client_data
        {
            CXCursorKind kind;
            std::vector<CXCursor> cursors;
        };

        Client_data client_data{ .kind = kind, .cursors = {} };
        auto const visitor = [](CXCursor const child, CXCursor, CXClientData const data) -> CXChildVisitResult
        {
            Client_data& output = *static_cast<Client_data*>(data);
            if (clang_getCursorKind(child) == output.kind)
                output.cursors.push_back(child);
            return CXChildVisit_Continue;
        };
        clang_visitChildren(cursor, visitor, &client_data);

        return std::move(client_data.cursors);
    }

    bool is_fixed_width_integer_typedef_name(std::string_view name);
    iris::Integer_type create_integer_type_from_fixed_width_integer_typedef_name(std::string_view name);

    static bool is_number_or_bool(iris::Type_reference const& type)
    {
        if (std::holds_alternative<iris::Integer_type>(type.data))
            return true;

        if (!std::holds_alternative<iris::Fundamental_type>(type.data))
            return false;

        iris::Fundamental_type const fundamental_type = std::get<iris::Fundamental_type>(type.data);
        return
            fundamental_type == iris::Fundamental_type::Bool ||
            fundamental_type == iris::Fundamental_type::Float16 ||
            fundamental_type == iris::Fundamental_type::Float32 ||
            fundamental_type == iris::Fundamental_type::Float64;
    }

    // Reads the declaration in the `data=` metadata of a tagged union, for example
    // `Shape_tag { none; circle: Float32; }`. The C struct has to be the one that Iris wrote for it. If it is not,
    // somebody edited the header, and the program would read the wrong bytes.
    static iris::Tagged_union_declaration create_tagged_union_declaration(
        C_declarations const& declarations,
        CXCursor const cursor,
        Iris_meta_comment const& metadata
    )
    {
        Header_source_location const cursor_location = get_cursor_source_location(cursor);

        auto const throw_error = [&](std::string_view const difference) -> void
        {
            String const c_name = { clang_getCursorSpelling(cursor) };
            throw std::runtime_error{ std::format(
                "{}:{}: The struct '{}' does not match the tagged union '{}.{}' in its IRIS_META comment: {}. Export the header again instead of editing it.",
                cursor_location.source_location.file_path.has_value() ? cursor_location.source_location.file_path->generic_string() : std::string{"<unknown>"},
                cursor_location.source_location.range.start.line,
                c_name.string_view(),
                metadata.module_name,
                metadata.declaration_name,
                difference
            ) };
        };

        std::optional<iris::Module> parsed_module =
            metadata.data.has_value() ?
            parse_iris_meta_declaration(metadata.module_name, std::format("tagged_union {}: ", metadata.declaration_name), metadata.data.value(), "") :
            std::nullopt;
        if (!parsed_module.has_value() || parsed_module->export_declarations.tagged_union_declarations.size() != 1)
            throw_error("the comment is not valid");

        iris::Tagged_union_declaration output = std::move(parsed_module->export_declarations.tagged_union_declarations[0]);

        std::vector<CXCursor> const fields = get_child_cursors(cursor, CXCursor_FieldDecl);
        auto const has_name = [](CXCursor const field, std::string_view const name) -> bool
        {
            String const field_name = { clang_getCursorSpelling(field) };
            return field_name.string_view() == name;
        };
        if (fields.size() != 2 || !has_name(fields[0], "tag") || !has_name(fields[1], "value"))
            throw_error("it needs the members 'tag' and 'value'");

        // The tag:
        CXCursor const tag_cursor = clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(fields[0])));
        if (clang_getCursorKind(tag_cursor) != CXCursor_EnumDecl)
            throw_error("'tag' is not an enum");

        // The values of an enum that Iris exported start with the name of the enum.
        std::optional<Iris_meta_comment> const tag_metadata = parse_iris_meta_comment(tag_cursor);
        if (tag_metadata.has_value())
        {
            String const tag_name = { clang_getCursorSpelling(tag_cursor) };
            std::string const prefix = std::format("{}_", tag_name.string_view());

            std::vector<CXCursor> const values = get_child_cursors(tag_cursor, CXCursor_EnumConstantDecl);
            if (values.size() != output.member_names.size())
                throw_error(std::format("the enum '{}' has {} values instead of {}", tag_name.string_view(), values.size(), output.member_names.size()));

            // A tag that Iris generated has the members in the same order, and counts from zero.
            bool is_generated =
                output.tag_type == iris::create_custom_type_reference(metadata.module_name, std::format("{}_tag", std::string_view{metadata.declaration_name})) &&
                tag_metadata->module_name == metadata.module_name;

            for (std::size_t index = 0; index < values.size(); ++index)
            {
                String const value_name = { clang_getCursorSpelling(values[index]) };
                std::string_view name = value_name.string_view();
                if (name.starts_with(prefix))
                    name.remove_prefix(prefix.size());

                std::optional<std::size_t> const member_index = iris::find_member_index(output, name);
                if (!member_index.has_value())
                    throw_error(std::format("the comment has no member for the value '{}'", value_name.string_view()));

                is_generated = is_generated && member_index.value() == index && clang_getEnumConstantDeclValue(values[index]) == static_cast<long long>(index);
            }

            output.is_tag_generated = is_generated;
        }

        // The members that carry data:
        CXCursor const value_cursor = clang_getTypeDeclaration(clang_getCanonicalType(clang_getCursorType(fields[1])));
        if (clang_getCursorKind(value_cursor) != CXCursor_UnionDecl)
            throw_error("'value' is not a union");

        std::vector<CXCursor> const value_fields = get_child_cursors(value_cursor, CXCursor_FieldDecl);
        std::pmr::vector<iris::Source_position> member_source_positions(output.member_names.size(), get_source_position(cursor_location));

        std::size_t field_index = 0;
        for (std::size_t member_index = 0; member_index < output.member_names.size(); ++member_index)
        {
            if (!output.member_types[member_index].has_value())
                continue;

            std::string_view const member_name = output.member_names[member_index];
            if (field_index >= value_fields.size() || !has_name(value_fields[field_index], member_name))
                throw_error(std::format("member {} of 'value' is not '{}'", field_index + 1, member_name));

            // Only types that C has too are compared. The others may lose something in C.
            iris::Type_reference const& member_type = output.member_types[member_index].value();
            std::optional<iris::Type_reference> c_type = create_type_reference(declarations, value_fields[field_index], clang_getCursorType(value_fields[field_index]));
            if (c_type.has_value() && std::holds_alternative<iris::Custom_type_reference>(c_type->data) && is_fixed_width_integer_typedef_name(std::get<iris::Custom_type_reference>(c_type->data).name))
                c_type->data = create_integer_type_from_fixed_width_integer_typedef_name(std::get<iris::Custom_type_reference>(c_type->data).name);
            if (c_type.has_value() && is_number_or_bool(member_type) && is_number_or_bool(c_type.value()) && c_type.value() != member_type)
                throw_error(std::format("the type of '{}' is not the same", member_name));

            member_source_positions[member_index] = get_source_position(get_cursor_source_location(value_fields[field_index]));
            field_index += 1;
        }

        if (field_index != value_fields.size())
            throw_error(std::format("'value' has {} members instead of {}", value_fields.size(), field_index));

        output.name = metadata.declaration_name;
        output.unique_name = metadata.declaration_name;
        output.source_location = cursor_location.source_location;
        output.member_source_positions = std::move(member_source_positions);
        return output;
    }

    iris::Union_declaration create_union_declaration(C_declarations& declarations, CXCursor const cursor);

    void unwrap_optional_pointer_members(
        std::span<std::pmr::string const> const member_names,
        std::span<iris::Type_reference> const member_types,
        std::span<std::pmr::string const> const raw_pointer_members
    );

    // Upstream clang only accepts counted_by and sized_by on struct members, and libclang has no
    // cursor or type kind for them, so they are read from the type spelling, for example
    // 'int * __counted_by(count)'. Returns the name of the member that holds the count.
    std::optional<std::pmr::string> get_counted_by_member_name(CXType const type)
    {
        String const spelling = { clang_getTypeSpelling(type) };
        std::string_view const type_spelling = spelling.string_view();

        auto const get_argument = [&](std::string_view const attribute) -> std::optional<std::string_view>
        {
            std::size_t const start = type_spelling.find(attribute);
            if (start == std::string_view::npos)
                return std::nullopt;

            std::size_t const argument_start = start + attribute.size();
            std::size_t const argument_end = type_spelling.find(')', argument_start);
            if (argument_end == std::string_view::npos)
                return std::nullopt;

            std::string_view argument = type_spelling.substr(argument_start, argument_end - argument_start);
            while (!argument.empty() && argument.front() == ' ')
                argument.remove_prefix(1);
            while (!argument.empty() && argument.back() == ' ')
                argument.remove_suffix(1);

            // Only a plain member name: an expression such as 'count * 2' is not a count Iris can check.
            bool const is_identifier = !argument.empty() && std::all_of(argument.begin(), argument.end(), [](char const character) { return std::isalnum(static_cast<unsigned char>(character)) || character == '_'; });
            if (!is_identifier)
                return std::nullopt;

            return argument;
        };

        if (std::optional<std::string_view> const count = get_argument("__counted_by("); count.has_value())
            return std::pmr::string{ count.value() };

        // sized_by counts bytes, which only matches the element count of a pointer to bytes.
        if (std::optional<std::string_view> const size = get_argument("__sized_by("); size.has_value())
        {
            CXType const pointee_type = clang_getPointeeType(clang_getCanonicalType(type));
            if (clang_Type_getSizeOf(pointee_type) == 1)
                return std::pmr::string{ size.value() };
        }

        return std::nullopt;
    }

    iris::Struct_declaration create_struct_declaration(C_declarations& declarations, CXCursor const cursor)
    {
        struct Client_data
        {
            C_declarations* declarations;
            iris::Struct_declaration* struct_declaration;
            std::pmr::vector<std::pair<std::size_t, std::pmr::string>> counted_members;
            std::pmr::vector<std::pmr::string> integer_members;
        };

        std::pmr::string struct_name = create_declaration_name(declarations, cursor);

        String const cursor_spelling = { clang_getCursorSpelling(cursor) };
        std::string_view const original_c_name = cursor_spelling.string_view();

        std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(cursor);
        if (metadata.has_value())
        {
            struct_name = metadata->declaration_name;

            declarations.metadata_by_c_name[std::pmr::string{original_c_name}] = Imported_declaration_metadata
            {
                .module_name = std::pmr::string{metadata->module_name},
                .declaration_name = std::pmr::string{metadata->declaration_name},
                .kind = std::pmr::string{metadata->kind}
            };
        }

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Client_data* const data = reinterpret_cast<Client_data*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_FieldDecl)
            {
                String const member_spelling = clang_getCursorSpelling(current_cursor);
                std::string_view const member_name = member_spelling.string_view();

                CXType const member_type = clang_getCursorType(current_cursor);

                if (is_unnamed_type(member_type))
                {
                    data->struct_declaration->member_names.push_back(std::pmr::string{ member_name });
                }
                else if (clang_Cursor_isBitField(current_cursor))
                {
                    std::optional<iris::Type_reference> member_type_reference = create_type_reference(*data->declarations, current_cursor, member_type);

                    std::uint32_t const bit_field_width = static_cast<std::uint32_t>(clang_getFieldDeclBitWidth(current_cursor));

                    data->struct_declaration->member_names.push_back(std::pmr::string{ member_name });
                    data->struct_declaration->member_types.push_back(std::move(member_type_reference.value()));
                    data->struct_declaration->member_bit_fields.push_back(bit_field_width);
                }
                else
                {
                    std::optional<iris::Type_reference> const member_type_reference = create_type_reference(*data->declarations, current_cursor, member_type);

                    if (!member_type_reference.has_value())
                    {
                        throw std::runtime_error{ "Member type of struct cannot be void!" };
                    }

                    // Integer kinds from Char_U to Int128, through typedefs such as size_t.
                    CXTypeKind const canonical_kind = clang_getCanonicalType(member_type).kind;
                    if (canonical_kind >= CXType_Char_U && canonical_kind <= CXType_Int128)
                        data->integer_members.push_back(std::pmr::string{ member_name });

                    if (std::optional<std::pmr::string> counted_by = get_counted_by_member_name(member_type); counted_by.has_value())
                        data->counted_members.push_back({ data->struct_declaration->member_names.size(), std::move(counted_by.value()) });

                    data->struct_declaration->member_names.push_back(std::pmr::string{ member_name });
                    data->struct_declaration->member_types.push_back(std::move(*member_type_reference));
                    data->struct_declaration->member_bit_fields.push_back(std::nullopt);
                }

                {
                    Header_source_location const cursor_location = get_cursor_source_location(
                        current_cursor
                    );

                    data->struct_declaration->member_source_positions->push_back(
                        get_source_position(cursor_location)
                    );
                }
            }
            else if (cursor_kind == CXCursor_StructDecl && is_unnamed_or_anonymous_type(current_cursor))
            {
                data->declarations->unnamed_count += 1;
                iris::Struct_declaration nested_struct_declaration = create_struct_declaration(*data->declarations, current_cursor);

                if (clang_Cursor_isAnonymousRecordDecl(current_cursor))
                {
                    std::pmr::string member_name = create_member_name_that_has_unnamed_type(current_cursor, parent, data->struct_declaration->member_names);
                    data->struct_declaration->member_names.push_back(std::move(member_name));

                    Header_source_location const nested_cursor_location = get_cursor_source_location(current_cursor);
                    data->struct_declaration->member_source_positions->push_back(get_source_position(nested_cursor_location));
                }

                iris::Custom_type_reference reference
                {
                    .module_reference = {
                        .name = data->declarations->module_name
                    },
                    .name = nested_struct_declaration.name
                };
                data->struct_declaration->member_types.push_back({ .data = std::move(reference) });
                data->struct_declaration->member_bit_fields.push_back(std::nullopt);

                data->declarations->struct_declarations.push_back(std::move(nested_struct_declaration));
            }
            else if (cursor_kind == CXCursor_UnionDecl && is_unnamed_or_anonymous_type(current_cursor))
            {
                data->declarations->unnamed_count += 1;
                iris::Union_declaration nested_union_declaration = create_union_declaration(*data->declarations, current_cursor);

                if (clang_Cursor_isAnonymousRecordDecl(current_cursor))
                {
                    std::pmr::string member_name = create_member_name_that_has_unnamed_type(current_cursor, parent, data->struct_declaration->member_names);
                    data->struct_declaration->member_names.push_back(std::move(member_name));

                    Header_source_location const nested_cursor_location = get_cursor_source_location(current_cursor);
                    data->struct_declaration->member_source_positions->push_back(get_source_position(nested_cursor_location));
                }

                iris::Custom_type_reference reference
                {
                    .module_reference = {
                        .name = data->declarations->module_name
                    },
                    .name = nested_union_declaration.name
                };
                data->struct_declaration->member_types.push_back({ .data = std::move(reference) });
                data->struct_declaration->member_bit_fields.push_back(std::nullopt);
    
                data->declarations->union_declarations.push_back(std::move(nested_union_declaration));
            }

            return CXChildVisit_Continue;
        };

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        iris::Struct_declaration struct_declaration
        {
            .name = struct_name,
            .unique_name = struct_name,
            .member_types = {},
            .member_names = {},
            .member_bit_fields = {},
            .member_default_values = {},
            .is_packed = false,
            .is_literal = false,
            .source_location = cursor_location.source_location,
            .member_source_positions = std::pmr::vector<iris::Source_position>{}
        };

        Client_data client_data
        {
            .declarations = &declarations,
            .struct_declaration = &struct_declaration,
            .counted_members = {},
            .integer_members = {}
        };

        clang_visitChildren(
            cursor,
            visitor,
            &client_data
        );

        assert(struct_declaration.member_names.size() == struct_declaration.member_types.size());
        assert(struct_declaration.member_names.size() == struct_declaration.member_bit_fields.size());

        // Keep a count only if it names an integer member of the same struct.
        for (auto& [member_index, count_member_name] : client_data.counted_members)
        {
            bool const is_integer_member = std::find(client_data.integer_members.begin(), client_data.integer_members.end(), count_member_name) != client_data.integer_members.end();
            if (!is_integer_member)
                continue;

            if (struct_declaration.member_counted_by.empty())
                struct_declaration.member_counted_by.resize(struct_declaration.member_names.size());

            struct_declaration.member_counted_by[member_index] = std::move(count_member_name);
        }

        {
            // Our own exporter names the members that are a plain *T in Iris. A counted member keeps
            // its bare pointer too: counted_by already says how many elements it points at, and
            // indexing it is checked against that count.
            std::pmr::vector<std::pmr::string> raw_pointer_members;

            if (metadata.has_value())
                raw_pointer_members.assign(metadata->raw_pointer_members.begin(), metadata->raw_pointer_members.end());
            set_special_slices(metadata, struct_declaration.member_names, struct_declaration.member_types);

            for (std::size_t member_index = 0; member_index < struct_declaration.member_counted_by.size(); ++member_index)
            {
                if (struct_declaration.member_counted_by[member_index].has_value())
                    raw_pointer_members.push_back(struct_declaration.member_names[member_index]);
            }

            unwrap_optional_pointer_members(
                struct_declaration.member_names,
                struct_declaration.member_types,
                raw_pointer_members
            );
        }

        return struct_declaration;
    }

    // Pointers are imported as Optional::<*T>, because C doesn't say whether one may be null. The
    // members named here keep their bare pointer.
    void unwrap_optional_pointer_members(
        std::span<std::pmr::string const> const member_names,
        std::span<iris::Type_reference> const member_types,
        std::span<std::pmr::string const> const raw_pointer_members
    )
    {
        for (std::size_t member_index = 0; member_index < member_types.size() && member_index < member_names.size(); ++member_index)
        {
            if (!iris::is_optional_represented_as_pointer(member_types[member_index]))
                continue;

            if (std::find(raw_pointer_members.begin(), raw_pointer_members.end(), member_names[member_index]) == raw_pointer_members.end())
                continue;

            iris::Type_reference value_type = iris::get_optional_value_type(member_types[member_index]).value();
            member_types[member_index] = std::move(value_type);
        }
    }

    iris::Union_declaration create_union_declaration(C_declarations& declarations, CXCursor const cursor)
    {
        struct Client_data
        {
            C_declarations* declarations;
            iris::Union_declaration* union_declaration;
        };
        
        std::pmr::string union_name = create_declaration_name(declarations, cursor);

        std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(cursor);
        if (metadata.has_value())
        {
            declarations.metadata_by_c_name[union_name] = Imported_declaration_metadata
            {
                .module_name = metadata->module_name,
                .declaration_name = metadata->declaration_name,
                .kind = metadata->kind
            };

            union_name = metadata->declaration_name;
        }

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Client_data* const data = reinterpret_cast<Client_data*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_FieldDecl)
            {
                String const member_spelling = clang_getCursorSpelling(current_cursor);
                std::string_view const member_name = member_spelling.string_view();

                CXType const member_type = clang_getCursorType(current_cursor);

                if (is_unnamed_type(member_type))
                {
                    data->union_declaration->member_names.push_back(std::pmr::string{ member_name });
                }
                else
                {
                    std::optional<iris::Type_reference> const member_type_reference = create_type_reference(*data->declarations, current_cursor, member_type);

                    if (!member_type_reference.has_value())
                    {
                        throw std::runtime_error{ "Member type of union cannot be void!" };
                    }

                    data->union_declaration->member_names.push_back(std::pmr::string{ member_name });
                    data->union_declaration->member_types.push_back(std::move(*member_type_reference));
                }

                {
                    Header_source_location const cursor_location = get_cursor_source_location(
                        current_cursor
                    );

                    data->union_declaration->member_source_positions->push_back(
                        get_source_position(cursor_location)
                    );
                }
            }
            else if (cursor_kind == CXCursor_StructDecl && is_unnamed_or_anonymous_type(current_cursor))
            {
                data->declarations->unnamed_count += 1;
                iris::Struct_declaration nested_struct_declaration = create_struct_declaration(*data->declarations, current_cursor);

                if (clang_Cursor_isAnonymousRecordDecl(current_cursor))
                {
                    std::pmr::string member_name = create_member_name_that_has_unnamed_type(current_cursor, parent, data->union_declaration->member_names);
                    data->union_declaration->member_names.push_back(std::move(member_name));

                    // This member name is pushed here instead of in the FieldDecl branch, so its
                    // source position has to be pushed here too: otherwise
                    // member_source_positions ends up shorter than member_names.
                    Header_source_location const nested_cursor_location = get_cursor_source_location(current_cursor);
                    data->union_declaration->member_source_positions->push_back(get_source_position(nested_cursor_location));
                }

                iris::Custom_type_reference reference
                {
                    .module_reference = {
                        .name = data->declarations->module_name
                    },
                    .name = nested_struct_declaration.name
                };
                data->union_declaration->member_types.push_back({ .data = std::move(reference) });

                data->declarations->struct_declarations.push_back(std::move(nested_struct_declaration));
            }
            else if (cursor_kind == CXCursor_UnionDecl && is_unnamed_or_anonymous_type(current_cursor))
            {
                data->declarations->unnamed_count += 1;
                iris::Union_declaration nested_union_declaration = create_union_declaration(*data->declarations, current_cursor);

                if (clang_Cursor_isAnonymousRecordDecl(current_cursor))
                {
                    std::pmr::string member_name = create_member_name_that_has_unnamed_type(current_cursor, parent, data->union_declaration->member_names);
                    data->union_declaration->member_names.push_back(std::move(member_name));

                    Header_source_location const nested_cursor_location = get_cursor_source_location(current_cursor);
                    data->union_declaration->member_source_positions->push_back(get_source_position(nested_cursor_location));
                }
                
                iris::Custom_type_reference reference
                {
                    .module_reference = {
                        .name = data->declarations->module_name
                    },
                    .name = nested_union_declaration.name
                };
                data->union_declaration->member_types.push_back({ .data = std::move(reference) });

                data->declarations->union_declarations.push_back(std::move(nested_union_declaration));
            }

            return CXChildVisit_Continue;
        };

        Header_source_location const cursor_location = get_cursor_source_location(
            cursor
        );

        iris::Union_declaration union_declaration
        {
            .name = union_name,
            .unique_name = union_name,
            .member_types = {},
            .member_names = {},
            .source_location = cursor_location.source_location,
            .member_source_positions = std::pmr::vector<iris::Source_position>{}
        };

        Client_data client_data
        {
            .declarations = &declarations,
            .union_declaration = &union_declaration
        };

        clang_visitChildren(
            cursor,
            visitor,
            &client_data
        );

        assert(union_declaration.member_names.size() == union_declaration.member_types.size());

        if (metadata.has_value())
            unwrap_optional_pointer_members(union_declaration.member_names, union_declaration.member_types, metadata->raw_pointer_members);
        set_special_slices(metadata, union_declaration.member_names, union_declaration.member_types);

        return union_declaration;
    }

    bool is_fixed_width_integer_typedef_name(std::string_view const name)
    {
        return
            name == "int8_t" ||
            name == "int16_t" ||
            name == "int32_t" ||
            name == "int64_t" ||
            name == "uint8_t" ||
            name == "uint16_t" ||
            name == "uint32_t" ||
            name == "uint64_t";
    }

    bool is_fixed_width_integer_typedef_reference(iris::Custom_type_reference const& reference, std::span<std::string_view const> const integer_alias_names)
    {
        auto const location = std::find(
            integer_alias_names.begin(),
            integer_alias_names.end(),
            reference.name
        );

        return location != integer_alias_names.end();
    }

    iris::Integer_type create_integer_type_from_fixed_width_integer_typedef_name(std::string_view const name)
    {
        if (name == "int8_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 8,
                .is_signed = true
            };
        }
        else if (name == "int16_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 16,
                .is_signed = true
            };
        }
        else if (name == "int32_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = true
            };
        }
        else if (name == "int64_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 64,
                .is_signed = true
            };
        }
        else if (name == "uint8_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 8,
                .is_signed = false
            };
        }
        else if (name == "uint16_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 16,
                .is_signed = false
            };
        }
        else if (name == "uint32_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = false
            };
        }
        else if (name == "uint64_t")
        {
            return iris::Integer_type
            {
                .number_of_bits = 64,
                .is_signed = false
            };
        }

        std::string const message = std::format("Unrecognized fixed width integer typedef name '{}'", name);
        throw std::runtime_error{ message };
    }

    void convert_typedef_to_integer_type_if_necessary(
        iris::Type_reference& type,
        std::span<iris::Alias_type_declaration const> const alias_type_declarations,
        std::span<std::string_view const> const integer_alias_names,
        std::span<std::size_t const> const integer_alias_indices
    )
    {
        if (std::holds_alternative<iris::Custom_type_reference>(type.data))
        {
            iris::Custom_type_reference const& reference = std::get<iris::Custom_type_reference>(type.data);

            if (is_fixed_width_integer_typedef_reference(reference, integer_alias_names))
            {
                auto const name_location = std::find(integer_alias_names.begin(), integer_alias_names.end(), reference.name);
                auto const name_index = std::distance(integer_alias_names.begin(), name_location);
                std::size_t integer_alias_index = integer_alias_indices[name_index];
                iris::Alias_type_declaration const& integer_alias_declaration = alias_type_declarations[integer_alias_index];

                type.data = create_integer_type_from_fixed_width_integer_typedef_name(integer_alias_declaration.name);
            }
        }
        else if (std::holds_alternative<iris::Array_slice_type>(type.data))
        {
            iris::Array_slice_type& data = std::get<iris::Array_slice_type>(type.data);

            for (iris::Type_reference& reference : data.element_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type.data))
        {
            iris::Constant_array_type& data = std::get<iris::Constant_array_type>(type.data);

            for (iris::Type_reference& reference : data.value_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type.data))
        {
            iris::Function_pointer_type& data = std::get<iris::Function_pointer_type>(type.data);

            for (iris::Type_reference& reference : data.type.input_parameter_types)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }

            for (iris::Type_reference& reference : data.type.output_parameter_types)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Pointer_type>(type.data))
        {
            iris::Pointer_type& data = std::get<iris::Pointer_type>(type.data);

            for (iris::Type_reference& reference : data.element_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Simd_type>(type.data))
        {
            iris::Simd_type& data = std::get<iris::Simd_type>(type.data);

            for (iris::Type_reference& reference : data.element_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type.data))
        {
            iris::Fixed_capacity_array_type& data = std::get<iris::Fixed_capacity_array_type>(type.data);

            for (iris::Type_reference& reference : data.value_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
        else if (std::holds_alternative<iris::Optional_type>(type.data))
        {
            iris::Optional_type& data = std::get<iris::Optional_type>(type.data);

            for (iris::Type_reference& reference : data.value_type)
            {
                convert_typedef_to_integer_type_if_necessary(
                    reference,
                    alias_type_declarations,
                    integer_alias_names,
                    integer_alias_indices
                );
            }
        }
    }

    C_declarations convert_fixed_width_integers_typedefs_to_integer_types(C_declarations const& input)
    {
        std::pmr::vector<std::size_t> indices;
        indices.reserve(8);

        for (std::size_t index = 0; index < input.alias_type_declarations.size(); ++index)
        {
            iris::Alias_type_declaration const& alias_type_declaration = input.alias_type_declarations[index];

            if (is_fixed_width_integer_typedef_name(alias_type_declaration.name))
            {
                indices.push_back(index);

                if (indices.size() == indices.capacity())
                {
                    break;
                }
            }
        }

        std::pmr::vector<std::string_view> names;
        names.reserve(indices.size());

        for (std::size_t const index : indices)
        {
            names.push_back(input.alias_type_declarations[index].name);
        }

        C_declarations output = input;

        for (std::size_t i = indices.size(); i > 0; --i)
        {
            std::size_t const index = indices[i - 1];
            output.alias_type_declarations.erase(output.alias_type_declarations.begin() + index);
        }

        auto const process_type = [&](iris::Type_reference const& type) -> bool
        {
            iris::Type_reference& mutable_type = const_cast<Type_reference&>(type);
            convert_typedef_to_integer_type_if_necessary(
                mutable_type,
                input.alias_type_declarations,
                names,
                indices
            );
            return false;
        };

        for (iris::Alias_type_declaration& declaration : output.alias_type_declarations)
        {
            iris::visit_type_references(declaration, process_type);
        }

        for (iris::Global_variable_declaration& declaration : output.global_variable_declarations)
        {
            iris::visit_type_references(declaration, process_type);
        }

        for (iris::Struct_declaration& declaration : output.struct_declarations)
        {
            iris::visit_type_references(declaration, process_type);
        }

        for (iris::Union_declaration& declaration : output.union_declarations)
        {
            iris::visit_type_references(declaration, process_type);
        }

        for (iris::Function_declaration& declaration : output.function_declarations)
        {
            iris::visit_type_references(declaration, process_type);
        }

        return output;
    }

    void remove_redundant_forward_declarations(C_declarations& declarations)
    {
        for (std::size_t index = 0; index < declarations.forward_declarations.size(); ++index)
        {
            std::size_t const reverse_index = declarations.forward_declarations.size() - 1 - index;
            iris::Forward_declaration const& forward_declaration = declarations.forward_declarations[reverse_index];

            {
                auto const is_declaration = [&](iris::Struct_declaration const& declaration) -> bool { return declaration.unique_name == forward_declaration.unique_name; };
                auto const iterator = std::find_if(declarations.struct_declarations.begin(), declarations.struct_declarations.end(), is_declaration);
                if (iterator != declarations.struct_declarations.end())
                {
                    declarations.forward_declarations.erase(declarations.forward_declarations.begin() + reverse_index);
                    continue;
                }
            }

            {
                auto const is_declaration = [&](iris::Union_declaration const& declaration) -> bool { return declaration.unique_name == forward_declaration.unique_name; };
                auto const iterator = std::find_if(declarations.union_declarations.begin(), declarations.union_declarations.end(), is_declaration);
                if (iterator != declarations.union_declarations.end())
                {
                    declarations.forward_declarations.erase(declarations.forward_declarations.begin() + reverse_index);
                    continue;
                }
            }
        }
    }

    static void add_expression(
        iris::Statement& statement,
        iris::Expression expression
    )
    {
        statement.expressions.push_back(std::move(expression));
    }

    static void add_default_value_to_statement(
        iris::Statement& statement,
        Type_reference const& value_type,
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database
    )
    {
        if (std::holds_alternative<iris::Builtin_type_reference>(value_type.data))
        {
            iris::Builtin_type_reference const& builtin_type_reference = std::get<iris::Builtin_type_reference>(value_type.data);
            // TODO
        }
        else if (std::holds_alternative<iris::Constant_array_type>(value_type.data))
        {
            iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(value_type.data);

            iris::Statement const element_default_value = create_default_value(constant_array_type.value_type[0], core_module, declaration_database);

            std::pmr::vector<iris::Statement> array_data;
            array_data.resize(constant_array_type.size);
            std::fill(array_data.begin(), array_data.end(), element_default_value);

            add_expression(statement, iris::create_constant_array_expression(std::move(array_data)));
            return;
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(value_type.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(value_type.data);

            std::optional<Declaration> const declaration_optional = iris::find_declaration(declaration_database, core_module.name, custom_type_reference.name);
            if (declaration_optional.has_value())
            {
                iris::Declaration const& declaration = declaration_optional.value();
                if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
                {
                    iris::Alias_type_declaration const* alias_type_declaration = std::get<iris::Alias_type_declaration const*>(declaration.data);
                    if (alias_type_declaration->type.empty())
                        throw std::runtime_error{ std::format("Alias type '{}' is void!", alias_type_declaration->name) };

                    std::optional<Type_reference> const underlying_type_optional = iris::get_underlying_type(declaration_database, alias_type_declaration->type[0]);
                    if (!underlying_type_optional.has_value())
                        throw std::runtime_error{ std::format("Alias type '{}' is void!", alias_type_declaration->name) };

                    Type_reference const& underlying_type = underlying_type_optional.value();

                    add_expression(
                        statement, 
                        iris::Expression
                        {
                            .data = iris::Cast_expression
                            {
                                .source = { .expression_index = statement.expressions.size() + 1 },
                                .destination_type = value_type,
                                .cast_type = iris::Cast_type::Numeric,
                            }
                        }
                    );

                    add_default_value_to_statement(statement, underlying_type, core_module, declaration_database);
                    return;
                }
                else if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
                {
                    iris::Enum_declaration const* enum_declaration = std::get<iris::Enum_declaration const*>(declaration.data);

                    if (enum_declaration->values.empty())
                        throw std::runtime_error{ std::format("Enum '{}' is empty!", enum_declaration->name) };

                    iris::add_enum_value_expressions(statement, enum_declaration->name, enum_declaration->values[0].name);
                    return;
                }
                else if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data) || std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
                {
                    add_expression(statement, iris::create_instantiate_expression(Instantiate_expression_type::Default, {}));
                    return;
                }
                else if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
                {
                    iris::Union_declaration const* union_declaration = std::get<iris::Union_declaration const*>(declaration.data);

                    if (union_declaration->member_types.empty()) {
                        add_expression(statement, iris::create_instantiate_expression(Instantiate_expression_type::Default, {}));
                        return;
                    }

                    iris::Instantiate_member_value_pair member_value
                    {
                        .member_name = union_declaration->member_names[0],
                        .value = {.expression_index = statement.expressions.size() + 1},
                    };
                    add_expression(statement, iris::create_instantiate_expression(Instantiate_expression_type::Default, {std::move(member_value)}));
                    
                    add_default_value_to_statement(statement, union_declaration->member_types[0], core_module, declaration_database);
                    return;
                }
            }
        }
        else if (std::holds_alternative<iris::Fundamental_type>(value_type.data))
        {
            iris::Fundamental_type const& fundamental_type = std::get<iris::Fundamental_type>(value_type.data);

            switch (fundamental_type)
            {
            case iris::Fundamental_type::Bool: {
                add_expression(statement, iris::create_constant_expression(value_type, "false"));
                return;
            }
            case iris::Fundamental_type::Float16:
            case iris::Fundamental_type::Float32:
            case iris::Fundamental_type::Float64:
            case iris::Fundamental_type::C_longdouble: {
                add_expression(statement, iris::create_constant_expression(value_type, "0.0"));
                return;
            }
            case iris::Fundamental_type::String_view:
            case iris::Fundamental_type::C_string: {
                add_expression(statement, iris::create_constant_expression(value_type, ""));
                return;
            }
            case iris::Fundamental_type::Byte:
            case iris::Fundamental_type::C_bool:
            case iris::Fundamental_type::C_char:
            case iris::Fundamental_type::C_schar:
            case iris::Fundamental_type::C_uchar:
            case iris::Fundamental_type::C_short:
            case iris::Fundamental_type::C_ushort:
            case iris::Fundamental_type::C_int:
            case iris::Fundamental_type::C_uint:
            case iris::Fundamental_type::C_long:
            case iris::Fundamental_type::C_ulong:
            case iris::Fundamental_type::C_longlong:
            case iris::Fundamental_type::C_ulonglong: {
                add_expression(statement, iris::create_constant_expression(value_type, "0"));
                return;
            }
            }
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(value_type.data))
        {
            iris::Function_pointer_type const& function_type = std::get<iris::Function_pointer_type>(value_type.data);
            add_expression(statement, iris::create_null_pointer_expression());
            return;
        }
        else if (std::holds_alternative<iris::Integer_type>(value_type.data))
        {
            add_expression(statement, iris::create_constant_expression(value_type, "0"));
            return;
        }
        else if (std::holds_alternative<iris::Pointer_type>(value_type.data))
        {
            iris::Pointer_type const& pointer_type = std::get<iris::Pointer_type>(value_type.data);
            add_expression(statement, iris::create_null_pointer_expression());
            return;
        }
        else if (std::holds_alternative<iris::Array_slice_type>(value_type.data) || std::holds_alternative<iris::Fixed_capacity_array_type>(value_type.data) || std::holds_alternative<iris::Simd_type>(value_type.data))
        {
            add_expression(statement, iris::Expression{ .data = iris::Instantiate_expression{} });
            return;
        }
        else if (std::holds_alternative<iris::Optional_type>(value_type.data))
        {
            // An empty Optional: a null pointer for the pointer representation, `{}` otherwise.
            if (iris::is_optional_represented_as_pointer(value_type))
                add_expression(statement, iris::create_null_pointer_expression());
            else
                add_expression(statement, iris::Expression{ .data = iris::Instantiate_expression{} });
            return;
        }

        throw std::runtime_error{ "create_default_value() did not handle Type_reference type!" };
    }

    iris::Statement create_default_value(
        Type_reference const& value_type,
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database
    )
    {
        iris::Statement statement = {};
        add_default_value_to_statement(statement, value_type, core_module, declaration_database);
        return statement;
    }

    void add_struct_member_default_values(
        iris::Module const& core_module,
        iris::Module_declarations& declarations,
        iris::Declaration_database const& declaration_database
    )
    {
        for (iris::Struct_declaration& struct_declaration : declarations.struct_declarations)
        {
            struct_declaration.member_default_values.reserve(struct_declaration.member_types.size());

            for (std::size_t index = 0; index < struct_declaration.member_types.size(); ++index)
            {
                Type_reference const& member_type = struct_declaration.member_types[index];

                iris::Statement default_value = create_default_value(member_type, core_module, declaration_database);
                struct_declaration.member_default_values.push_back(std::move(default_value));
            }
        }
    }

    static std::pmr::vector<char const*> convert_to_c_string(
        std::span<std::pmr::string const> strings
    )
    {
        std::pmr::vector<char const*> c_strings;
        c_strings.reserve(strings.size());

        for (std::pmr::string const& string : strings)
        {
            c_strings.push_back(string.data());
        }

        return c_strings;
    }

    // When unsaved_contents is set, clang reads it instead of the file at header_path, which then
    // does not need to exist.
    static std::optional<CXTranslationUnit> create_translation_unit(
        CXIndex const index,
        std::filesystem::path const& header_path,
        bool const print_errors,
        Options const& options,
        std::optional<std::string_view> const unsaved_contents = std::nullopt
    )
    {
        std::string const source_filename = header_path.generic_string();

        CXTranslationUnit unit;

        std::pmr::vector<std::pmr::string> arguments_storage;
        arguments_storage.reserve(5 + options.include_directories.size());

        arguments_storage.push_back("-std=c23");
        // Headers that Iris exports say which pointers are never null.
        arguments_storage.push_back("-DIRIS_ENABLE_NULLABILITY");
        // A header may annotate only some of its pointers: the others are imported as Optional.
        arguments_storage.push_back("-Wno-nullability-completeness");

        if (options.target_triple.has_value())
        {
            arguments_storage.push_back("-target");
            arguments_storage.push_back(options.target_triple->data());
        }

        for (std::filesystem::path const& include_directory : options.include_directories)
        {
            std::string argument = std::format("-I{}", include_directory.generic_string());
            arguments_storage.push_back(std::pmr::string{argument});
        }

        std::pmr::vector<char const*> arguments = convert_to_c_string(arguments_storage);

        unsigned const flags =
            CXTranslationUnit_DetailedPreprocessingRecord |
            CXTranslationUnit_KeepGoing |
            CXTranslationUnit_SkipFunctionBodies |
            // Keeps _Nonnull and _Nullable in the types.
            CXTranslationUnit_IncludeAttributedTypes;

        CXUnsavedFile unsaved_file{};
        if (unsaved_contents.has_value())
        {
            unsaved_file.Filename = source_filename.c_str();
            unsaved_file.Contents = unsaved_contents->data();
            unsaved_file.Length = static_cast<unsigned long>(unsaved_contents->size());
        }

        CXErrorCode const error = clang_parseTranslationUnit2(
            index,
            source_filename.c_str(),
            arguments.data(),
            arguments.size(),
            unsaved_contents.has_value() ? &unsaved_file : nullptr,
            unsaved_contents.has_value() ? 1u : 0u,
            flags,
            &unit
        );

        {
            unsigned const number_of_diagnostics = clang_getNumDiagnostics(unit);

            if (print_errors)
            {
                unsigned const diagnostic_options =
                CXDiagnostic_DisplaySourceLocation |
                CXDiagnostic_DisplaySourceRanges |
                CXDiagnostic_DisplayCategoryId |
                CXDiagnostic_DisplayCategoryName;

            for (unsigned index = 0; index < number_of_diagnostics; ++index)
            {
                CXDiagnostic const diagnostic = clang_getDiagnostic(unit, index);
                String const diagnostic_message = String{clang_formatDiagnostic(diagnostic, diagnostic_options)};
                std::cerr << diagnostic_message.string_view() << std::endl;
            }
            }

            if (error != CXError_Success || (!options.allow_errors && number_of_diagnostics > 0))
            {
                constexpr char const* message = "Unable to parse translation unit. Quitting.";
                std::cerr << message << std::endl;
                return std::nullopt;
            }
        }

        CXTargetInfo targetInfo = clang_getTranslationUnitTargetInfo(unit);
        String triple = { clang_TargetInfo_getTriple(targetInfo) };
        auto v = triple.string_view();

        return unit;
    }

    struct Inclusion_visitor_data
    {
        std::pmr::vector<std::filesystem::path>* included_files;
    };

    static std::filesystem::path normalize_included_file_path(
        std::filesystem::path const& path
    )
    {
        std::error_code error_code;
        std::filesystem::path const absolute_path = std::filesystem::absolute(path, error_code);
        if (error_code)
            return path.lexically_normal();

        return absolute_path.lexically_normal();
    }

    static void visit_inclusion(
        CXFile const included_file,
        CXSourceLocation* const,
        unsigned const,
        CXClientData const client_data
    )
    {
        Inclusion_visitor_data const* const data = static_cast<Inclusion_visitor_data const*>(client_data);

        std::optional<String> file_name = clang_File_tryGetRealPathName(included_file);
        if (!file_name.has_value() || file_name->string_view().empty())
            file_name = clang_getFileName(included_file);

        std::string_view const file_name_view = file_name->string_view();
        if (file_name_view.empty())
            return;

        data->included_files->push_back(normalize_included_file_path(std::filesystem::path{file_name_view}));
    }

    static std::pmr::vector<std::filesystem::path> collect_included_files(
        CXTranslationUnit const unit,
        std::filesystem::path const& header_path,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<std::filesystem::path> included_files{output_allocator};

        Inclusion_visitor_data data
        {
            .included_files = &included_files,
        };

        clang_getInclusions(unit, visit_inclusion, &data);

        included_files.push_back(normalize_included_file_path(header_path));

        std::sort(included_files.begin(), included_files.end());
        included_files.erase(std::unique(included_files.begin(), included_files.end()), included_files.end());

        return included_files;
    }

    bool is_public_declaration(std::string_view const declaration_name, std::span<std::pmr::string const> const public_prefixes)
    {
        if (public_prefixes.empty())
        {
            if (declaration_name.size() > 0 && declaration_name[0] == '_')
                return false;

            return true;
        }

        for (std::string_view const public_prefix : public_prefixes)
        {
            if (declaration_name.starts_with(public_prefix))
                return true;
        }

        return false;
    }

    void group_declarations_by_visibility(
        C_declarations const& declarations,
        iris::Module_declarations& export_declarations,
        iris::Module_declarations& internal_declarations,
        std::span<std::pmr::string const> const public_prefixes
    )
    {
        for (iris::Alias_type_declaration const& declaration : declarations.alias_type_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.alias_type_declarations.push_back(declaration);
            else
                internal_declarations.alias_type_declarations.push_back(declaration);
        }

        for (iris::Enum_declaration const& declaration : declarations.enum_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.enum_declarations.push_back(declaration);
            else
                internal_declarations.enum_declarations.push_back(declaration);
        }

        for (iris::Forward_declaration const& declaration : declarations.forward_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.forward_declarations.push_back(declaration);
            else
                internal_declarations.forward_declarations.push_back(declaration);
        }

        for (iris::Global_variable_declaration const& declaration : declarations.global_variable_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.global_variable_declarations.push_back(declaration);
            else
                internal_declarations.global_variable_declarations.push_back(declaration);
        }

        for (iris::Struct_declaration const& declaration : declarations.struct_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.struct_declarations.push_back(declaration);
            else
                internal_declarations.struct_declarations.push_back(declaration);
        }

        for (iris::Union_declaration const& declaration : declarations.union_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.union_declarations.push_back(declaration);
            else
                internal_declarations.union_declarations.push_back(declaration);
        }

        for (iris::Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.tagged_union_declarations.push_back(declaration);
            else
                internal_declarations.tagged_union_declarations.push_back(declaration);
        }

        for (iris::Function_declaration const& declaration : declarations.function_declarations)
        {
            if (is_public_declaration(*declaration.unique_name, public_prefixes))
                export_declarations.function_declarations.push_back(declaration);
            else
                internal_declarations.function_declarations.push_back(declaration);
        }

        // A lambda only ever comes from an IRIS_META comment, which names the module that already
        // exports it. This header re-declares it so its types resolve here; it does not own it.
        for (iris::Lambda_declaration const& declaration : declarations.lambda_declarations)
        {
            internal_declarations.lambda_declarations.push_back(declaration);
        }
    }

    template <typename Function_t>
        bool visit_type_references(
            C_declarations const& declarations,
            Function_t predicate
        )
    {
        for (Alias_type_declaration const& declaration : declarations.alias_type_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        for (Global_variable_declaration const& declaration : declarations.global_variable_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        for (Struct_declaration const& declaration : declarations.struct_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        for (Union_declaration const& declaration : declarations.union_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        for (Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        for (Function_declaration const& declaration : declarations.function_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (iris::visit_type_references_recursively(declaration, predicate_with_name))
                return true;
        }

        return false;
    }

    void prefix_if_name_starts_with_digit(std::pmr::string& name, char const prefix)
    {
        if (!name.empty() && std::isdigit(name.front()))
            name.insert(name.begin(), prefix);
    }

    template <typename Declaration_type>
    void transform_name(
        Declaration_type& declaration,
        std::span<std::pmr::string const> const remove_prefixes
    )
    {
        for (std::string_view const remove_prefix : remove_prefixes)
        {
            if (declaration.name.starts_with(remove_prefix))
            {
                declaration.name.erase(0, remove_prefix.size());
                assert(!declaration.name.empty());
                prefix_if_name_starts_with_digit(declaration.name, 'K');
            }
        }
    }

    std::pmr::vector<std::string_view> separate_words(
        std::string_view const value
    )
    {
        std::pmr::vector<std::string_view> output;

        if (value.size() == 1)
        {
            output.push_back(value);
            return output;
        }

        std::size_t word_begin_index = 0;

        for (std::size_t index = 1; index < value.size(); ++index)
        {
            char const current_character = value[index];
            if (current_character == '_')
            {
                std::size_t const count = index - word_begin_index;
                output.push_back(value.substr(word_begin_index, count));

                word_begin_index = index + 1;
                continue;
            }

            char const previous_character = value[index - 1];
            if (std::islower(previous_character) && std::isupper(current_character))
            {
                std::size_t const count = index - word_begin_index;
                output.push_back(value.substr(word_begin_index, count));

                word_begin_index = index;
                continue;
            }
        }

        std::string_view const last_word = value.substr(word_begin_index);
        if (!last_word.empty())
            output.push_back(last_word);

        return output;
    }

    std::pmr::vector<std::pmr::string> transform_to_lower_case(
        std::span<std::string_view const> const values
    )
    {
        std::pmr::vector<std::pmr::string> output;
        output.reserve(values.size());

        for (std::string_view const value : values)
        {
            std::pmr::string lower_case_value;
            lower_case_value.resize(value.size());

            for (std::size_t index = 0; index < value.size(); ++index)
            {
                lower_case_value[index] = std::tolower(value[index]);
            }

            output.push_back(std::move(lower_case_value));
        }

        return output;
    }

    std::span<std::pmr::string const> get_enum_value_name_without_prefix(
        std::span<std::pmr::string const> const enum_name_words,
        std::span<std::pmr::string const> const value_words
    )
    {
        std::size_t index = 0;
        while (index < enum_name_words.size() && index < value_words.size())
        {
            std::string_view const enum_name_word = enum_name_words[index];
            std::string_view const value_word = value_words[index];

            if (enum_name_word != value_word)
                break;
                
            index += 1;
        }

        return value_words.subspan(index);
    }

    std::pmr::string join(
        std::span<std::pmr::string const> const words,
        char const character
    )
    {
        if (words.empty())
            return "";

        if (words.size() == 1)
            return words[0];

        std::pmr::string output;
        output.append(words[0]);

        for (std::size_t index = 1; index < words.size(); ++index)
        {
            output.append(1, character);
            output.append(words[index]);
        }

        return output;
    }

    std::pmr::string transform_enum_value_name(
        std::string_view const value_name,
        std::span<std::pmr::string const> const enum_name_lower_case_words,
        std::span<std::pmr::string const> const remove_prefixes
    )
    {   
        std::pmr::vector<std::string_view> const value_words = separate_words(value_name);
        std::pmr::vector<std::pmr::string> const value_lower_case_words = transform_to_lower_case(value_words);

        std::span<std::pmr::string const> const value_words_without_prefix = get_enum_value_name_without_prefix(enum_name_lower_case_words, value_lower_case_words);

        std::pmr::string snake_case_value = join(value_words_without_prefix, '_');
        if (!snake_case_value.empty())
        {
            snake_case_value[0] = std::toupper(snake_case_value[0]);
            prefix_if_name_starts_with_digit(snake_case_value, 'k');
        }

        return snake_case_value;
    }

    void transform_enum_values(
        iris::Enum_declaration& declaration,
        std::span<std::pmr::string const> const remove_prefixes
    )
    {
        std::pmr::vector<std::string_view> const enum_name_words = separate_words(declaration.name);
        std::pmr::vector<std::pmr::string> const enum_name_lower_case_words = transform_to_lower_case(enum_name_words);

        for (iris::Enum_value& value : declaration.values)
        {
            value.name = transform_enum_value_name(value.name, enum_name_lower_case_words, remove_prefixes);
        }
    }

    void transform_names(
        C_declarations& declarations,
        std::span<std::pmr::string const> const remove_prefixes
    )
    {
        for (iris::Enum_declaration& declaration : declarations.enum_declarations)
        {
            // An enum that Iris exported has the names it was written with.
            if (!declarations.iris_enum_names.contains(declaration.name))
                transform_enum_values(declaration, remove_prefixes);
            transform_name(declaration, remove_prefixes);
        }

        if (remove_prefixes.empty())
            return;

        for (iris::Alias_type_declaration& declaration : declarations.alias_type_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Forward_declaration& declaration : declarations.forward_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Global_variable_declaration& declaration : declarations.global_variable_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Struct_declaration& declaration : declarations.struct_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Union_declaration& declaration : declarations.union_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Tagged_union_declaration& declaration : declarations.tagged_union_declarations)
            transform_name(declaration, remove_prefixes);

        for (iris::Function_declaration& declaration : declarations.function_declarations)
            transform_name(declaration, remove_prefixes);

        auto const process_type_reference = [&](std::string_view const declaration_name, iris::Type_reference const& type_reference) -> bool
        {
            iris::Type_reference* const reference = const_cast<iris::Type_reference*>(&type_reference);
            if (std::holds_alternative<iris::Custom_type_reference>(reference->data))
            {
                iris::Custom_type_reference& custom_type_reference = std::get<iris::Custom_type_reference>(reference->data);
                transform_name(custom_type_reference, remove_prefixes);
            }
            return false;
        };

        visit_type_references(declarations, process_type_reference);
    }

    void resolve_declaration_name_collisions(
        C_declarations& declarations
    )
    {
        std::pmr::unordered_set<std::pmr::string> type_names;
        for (iris::Alias_type_declaration const& declaration : declarations.alias_type_declarations)
            type_names.insert(declaration.name);
        for (iris::Enum_declaration const& declaration : declarations.enum_declarations)
            type_names.insert(declaration.name);
        for (iris::Struct_declaration const& declaration : declarations.struct_declarations)
            type_names.insert(declaration.name);
        for (iris::Union_declaration const& declaration : declarations.union_declarations)
            type_names.insert(declaration.name);
        for (iris::Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
            type_names.insert(declaration.name);
        for (iris::Forward_declaration const& declaration : declarations.forward_declarations)
            type_names.insert(declaration.name);

        std::pmr::unordered_set<std::pmr::string> all_names = type_names;
        for (iris::Function_declaration const& declaration : declarations.function_declarations)
            all_names.insert(declaration.name);
        for (iris::Global_variable_declaration const& declaration : declarations.global_variable_declarations)
            all_names.insert(declaration.name);

        auto const rename = [&](std::pmr::string& name, std::optional<std::pmr::string>& unique_name, std::string_view const suffix)
        {
            std::pmr::string new_name = name;
            new_name += suffix;
            while (all_names.contains(new_name))
                new_name += "_";

            name = new_name;
            unique_name = new_name;
            all_names.insert(std::move(new_name));
        };

        for (iris::Function_declaration& declaration : declarations.function_declarations)
        {
            if (type_names.contains(declaration.name))
                rename(declaration.name, declaration.unique_name, "_function");
        }

        for (iris::Global_variable_declaration& declaration : declarations.global_variable_declarations)
        {
            if (type_names.contains(declaration.name))
                rename(declaration.name, declaration.unique_name, "_global");
        }
    }

    bool ignore_macro(std::string_view const name)
    {
        if (name == "va_start" || name == "va_arg" || name == "va_copy" || name == "va_end" || name == "va_list")
            return true;

        return false;
    }

    static bool convert_macro_constants_to_global_constant_variables(
        std::string_view const header_name,
        CXIndex const index,
        std::filesystem::path const& header_path,
        Options const& options,
        C_declarations& declarations
    )
    {
        // The header is parsed from memory. A file on disk would be shared by every import of the same
        // header, so parallel builds or test processes could truncate it while another one parses it.
        // The name only has to be unique among the files the translation unit sees.
        std::filesystem::path const generated_header_path = header_path.parent_path() / std::format("__iris_macro_constants_{}.h", header_name);
        std::string_view const special_prefix = "__h_global_variable_";

        std::string generated_header_contents;
        generated_header_contents += "#include \"";
        generated_header_contents += header_path.generic_string();
        generated_header_contents += "\"\n\n";

        for (C_macro_declaration const& macro_declaration : declarations.macro_declarations)
        {
            if (!macro_declaration.name.starts_with("_") && !macro_declaration.is_function_like && !ignore_macro(macro_declaration.name))
            {
                if (!macro_declaration.replacement_text.has_value())
                    continue;
                if (macro_declaration.replacement_text->starts_with("__pragma"))
                    continue;

                generated_header_contents += std::format("auto const {}{} = {};\n", special_prefix, macro_declaration.name, macro_declaration.name);
            }
        }

        Options new_options = options;
        new_options.allow_errors = true;
        std::optional<CXTranslationUnit> unit = create_translation_unit(index, generated_header_path, false, new_options, generated_header_contents);
        if (!unit.has_value())
            return false;

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            C_declarations* const declarations = reinterpret_cast<C_declarations*>(client_data);
            std::string_view const special_prefix = "__h_global_variable_";

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_VarDecl)
            {
                String const variable_spelling = { clang_getCursorSpelling(current_cursor) };
                std::string_view const variable_name = variable_spelling.string_view();

                if (variable_name.starts_with(special_prefix))
                {
                    std::optional<iris::Global_variable_declaration> declaration = create_global_variable_declaration(*declarations, current_cursor, true);
                    if (declaration.has_value())
                    {
                        declaration->name = variable_name.substr(special_prefix.size());
                        declaration->unique_name = declaration->name;

                        auto const macro_location = std::find_if(declarations->macro_declarations.begin(), declarations->macro_declarations.end(), [&](C_macro_declaration const& macro_declaration) -> bool { return macro_declaration.name == declaration->name; });
                        if (macro_location != declarations->macro_declarations.end())
                        {
                            declaration->source_location = macro_location->source_location;

                            if (declaration->initial_value == iris::Statement{} && macro_location->replacement_text.has_value())
                            {
                                std::optional<iris::Statement> const parsed_statement = parse_macro_replacement_text_to_statement(*macro_location->replacement_text);
                                if (parsed_statement.has_value())
                                    declaration->initial_value = *parsed_statement;
                            }
                        }

                        declarations->global_variable_declarations.push_back(std::move(*declaration));
                    }
                }
            }

            return CXChildVisit_Continue;
        };

        CXCursor cursor = clang_getTranslationUnitCursor(*unit);

        clang_visitChildren(
            cursor,
            visitor,
            &declarations
        );

        clang_disposeTranslationUnit(*unit);

        return true;
    }

    // A declaration can point to a struct that comes later, so the Iris names of the structs and unions are
    // needed before the declarations are read.
    static void add_iris_struct_metadata(C_declarations& declarations, CXCursor const translation_unit_cursor)
    {
        auto const visitor = [](CXCursor const cursor, CXCursor, CXClientData const client_data) -> CXChildVisitResult
        {
            CXCursorKind const kind = clang_getCursorKind(cursor);
            if ((kind != CXCursor_StructDecl && kind != CXCursor_UnionDecl) || !clang_isCursorDefinition(cursor))
                return CXChildVisit_Continue;

            std::optional<Iris_meta_comment> metadata = parse_iris_meta_comment(cursor);
            if (!metadata.has_value())
                return CXChildVisit_Continue;

            String const c_name = { clang_getCursorSpelling(cursor) };
            static_cast<C_declarations*>(client_data)->metadata_by_c_name[std::pmr::string{c_name.string_view()}] = Imported_declaration_metadata
            {
                .module_name = std::move(metadata->module_name),
                .declaration_name = std::move(metadata->declaration_name),
                .kind = std::move(metadata->kind)
            };
            return CXChildVisit_Continue;
        };

        clang_visitChildren(translation_unit_cursor, visitor, &declarations);
    }

    // The structs of Iris have another name in this module than in C, so remove_redundant_forward_declarations does
    // not find them.
    static bool is_forward_declaration_needed(C_declarations const& declarations, CXCursor const cursor)
    {
        String const c_name = { clang_getCursorSpelling(cursor) };
        return !declarations.metadata_by_c_name.contains(std::pmr::string{c_name.string_view()});
    }

    iris::Module import_header(
        std::string_view const header_name,
        std::filesystem::path const& header_path,
        Options const& options,
        CXIndex const index,
        CXTranslationUnit const unit
    )
    {
        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Import_visitor_context* const context = reinterpret_cast<Import_visitor_context*>(client_data);
            C_declarations* const declarations = context->declarations;

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (g_debug)
            {
                String const cursor_spelling = { clang_getCursorSpelling(current_cursor) };
                String const cursor_kind_spelling = { clang_getCursorKindSpelling(cursor_kind) };
                std::cout << "Cursor '" << cursor_spelling.string_view() << "' of kind '" << cursor_kind_spelling.string_view() << "'\n";

                /*if (cursor_spelling.string_view() == "puts")
                {
                    int i = 0;
                }*/
            }

            declarations->is_iris_declaration = parse_iris_meta_comment(current_cursor).has_value();

            // TODO add builtin typedefs?
            
            if (cursor_kind == CXCursor_EnumDecl)
            {
                iris::Enum_declaration declaration = create_enum_declaration(*declarations, current_cursor);
                declarations->enum_declarations.push_back(std::move(declaration));
            }
            else if (cursor_kind == CXCursor_TypedefDecl)
            {
                std::optional<iris::Alias_type_declaration> declaration = create_alias_type_declaration(*declarations, current_cursor);
                if (declaration.has_value())
                    declarations->alias_type_declarations.push_back(std::move(declaration.value()));
            }
            else if (cursor_kind == CXCursor_FunctionDecl)
            {
                declarations->function_declarations.push_back(create_function_declaration(*declarations, current_cursor));
            }
            else if (cursor_kind == CXCursor_MacroDefinition)
            {
                declarations->macro_declarations.push_back(create_macro_declaration(current_cursor, *context->macro_replacement_text_entries_cache));
            }
            else if (cursor_kind == CXCursor_StructDecl)
            {
                if (clang_isCursorDefinition(current_cursor))
                {
                    // A lambda reaches C as the struct that carries its ABI. The IRIS_META comment is
                    // the sole criterion: a struct that merely has the same shape stays a struct.
                    std::optional<Iris_meta_comment> const metadata = parse_iris_meta_comment(current_cursor);
                    if (metadata.has_value() && metadata->kind == "lambda")
                    {
                        std::optional<iris::Lambda_declaration> lambda_declaration = create_lambda_declaration(current_cursor, metadata.value());
                        if (lambda_declaration.has_value())
                        {
                            declarations->lambda_declarations.push_back(std::move(lambda_declaration.value()));
                            return CXChildVisit_Continue;
                        }
                    }

                    if (metadata.has_value() && metadata->kind == "tagged_union")
                    {
                        declarations->tagged_union_declarations.push_back(create_tagged_union_declaration(*declarations, current_cursor, metadata.value()));
                        return CXChildVisit_Continue;
                    }

                    declarations->struct_declarations.push_back(create_struct_declaration(*declarations, current_cursor));
                }
                else if (is_forward_declaration_needed(*declarations, current_cursor))
                {
                    declarations->forward_declarations.push_back(create_forward_declaration(*declarations, current_cursor));
                }
            }
            else if (cursor_kind == CXCursor_UnionDecl)
            {
                if (clang_isCursorDefinition(current_cursor))
                {
                    declarations->union_declarations.push_back(create_union_declaration(*declarations, current_cursor));
                }
                else if (is_forward_declaration_needed(*declarations, current_cursor))
                {
                    declarations->forward_declarations.push_back(create_forward_declaration(*declarations, current_cursor));
                }
            }
            else if (cursor_kind == CXCursor_VarDecl)
            {
                std::optional<iris::Global_variable_declaration> declaration = create_global_variable_declaration(*declarations, current_cursor, false);
                if (declaration.has_value())
                    declarations->global_variable_declarations.push_back(std::move(*declaration));
            }

            return CXChildVisit_Continue;
        };

        C_declarations declarations;
        declarations.module_name = header_name;
        Macro_replacement_text_entries_cache macro_replacement_text_entries_cache;

        Import_visitor_context visitor_context
        {
            .declarations = &declarations,
            .macro_replacement_text_entries_cache = &macro_replacement_text_entries_cache
        };

        CXCursor cursor = clang_getTranslationUnitCursor(unit);

        add_iris_struct_metadata(declarations, cursor);

        clang_visitChildren(
            cursor,
            visitor,
            &visitor_context
        );

        convert_macro_constants_to_global_constant_variables(
            header_name,
            index,
            header_path,
            options,
            declarations
        );

        remove_redundant_forward_declarations(declarations);

        C_declarations declarations_with_fixed_width_integers = convert_fixed_width_integers_typedefs_to_integer_types(declarations);
        transform_names(declarations_with_fixed_width_integers, options.remove_prefixes);
        resolve_declaration_name_collisions(declarations_with_fixed_width_integers);

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(
            declaration_database,
            header_name,
            true,
            declarations_with_fixed_width_integers.alias_type_declarations,
            declarations_with_fixed_width_integers.enum_declarations,
            declarations_with_fixed_width_integers.forward_declarations,
            declarations_with_fixed_width_integers.global_variable_declarations,
            {},
            declarations_with_fixed_width_integers.struct_declarations,
            declarations_with_fixed_width_integers.union_declarations,
            declarations_with_fixed_width_integers.function_declarations,
            {},
            {}
        );
        iris::Module_declarations const tagged_unions{ .tagged_union_declarations = declarations_with_fixed_width_integers.tagged_union_declarations };
        iris::add_declarations(declaration_database, header_name, true, tagged_unions);

        iris::Module header_module
        {
            .language_version = {
                .major = 0,
                .minor = 1,
                .patch = 0
            },
            .name = std::pmr::string{ header_name },
            .dependencies = {},
            .export_declarations = {},
            .internal_declarations = {},
            .definitions = {},
            .source_file_path = header_path
        };

        std::pmr::unordered_set<std::pmr::string> dependency_names;
        for (const auto& [c_name, metadata] : declarations_with_fixed_width_integers.metadata_by_c_name)
        {
            if (!metadata.module_name.empty() && metadata.module_name != header_module.name)
            {
                dependency_names.insert(metadata.module_name);
            }
        }

        for (const auto& dependency_name : dependency_names)
        {
            iris::Import_module_with_alias dependency_import{
                .module_name = dependency_name,
                .alias = {},
                .usages = {},
                .source_range = std::nullopt
            };
            header_module.dependencies.alias_imports.push_back(std::move(dependency_import));
        }

        group_declarations_by_visibility(declarations_with_fixed_width_integers, header_module.export_declarations, header_module.internal_declarations, options.public_prefixes);

        add_struct_member_default_values(header_module, header_module.export_declarations, declaration_database);
        add_struct_member_default_values(header_module, header_module.internal_declarations, declaration_database);

        set_global_variable_default_values(header_module, header_module.export_declarations, declaration_database);
        set_global_variable_default_values(header_module, header_module.internal_declarations, declaration_database);

        return header_module;
    }

    std::optional<Imported_header> import_header_with_includes(
        std::string_view const header_name,
        std::filesystem::path const& header_path,
        Options const& options,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        CXIndex index = clang_createIndex(0, 0);
        std::optional<CXTranslationUnit> unit = create_translation_unit(index, header_path, true, options);
        if (!unit.has_value())
        {
            clang_disposeIndex(index);
            return std::nullopt;
        }

        iris::Module header_module = import_header(header_name, header_path, options, index, *unit);

        std::pmr::vector<std::filesystem::path> included_files = collect_included_files(*unit, header_path, output_allocator);

        clang_disposeTranslationUnit(*unit);
        clang_disposeIndex(index);

        return Imported_header
        {
            .core_module = std::move(header_module),
            .included_files = std::move(included_files),
        };
    }

    std::optional<iris::Module> import_header(
        std::string_view const header_name,
        std::filesystem::path const& header_path,
        Options const& options
    )
    {
        std::optional<Imported_header> imported_header = import_header_with_includes(header_name, header_path, options, {});
        if (!imported_header.has_value())
            return std::nullopt;

        return std::move(imported_header->core_module);
    }

    std::optional<iris::Module> import_header_and_write_to_file(std::string_view const header_name, std::filesystem::path const& header_path, std::filesystem::path const& output_path, Options const& options)
    {
        std::optional<iris::Module> header_module = import_header(header_name, header_path, options);
        if (!header_module.has_value())
            return std::nullopt;

        //header_module.content_hash = current_header_hash;
        iris::binary_serializer::write_module_to_file(output_path, *header_module, {});

        return *header_module;
    }

    iris::Struct_layout calculate_struct_layout(
        CXCursor const current_cursor
    )
    {
        struct Client_Data
        {
            CXType struct_type = {};
            iris::Struct_layout struct_layout = {};
        };

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Client_Data* const data = reinterpret_cast<Client_Data*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_FieldDecl)
            {
                String const member_name = { clang_getCursorSpelling(current_cursor) };
                long long const member_offset_in_bits = clang_Type_getOffsetOf(data->struct_type, clang_getCString(member_name.value));

                CXType const member_type = clang_getCursorType(current_cursor);
                long long const member_size = clang_Type_getSizeOf(member_type);
                long long const member_alignment = clang_Type_getAlignOf(member_type);

                data->struct_layout.members.push_back(
                    {
                        .offset = static_cast<std::uint64_t>(member_offset_in_bits / 8),
                        .size = static_cast<std::uint64_t>(member_size),
                        .alignment = static_cast<std::uint64_t>(member_alignment)
                    }
                );
            }

            return CXChildVisit_Continue;
        };

        CXType const struct_type = clang_getCursorType(current_cursor);
        long long const struct_size = clang_Type_getSizeOf(struct_type);
        long long const struct_alignment = clang_Type_getAlignOf(struct_type);

        Client_Data client_data
        {
            .struct_type = struct_type,
            .struct_layout =
            {
                .size = static_cast<std::uint64_t>(struct_size),
                .alignment = static_cast<std::uint64_t>(struct_alignment),
                .members = {}
            }
        };

        clang_visitChildren(
            current_cursor,
            visitor,
            &client_data
        );

        return client_data.struct_layout;
    }

    std::optional<iris::Struct_layout> calculate_struct_layout(
        std::filesystem::path const& header_path,
        std::string_view const struct_name,
        Options const& options
    )
    {
        CXIndex index = clang_createIndex(0, 0);
        std::optional<CXTranslationUnit> unit = create_translation_unit(index, header_path, false, options);
        if (!unit.has_value())
            return std::nullopt;

        struct Client_data
        {
            std::string_view struct_name;
            iris::Struct_layout struct_layout = {};
        };

        auto const visitor = [](CXCursor current_cursor, CXCursor parent, CXClientData client_data) -> CXChildVisitResult
        {
            Client_data* const data = reinterpret_cast<Client_data*>(client_data);

            CXCursorKind const cursor_kind = clang_getCursorKind(current_cursor);

            if (cursor_kind == CXCursor_StructDecl)
            {
                String const cursor_spelling = { clang_getCursorSpelling(current_cursor) };
                std::string_view const struct_name = cursor_spelling.string_view();

                if (struct_name == data->struct_name)
                {
                    data->struct_layout = calculate_struct_layout(current_cursor);
                    return CXChildVisit_Break;
                }
            }

            return CXChildVisit_Continue;
        };

        CXCursor cursor = clang_getTranslationUnitCursor(*unit);

        Client_data client_data
        {
            .struct_name = struct_name,
            .struct_layout = {}
        };

        clang_visitChildren(
            cursor,
            visitor,
            &client_data
        );

        clang_disposeTranslationUnit(*unit);
        clang_disposeIndex(index);

        return client_data.struct_layout;
    }
}
