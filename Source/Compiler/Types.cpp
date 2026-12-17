module;

#include <assert.h>

module iris.compiler.types;

import std;
import llvm;

import iris.common;
import iris.compiler.clang_code_generation;
import iris.compiler.clang_data;
import iris.compiler.common;
import iris.compiler.debug_info_formatter;
import iris.compiler.diagnostic;
import iris.core.hash;
import iris.core;
import iris.core.declarations;
import iris.core.types;

namespace iris::compiler
{
    static std::uint64_t align_to(
        std::uint64_t const value,
        std::uint64_t const alignment
    )
    {
        if (alignment <= 1)
            return value;

        std::uint64_t const remainder = value % alignment;
        return remainder == 0 ? value : value + (alignment - remainder);
    }

    bool is_enum_type(Type_reference const& type, llvm::Value* const value)
    {
        return is_custom_type_reference(type) && value->getType()->isIntegerTy();
    }

    Builtin_types create_builtin_types(llvm::LLVMContext& llvm_context)
    {
        llvm::Type* int8_pointer_type = llvm::PointerType::get(llvm::Type::getInt8Ty(llvm_context), 0);
        llvm::Type* int64_type = llvm::Type::getInt64Ty(llvm_context);

        llvm::StructType* string_type = llvm::StructType::create({ int8_pointer_type, int64_type }, "__hl_string");

        return Builtin_types
        {
            .string = string_type,
        };
    }

    Debug_builtin_types create_debug_builtin_types(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_scope,
        llvm::DataLayout const& llvm_data_layout
    )
    {
        unsigned const pointer_size_in_bits = llvm_data_layout.getPointerSizeInBits();

        std::pmr::string const char_type_name = format_debug_primitive_type_name(Fundamental_type::C_char, {});
        llvm::DIType* const char_type = llvm_debug_builder.createBasicType(char_type_name.data(), 8, llvm::dwarf::DW_ATE_signed_char);
        llvm::DIType* const char_pointer_type = llvm_debug_builder.createPointerType(char_type, pointer_size_in_bits);
        std::pmr::string const uint64_type_name = format_debug_primitive_type_name(Integer_type{ .number_of_bits = 64, .is_signed = false }, {});
        llvm::DIType* const uint64_type = llvm_debug_builder.createBasicType(uint64_type_name.data(), 64, llvm::dwarf::DW_ATE_unsigned);

        std::array<llvm::Metadata*, 2> const elements
        {
            llvm_debug_builder.createMemberType(
                &llvm_scope,
                "data",
                nullptr,
                0,
                pointer_size_in_bits,
                8,
                0,
                llvm::DINode::FlagZero,
                char_pointer_type
            ),
            llvm_debug_builder.createMemberType(
                &llvm_scope,
                "length",
                nullptr,
                0,
                64,
                8,
                pointer_size_in_bits,
                llvm::DINode::FlagZero,
                uint64_type
            ),
        };

        unsigned const size_in_bits = pointer_size_in_bits + 64;

        llvm::DIType* string_type = llvm_debug_builder.createStructType(
            &llvm_scope,
            "iris::String_view",
            nullptr,
            0,
            size_in_bits,
            8,
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );

        llvm::DIType* const const_char_type = llvm_debug_builder.createQualifiedType(llvm::dwarf::DW_TAG_const_type, char_type);
        llvm::DIType* const const_char_pointer_type = llvm_debug_builder.createPointerType(const_char_type, pointer_size_in_bits);

        return Debug_builtin_types
        {
            .string = string_type,
            .c_string = const_char_pointer_type,
        };
    }

    llvm::DIFile* get_or_create_llvm_debug_file(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        std::optional<Source_range_location> const& source_location
    )
    {
        if (!source_location.has_value() || !source_location->file_path.has_value())
            return &llvm_debug_file;

        auto const location = llvm_debug_files.find(*source_location->file_path);
        if (location != llvm_debug_files.end())
            return location->second;
        
        llvm::DIFile* const new_llvm_debug_file = llvm_debug_builder.createFile(source_location->file_path->filename().generic_string(), source_location->file_path->parent_path().generic_string());
        llvm_debug_files.emplace(*source_location->file_path, new_llvm_debug_file);

        return new_llvm_debug_file;
    }

    std::pmr::vector<Alias_type_declaration const*> find_nested_alias_types(
        Module const& core_module,
        Type_reference const& type_reference,
        std::span<Alias_type_declaration const> const external_alias_type_declarations,
        std::span<Alias_type_declaration const> const internal_alias_type_declarations
    )
    {
        std::pmr::vector<Alias_type_declaration const*> nested_alias;

        auto const find_alias_type_declaration = [&](Custom_type_reference const& custom_type_reference) -> Alias_type_declaration const*
        {
            {
                auto const location = std::find_if(
                    external_alias_type_declarations.begin(),
                    external_alias_type_declarations.end(),
                    [&](Alias_type_declaration const& declaration) { return declaration.name == custom_type_reference.name; }
                );

                if (location != external_alias_type_declarations.end())
                    return &(*location);
            }

            {
                auto const location = std::find_if(
                    internal_alias_type_declarations.begin(),
                    internal_alias_type_declarations.end(),
                    [&](Alias_type_declaration const& declaration) { return declaration.name == custom_type_reference.name; }
                );

                if (location != internal_alias_type_declarations.end())
                    return &(*location);
            }

            return nullptr;
        };

        auto const add_nested_alias = [&](Type_reference const& type_reference) -> bool
        {
            if (std::holds_alternative<Custom_type_reference>(type_reference.data))
            {
                Custom_type_reference const& custom_type_reference = std::get<Custom_type_reference>(type_reference.data);
                std::string_view const type_module_name = find_module_name(core_module, custom_type_reference.module_reference);
                if (type_module_name == core_module.name)
                {
                    Alias_type_declaration const* const declaration = find_alias_type_declaration(custom_type_reference);
                    if (declaration != nullptr)
                    {
                        nested_alias.push_back(declaration);
                    }
                }
            }

            return false;
        };

        visit_type_references_recursively(type_reference, add_nested_alias);

        return nested_alias;
    }

    void add_alias_type(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        Alias_type_declaration const& alias_type_declaration,
        Module const& core_module,
        Type_database const& type_database,
        LLVM_type_map& llvm_type_map
    )
    {
        {
            auto const location = llvm_type_map.find(alias_type_declaration.name);
            if (location != llvm_type_map.end())
                return;
        }

        if (!alias_type_declaration.type.empty())
        {
            std::pmr::vector<Alias_type_declaration const*> const nested_alias_types = find_nested_alias_types(core_module, alias_type_declaration.type[0], core_module.export_declarations.alias_type_declarations, core_module.internal_declarations.alias_type_declarations);
            for (Alias_type_declaration const* nested_alias_type : nested_alias_types)
            {
                add_alias_type(llvm_context, llvm_data_layout, *nested_alias_type, core_module, type_database, llvm_type_map);
            }
        }

        llvm::Type* const llvm_type = type_reference_to_llvm_type(llvm_context, llvm_data_layout, alias_type_declaration.type, type_database);
        llvm_type_map.insert(std::make_pair(alias_type_declaration.name, llvm_type));
    }

    void add_alias_types(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        std::span<Alias_type_declaration const> const alias_type_declarations,
        Module const& core_module,
        Type_database const& type_database,
        LLVM_type_map& llvm_type_map
    )
    {
        for (Alias_type_declaration const& alias_type_declaration : alias_type_declarations)
        {
            add_alias_type(llvm_context, llvm_data_layout, alias_type_declaration, core_module, type_database, llvm_type_map);
        }
    }

    static bool is_requested_type(
        std::string_view const name,
        std::optional<std::span<std::pmr::string const>> const& requested_debug_types
    )
    {
        if (!requested_debug_types.has_value())
            return true;

        auto const location = std::find_if(
            requested_debug_types->begin(),
            requested_debug_types->end(),
            [&](std::pmr::string const& requested_name) -> bool { return requested_name == name; }
        );
        return location != requested_debug_types->end();
    }

    void add_alias_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        llvm::DataLayout const& llvm_data_layout,
        Alias_type_declaration const& alias_type_declaration,
        Module const& core_module,
        Type_database const& type_database,
        Debug_type_database const& debug_type_database,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        {
            auto const location = llvm_debug_type_map.find(alias_type_declaration.name);
            if (location != llvm_debug_type_map.end())
                return;
        }

        if (!alias_type_declaration.type.empty())
        {
            std::pmr::vector<Alias_type_declaration const*> const nested_alias_types = find_nested_alias_types(core_module, alias_type_declaration.type[0], core_module.export_declarations.alias_type_declarations, core_module.internal_declarations.alias_type_declarations);
            for (Alias_type_declaration const* nested_alias_type : nested_alias_types)
            {
                add_alias_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, *nested_alias_type, core_module, type_database, debug_type_database, llvm_debug_type_map);
            }
        }

        llvm::DIType* const llvm_original_debug_type = type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, alias_type_declaration.type, debug_type_database);

        llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, alias_type_declaration.source_location);

        std::string const mangled_name = mangle_name(core_module.name, alias_type_declaration.name, alias_type_declaration.unique_name);

        llvm::DIType* const llvm_alias_debug_type = llvm_debug_builder.createTypedef(
            llvm_original_debug_type,
            mangled_name,
            declaration_llvm_debug_file,
            alias_type_declaration.source_location.has_value() ? alias_type_declaration.source_location->range.start.line : 0,
            &llvm_debug_scope
        );

        llvm_debug_type_map.insert(std::make_pair(alias_type_declaration.name, llvm_alias_debug_type));
    }

    void add_alias_debug_types(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        llvm::DataLayout const& llvm_data_layout,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        std::span<Alias_type_declaration const> const alias_type_declarations,
        Module const& core_module,
        Type_database const& type_database,
        Debug_type_database const& debug_type_database,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Alias_type_declaration const& alias_type_declaration : alias_type_declarations)
        {
            if (!is_requested_type(alias_type_declaration.name, requested_debug_types))
                continue;

            add_alias_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, alias_type_declaration, core_module, type_database, debug_type_database, llvm_debug_type_map);
        }
    }

    void add_enum_types(
        llvm::LLVMContext& llvm_context,
        std::span<Enum_declaration const> const enum_declarations,
        LLVM_type_map& llvm_type_map
    )
    {
        for (Enum_declaration const& enum_declaration : enum_declarations)
        {
            // TODO figure out required number of bits
            unsigned const number_of_bits = 32;
            llvm::Type* const integer_type = llvm::Type::getIntNTy(llvm_context, number_of_bits);
            llvm_type_map.insert(std::make_pair(enum_declaration.name, integer_type));
        }
    }

    void add_enum_debug_types(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        std::string_view const module_name,
        std::span<Enum_declaration const> const enum_declarations,
        std::pmr::unordered_map<std::pmr::string, std::pmr::vector<llvm::Constant*>> const& enum_value_constants,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Enum_declaration const& enum_declaration : enum_declarations)
        {
            if (!is_requested_type(enum_declaration.name, requested_debug_types))
                continue;

            // TODO figure out required number of bits
            unsigned const number_of_bits = 32;
            llvm::DIType* const underlying_type = llvm_debug_builder.createBasicType("Int32", 32, llvm::dwarf::DW_ATE_signed);

            std::pmr::string const key = std::pmr::string{std::format("{}.{}", module_name, enum_declaration.name)};
            std::pmr::vector<llvm::Constant*> const& constants = enum_value_constants.at(key);

            std::pmr::vector<llvm::Metadata*> elements;
            elements.reserve(enum_declaration.values.size());

            for (std::size_t index = 0; index < enum_declaration.values.size(); ++index)
            {
                Enum_value const& enum_value = enum_declaration.values[index];
                llvm::Constant* const enum_constant = constants[index];
                llvm::ConstantInt* const constant_int = llvm::dyn_cast<llvm::ConstantInt>(enum_constant);
                if (constant_int == nullptr)
                    iris::common::print_message_and_exit(std::format("In enum '{}', value '{}' is not a constant integer!", key, enum_value.name));

                std::uint64_t const integer_value = constant_int->getZExtValue();

                elements.push_back(
                    llvm_debug_builder.createEnumerator(enum_value.name.c_str(), integer_value)
                );
            }

            llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, enum_declaration.source_location);

            std::string const mangled_name = mangle_name(module_name, enum_declaration.name, enum_declaration.unique_name);

            llvm::DIType* const enum_type = llvm_debug_builder.createEnumerationType(
                &llvm_debug_scope,
                mangled_name,
                declaration_llvm_debug_file,
                enum_declaration.source_location.has_value() ? enum_declaration.source_location->range.start.line : 0,
                number_of_bits,
                8,
                llvm_debug_builder.getOrCreateArray(elements),
                underlying_type
            );

            llvm_debug_type_map.insert(std::make_pair(enum_declaration.name, enum_type));
        }
    }

    void add_struct_declarations(
        Clang_module_data const& clang_module_data,
        std::string_view const module_name,
        std::span<Struct_declaration const> const struct_declarations,
        LLVM_type_map& llvm_type_map
    )
    {
        for (Struct_declaration const& struct_declaration : struct_declarations)
        {
            llvm::Type* const converted_type = convert_type(
                clang_module_data,
                module_name,
                struct_declaration.name
            );

            llvm_type_map.insert(std::make_pair(struct_declaration.name, converted_type));
        }
    }

    // The layout of a forward-declared C struct is unknown, but aliases can still refer to it.
    void add_forward_declarations(
        llvm::LLVMContext& llvm_context,
        std::string_view const module_name,
        std::span<Forward_declaration const> const forward_declarations,
        LLVM_type_map& llvm_type_map
    )
    {
        for (Forward_declaration const& forward_declaration : forward_declarations)
        {
            if (llvm_type_map.contains(forward_declaration.name))
                continue;

            std::string const name = std::format("{}.{}", module_name, forward_declaration.name);
            llvm_type_map.insert(std::make_pair(forward_declaration.name, llvm::StructType::create(llvm_context, name)));
        }
    }

    void add_struct_debug_declarations(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        Module const& core_module,
        std::span<Struct_declaration const> const struct_declarations,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Struct_declaration const& struct_declaration : struct_declarations)
        {
            if (!is_requested_type(struct_declaration.name, requested_debug_types))
                continue;

            if (llvm_debug_type_map.contains(struct_declaration.name))
                continue;

            std::string const mangled_name = mangle_struct_name(core_module, struct_declaration.name);

            llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, struct_declaration.source_location);

            llvm::DIType* const value = llvm_debug_builder.createReplaceableCompositeType(
                llvm::dwarf::DW_TAG_structure_type,
                mangled_name,
                &llvm_debug_scope,
                declaration_llvm_debug_file,
                struct_declaration.source_location.has_value() ? struct_declaration.source_location->range.start.line : 0
            );

            llvm_debug_type_map.insert(std::make_pair(struct_declaration.name, value));
        }
    }

    void set_struct_debug_definitions(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        llvm::DataLayout const& llvm_data_layout,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        Clang_module_data const& clang_module_data,
        Module const& core_module,
        std::span<Struct_declaration const> const struct_declarations,
        Debug_type_database const& debug_type_database,
        LLVM_type_map const& llvm_type_map,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Struct_declaration const& struct_declaration : struct_declarations)
        {
            if (!is_requested_type(struct_declaration.name, requested_debug_types))
                continue;

            llvm::DIType* const llvm_forward_declaration_debug_type = llvm_debug_type_map.at(struct_declaration.name);
            if (!llvm_forward_declaration_debug_type->isReplaceable())
                continue;

            std::pmr::vector<llvm::DIType*> const llvm_member_debug_types = type_references_to_llvm_debug_types(
                llvm_debug_builder,
                llvm_debug_scope,
                llvm_data_layout,
                core_module,
                struct_declaration.member_types,
                debug_type_database,
                {}
            );

            llvm::StructType* const llvm_struct_type = static_cast<llvm::StructType*>(llvm_type_map.at(struct_declaration.name));
            llvm::StructLayout const* llvm_struct_layout = llvm_data_layout.getStructLayout(llvm_struct_type);

            std::pmr::vector<llvm::Metadata*> elements;
            elements.reserve(llvm_member_debug_types.size());

            std::uint32_t const struct_line_number = struct_declaration.source_location.has_value() ? struct_declaration.source_location->range.start.line : 0;

            std::pmr::vector<Clang_struct_member_info> const clang_struct_member_infos = get_clang_struct_member_infos(
                clang_module_data,
                core_module.name,
                struct_declaration,
                {}
            );

            for (std::size_t index = 0; index < llvm_member_debug_types.size(); ++index)
            {
                llvm::DIType* const llvm_debug_type = llvm_member_debug_types[index];
                std::pmr::string const& member_name = struct_declaration.member_names[index];
                
                std::optional<std::pmr::vector<Source_position>> const& member_source_positions = struct_declaration.member_source_positions;
                std::uint32_t const member_line_number = member_source_positions.has_value() ? member_source_positions.value()[index].line : struct_line_number;
                
                Clang_struct_member_info const& member_info = clang_struct_member_infos[index];
                llvm::Type* const llvm_type = llvm_struct_type->getElementType(member_info.llvm_struct_member_index);

                if (member_info.bit_field_info.has_value())
                {
                    Clang_struct_member_bit_field_info const& bit_field_info = member_info.bit_field_info.value();

                    std::uint64_t const member_offset_in_bits = (8 * llvm_struct_layout->getElementOffset(member_info.llvm_struct_member_index)) + bit_field_info.bit_field_offset_in_bits;

                    llvm::DIType* const llvm_member_debug_type = llvm_debug_builder.createMemberType(
                        &llvm_debug_scope,
                        member_name.c_str(),
                        &llvm_debug_file,
                        member_line_number,
                        bit_field_info.bit_field_size_in_bits,
                        llvm_data_layout.getTypeSizeInBits(llvm_type),
                        member_offset_in_bits,
                        llvm::DINode::FlagBitField,
                        llvm_debug_type
                    );

                    elements.push_back(llvm_member_debug_type);
                }
                else
                {    
                    std::uint64_t const member_offset_in_bits = 8 * llvm_struct_layout->getElementOffset(member_info.llvm_struct_member_index);

                    llvm::DIType* const llvm_member_debug_type = llvm_debug_builder.createMemberType(
                        &llvm_debug_scope,
                        member_name.c_str(),
                        &llvm_debug_file,
                        member_line_number,
                        llvm_data_layout.getTypeSizeInBits(llvm_type),
                        llvm_data_layout.getABITypeAlign(llvm_type).value() * 8,
                        member_offset_in_bits,
                        llvm::DINode::FlagZero,
                        llvm_debug_type
                    );

                    elements.push_back(llvm_member_debug_type);
                }
            }

            llvm::TypeSize const size_in_bits = llvm_data_layout.getTypeSizeInBits(llvm_struct_type);

            llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, struct_declaration.source_location);

            llvm::DIType* const llvm_struct_debug_type = llvm_debug_builder.createStructType(
                &llvm_debug_scope,
                llvm_forward_declaration_debug_type->getName(),
                declaration_llvm_debug_file,
                struct_line_number,
                size_in_bits,
                8,
                llvm::DINode::FlagZero,
                nullptr,
                llvm_debug_builder.getOrCreateArray(elements)
            );

            llvm_debug_builder.replaceTemporary(llvm::TempDIType(llvm_forward_declaration_debug_type), llvm_struct_debug_type);
            llvm_debug_type_map[struct_declaration.name] = llvm::TypedTrackingMDRef<llvm::DIType>{llvm_struct_debug_type};
        }
    }

    void add_union_declarations(
        Clang_module_data const& clang_module_data,
        std::string_view const module_name,
        std::span<Union_declaration const> const union_declarations,
        LLVM_type_map& llvm_type_map
    )
    {
        for (Union_declaration const& union_declaration : union_declarations)
        {
            llvm::Type* const converted_type = convert_type(
                clang_module_data,
                module_name,
                union_declaration.name
            );

            llvm_type_map.insert(std::make_pair(union_declaration.name, converted_type));
        }
    }

    void add_union_debug_declarations(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        Module const& core_module,
        std::span<Union_declaration const> const union_declarations,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Union_declaration const& union_declaration : union_declarations)
        {
            if (!is_requested_type(union_declaration.name, requested_debug_types))
                continue;

            if (llvm_debug_type_map.contains(union_declaration.name))
                continue;

            std::string const mangled_name = mangle_struct_name(core_module, union_declaration.name);

            llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, union_declaration.source_location);

            llvm::DIType* const value = llvm_debug_builder.createReplaceableCompositeType(
                llvm::dwarf::DW_TAG_union_type,
                mangled_name,
                &llvm_debug_scope,
                declaration_llvm_debug_file,
                union_declaration.source_location.has_value() ? union_declaration.source_location->range.start.line : 0
            );

            llvm_debug_type_map.insert(std::make_pair(union_declaration.name, value));
        }
    }

    void set_union_debug_definitions(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        llvm::DataLayout const& llvm_data_layout,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        Module const& core_module,
        std::span<Union_declaration const> const union_declarations,
        Debug_type_database const& debug_type_database,
        LLVM_type_map const& llvm_type_map,
        LLVM_debug_type_map& llvm_debug_type_map
    )
    {
        for (Union_declaration const& union_declaration : union_declarations)
        {
            if (!is_requested_type(union_declaration.name, requested_debug_types))
                continue;

            llvm::DIType* const llvm_forward_declaration_debug_type = llvm_debug_type_map.at(union_declaration.name);
            if (!llvm_forward_declaration_debug_type->isReplaceable())
                continue;

            std::pmr::vector<llvm::DIType*> const llvm_member_debug_types = type_references_to_llvm_debug_types(
                llvm_debug_builder,
                llvm_debug_scope,
                llvm_data_layout,
                core_module,
                union_declaration.member_types,
                debug_type_database,
                {}
            );

            llvm::StructType* const llvm_union_type = static_cast<llvm::StructType*>(llvm_type_map.at(union_declaration.name));

            std::pmr::vector<llvm::Metadata*> elements;
            elements.reserve(llvm_member_debug_types.size());

            std::uint32_t const union_line_number = union_declaration.source_location.has_value() ? union_declaration.source_location->range.start.line : 0;

            for (std::size_t index = 0; index < llvm_member_debug_types.size(); ++index)
            {
                llvm::DIType* const llvm_debug_type = llvm_member_debug_types[index];
                llvm::Type* const llvm_type = llvm_union_type->getElementType(0);
                std::pmr::string const& member_name = union_declaration.member_names[index];

                std::optional<std::pmr::vector<Source_position>> const& member_source_positions = union_declaration.member_source_positions;
                std::uint32_t const member_line_number = member_source_positions.has_value() ? member_source_positions.value()[index].line : union_line_number;

                llvm::DIType* const llvm_member_debug_type = llvm_debug_builder.createMemberType(
                    &llvm_debug_scope,
                    member_name.c_str(),
                    &llvm_debug_file,
                    member_line_number,
                    llvm_data_layout.getTypeSizeInBits(llvm_type),
                    8,
                    0,
                    llvm::DINode::FlagZero,
                    llvm_debug_type
                );

                elements.push_back(llvm_member_debug_type);
            }

            llvm::TypeSize const size_in_bits = llvm_data_layout.getTypeSizeInBits(llvm_union_type);

            llvm::DIFile* const declaration_llvm_debug_file = get_or_create_llvm_debug_file(llvm_debug_builder, llvm_debug_file, llvm_debug_files, union_declaration.source_location);

            llvm::DIType* const llvm_union_debug_type = llvm_debug_builder.createUnionType(
                &llvm_debug_scope,
                llvm_forward_declaration_debug_type->getName(),
                declaration_llvm_debug_file,
                union_line_number,
                size_in_bits,
                8,
                llvm::DINode::FlagZero,
                llvm_debug_builder.getOrCreateArray(elements)
            );

            llvm_debug_builder.replaceTemporary(llvm::TempDIType(llvm_forward_declaration_debug_type), llvm_union_debug_type);
            llvm_debug_type_map[union_declaration.name] = llvm::TypedTrackingMDRef<llvm::DIType>{llvm_union_debug_type};
        }
    }

    Type_database create_type_database(
        llvm::LLVMContext& llvm_context
    )
    {
        return
        {
            .builtin = create_builtin_types(llvm_context),
            .name_to_llvm_type = {},
        };
    }

    Debug_type_database create_debug_type_database(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_scope,
        llvm::DataLayout const& llvm_data_layout,
        Declaration_database const& declaration_database
    )
    {
        return
        {
            .builtin = create_debug_builtin_types(llvm_debug_builder, llvm_scope, llvm_data_layout),
            .name_to_llvm_debug_type = {},
            .declaration_database = declaration_database,
            .builtin_namespace = llvm_debug_builder.createNameSpace(nullptr, "h", false),
        };
    }

    // Collects the synthetic struct declaration of every distinct Optional::<T> and
    // Fixed_capacity_array::<T, N> used in a module, because their layouts depend on T.
    // Optionals of pointers are skipped: they are represented as the bare pointer and have no record.
    std::pmr::vector<Struct_declaration> collect_builtin_struct_declarations(
        Module const& core_module
    )
    {
        std::pmr::vector<Struct_declaration> result;

        visit_type_references(
            core_module,
            [&](std::string_view const, Type_reference const& type_reference) -> bool
            {
                visit_type_references_recursively(
                    type_reference,
                    [&](Type_reference const& nested_type_reference) -> bool
                    {
                        std::optional<Struct_declaration> struct_declaration = iris::try_get_builtin_struct_declaration(nested_type_reference);

                        bool const is_per_type_record =
                            std::holds_alternative<Optional_type>(nested_type_reference.data) ||
                            std::holds_alternative<Fixed_capacity_array_type>(nested_type_reference.data);

                        if (struct_declaration.has_value() && is_per_type_record)
                        {
                            bool const already_collected = std::any_of(
                                result.begin(),
                                result.end(),
                                [&](Struct_declaration const& existing) { return existing.name == struct_declaration->name; }
                            );

                            if (!already_collected)
                                result.push_back(std::move(struct_declaration.value()));
                        }

                        return false;
                    }
                );

                return false;
            }
        );

        return result;
    }

    void add_module_types(
        Type_database& type_database,
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        Clang_module_data const& clang_module_data,
        Module const& core_module
    )
    {
        LLVM_type_map& llvm_type_map = type_database.name_to_llvm_type[core_module.name];

        {
            std::pmr::vector<Struct_declaration> const builtin_struct_declarations = collect_builtin_struct_declarations(core_module);
            LLVM_type_map& builtin_llvm_type_map = type_database.name_to_llvm_type["iris.builtin"];
            add_struct_declarations(clang_module_data, "iris.builtin", builtin_struct_declarations, builtin_llvm_type_map);
        }

        add_enum_types(llvm_context, core_module.export_declarations.enum_declarations, llvm_type_map);
        add_enum_types(llvm_context, core_module.internal_declarations.enum_declarations, llvm_type_map);

        add_struct_declarations(clang_module_data, core_module.name, core_module.export_declarations.struct_declarations, llvm_type_map);
        add_struct_declarations(clang_module_data, core_module.name, core_module.internal_declarations.struct_declarations, llvm_type_map);

        std::pmr::vector<Struct_declaration> const export_lambda_structs = create_lambda_struct_declarations(core_module.export_declarations.lambda_declarations);
        std::pmr::vector<Struct_declaration> const internal_lambda_structs = create_lambda_struct_declarations(core_module.internal_declarations.lambda_declarations);
        add_struct_declarations(clang_module_data, core_module.name, export_lambda_structs, llvm_type_map);
        add_struct_declarations(clang_module_data, core_module.name, internal_lambda_structs, llvm_type_map);
        for (iris::Struct_declaration const& struct_declaration : core_module.instanced_declarations.struct_declarations)
        {
            std::optional<iris::Custom_type_reference> const instance_custom_type_reference = unmangle_type_instance_name(struct_declaration.name);
            assert(instance_custom_type_reference.has_value());

            std::pmr::string const& instance_module_name = instance_custom_type_reference->module_reference.name;
            LLVM_type_map& instance_llvm_type_map = type_database.name_to_llvm_type[instance_module_name];

            llvm::Type* const converted_type = convert_type(
                clang_module_data,
                instance_module_name,
                struct_declaration.name
            );
            instance_llvm_type_map.insert(std::make_pair(struct_declaration.name, converted_type));
        }

        add_union_declarations(clang_module_data, core_module.name, core_module.export_declarations.union_declarations, llvm_type_map);
        add_union_declarations(clang_module_data, core_module.name, core_module.internal_declarations.union_declarations, llvm_type_map);
        for (iris::Union_declaration const& union_declaration : core_module.instanced_declarations.union_declarations)
        {
            std::optional<iris::Custom_type_reference> const instance_custom_type_reference = unmangle_type_instance_name(union_declaration.name);
            assert(instance_custom_type_reference.has_value());

            std::pmr::string const& instance_module_name = instance_custom_type_reference->module_reference.name;
            LLVM_type_map& instance_llvm_type_map = type_database.name_to_llvm_type[instance_module_name];
            
            llvm::Type* const converted_type = convert_type(
                clang_module_data,
                instance_module_name,
                union_declaration.name
            );

            instance_llvm_type_map.insert(std::make_pair(union_declaration.name, converted_type));
        }

        add_forward_declarations(llvm_context, core_module.name, core_module.export_declarations.forward_declarations, llvm_type_map);
        add_forward_declarations(llvm_context, core_module.name, core_module.internal_declarations.forward_declarations, llvm_type_map);

        add_alias_types(llvm_context, llvm_data_layout, core_module.export_declarations.alias_type_declarations, core_module, type_database, llvm_type_map);
        add_alias_types(llvm_context, llvm_data_layout, core_module.internal_declarations.alias_type_declarations, core_module, type_database, llvm_type_map);
    }

    void add_struct_declaration_to_type_database(
        Type_database& type_database,
        Clang_module_data const& clang_module_data,
        Module const& core_module,
        Struct_declaration const& struct_declaration
    )
    {
        LLVM_type_map& llvm_type_map = type_database.name_to_llvm_type[core_module.name];
        
        llvm::Type* const converted_type = convert_type(
            clang_module_data,
            core_module.name,
            struct_declaration.name
        );

        llvm_type_map.insert(std::make_pair(struct_declaration.name, converted_type));
    }

    void add_union_declaration_to_type_database(
        Type_database& type_database,
        Clang_module_data const& clang_module_data,
        Module const& core_module,
        Union_declaration const& union_declaration
    )
    {
        LLVM_type_map& llvm_type_map = type_database.name_to_llvm_type[core_module.name];

        llvm::Type* const converted_type = convert_type(
            clang_module_data,
            core_module.name,
            union_declaration.name
        );

        llvm_type_map.insert(std::make_pair(union_declaration.name, converted_type));
    }

    void add_module_debug_types(
        Debug_type_database& debug_type_database,
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DIFile& llvm_debug_file,
        std::unordered_map<std::filesystem::path, llvm::DIFile*>& llvm_debug_files,
        llvm::DataLayout const& llvm_data_layout,
        std::optional<std::span<std::pmr::string const>> const requested_debug_types,
        Clang_module_data const& clang_module_data,
        Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, std::pmr::vector<llvm::Constant*>> const& enum_value_constants,
        Type_database const& type_database
    )
    {
        LLVM_debug_type_map& llvm_debug_type_map = debug_type_database.name_to_llvm_debug_type[core_module.name];
        LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at(core_module.name);

        add_enum_debug_types(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module.name, core_module.export_declarations.enum_declarations, enum_value_constants, llvm_debug_type_map);
        add_enum_debug_types(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module.name, core_module.internal_declarations.enum_declarations, enum_value_constants, llvm_debug_type_map);

        add_struct_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, core_module.export_declarations.struct_declarations, llvm_debug_type_map);
        add_struct_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, core_module.internal_declarations.struct_declarations, llvm_debug_type_map);

        add_union_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, core_module.export_declarations.union_declarations, llvm_debug_type_map);
        add_union_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, core_module.internal_declarations.union_declarations, llvm_debug_type_map);

        add_alias_debug_types(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, core_module.export_declarations.alias_type_declarations, core_module, type_database, debug_type_database, llvm_debug_type_map);
        add_alias_debug_types(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, core_module.internal_declarations.alias_type_declarations, core_module, type_database, debug_type_database, llvm_debug_type_map);

        set_struct_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, clang_module_data, core_module, core_module.export_declarations.struct_declarations, debug_type_database, llvm_type_map, llvm_debug_type_map);
        set_struct_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, clang_module_data, core_module, core_module.internal_declarations.struct_declarations, debug_type_database, llvm_type_map, llvm_debug_type_map);

        set_union_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, core_module, core_module.export_declarations.union_declarations, debug_type_database, llvm_type_map, llvm_debug_type_map);
        set_union_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, core_module, core_module.internal_declarations.union_declarations, debug_type_database, llvm_type_map, llvm_debug_type_map);

        std::pmr::vector<Struct_declaration> const export_lambda_structs = create_lambda_struct_declarations(core_module.export_declarations.lambda_declarations);
        std::pmr::vector<Struct_declaration> const internal_lambda_structs = create_lambda_struct_declarations(core_module.internal_declarations.lambda_declarations);
        add_struct_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, export_lambda_structs, llvm_debug_type_map);
        add_struct_debug_declarations(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, requested_debug_types, core_module, internal_lambda_structs, llvm_debug_type_map);
        set_struct_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, clang_module_data, core_module, export_lambda_structs, debug_type_database, llvm_type_map, llvm_debug_type_map);
        set_struct_debug_definitions(llvm_debug_builder, llvm_debug_scope, llvm_debug_file, llvm_debug_files, llvm_data_layout, requested_debug_types, clang_module_data, core_module, internal_lambda_structs, debug_type_database, llvm_type_map, llvm_debug_type_map);
    }

    llvm::DIType* create_void_type(
        llvm::DIBuilder& llvm_debug_builder
    )
    {
        return llvm_debug_builder.createBasicType("void", 0, llvm::dwarf::DW_ATE_unsigned);
    }
    

    llvm::DIType* optional_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Optional_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        llvm::DIType* const value_type =
            !type.value_type.empty() ?
            type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.value_type[0], debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();

        // Optional::<*T> is the bare pointer, so it debugs as the pointer.
        if (!type.value_type.empty() && (iris::is_pointer(type.value_type[0]) || iris::is_c_string_type_reference(type.value_type[0])))
            return value_type;

        llvm::DIType* const bool_type = llvm_debug_builder.createBasicType("Bool", 8, llvm::dwarf::DW_ATE_boolean);

        std::uint64_t const value_size_in_bits = value_type->getSizeInBits();
        std::uint32_t const value_alignment_in_bits = value_type->getAlignInBits();
        std::uint32_t const alignment_in_bits = std::max(value_alignment_in_bits, 8u);
        std::uint64_t const has_value_offset_in_bits = ((value_size_in_bits + 7) / 8) * 8;
        std::uint64_t const size_in_bits = ((has_value_offset_in_bits + 8 + alignment_in_bits - 1) / alignment_in_bits) * alignment_in_bits;

        std::array<llvm::Metadata*, 2> const elements
        {
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "value",
                nullptr,
                0,
                value_size_in_bits,
                value_alignment_in_bits,
                0,
                llvm::DINode::DIFlags::FlagZero,
                value_type
            ),
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "has_value",
                nullptr,
                0,
                8,
                8,
                has_value_offset_in_bits,
                llvm::DINode::DIFlags::FlagZero,
                bool_type
            )
        };

        return llvm_debug_builder.createStructType(
            &llvm_debug_scope,
            iris::mangle_optional_type_name(type.value_type).c_str(),
            nullptr,
            0,
            size_in_bits,
            alignment_in_bits,
            llvm::DINode::DIFlags::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );
    }

    llvm::DIType* array_slice_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Array_slice_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        unsigned const pointer_size_in_bits = llvm_data_layout.getPointerSizeInBits();
        llvm::Align const pointer_alignment = llvm_data_layout.getPointerABIAlignment(0);
        llvm::Align const uint64_alignment = llvm_data_layout.getABIIntegerTypeAlignment(64);

        llvm::DIType* const element_type = 
            !type.element_type.empty() ?
            type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.element_type[0], debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();

        llvm::DIType* const element_pointer_type = llvm_debug_builder.createPointerType(element_type, pointer_size_in_bits);
        std::pmr::string const uint64_type_name = format_debug_primitive_type_name(Integer_type{ .number_of_bits = 64, .is_signed = false }, {});
        llvm::DIType* const uint64_type = llvm_debug_builder.createBasicType(uint64_type_name.data(), 64, llvm::dwarf::DW_ATE_unsigned);

        std::array<llvm::Metadata*, 2> const elements
        {
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "data",
                nullptr,
                0,
                pointer_size_in_bits,
                8*pointer_alignment.value(),
                0,
                llvm::DINode::FlagZero,
                element_pointer_type
            ),
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "length",
                nullptr,
                0,
                64,
                8*uint64_alignment.value(),
                pointer_size_in_bits,
                llvm::DINode::FlagZero,
                uint64_type
            ),
        };

        unsigned const size_in_bits = pointer_size_in_bits + 64;

        std::pmr::string const array_slice_name = format_debug_type_name(
            core_module,
            iris::Type_reference{ .data = type },
            debug_type_database,
            {},
            {}
        );

        llvm::DIType* array_slice_type = llvm_debug_builder.createStructType(
            &llvm_debug_scope,
            array_slice_name.data(),
            nullptr,
            0,
            size_in_bits,
            8*pointer_alignment.value(),
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );

        return array_slice_type;
    }

    std::uint64_t resolve_simd_lane_count(
        llvm::Type const& llvm_element_type,
        std::optional<std::uint64_t> const lane_count,
        Simd_target_info const& simd_target_info
    )
    {
        if (lane_count.has_value())
            return lane_count.value();

        std::uint64_t const element_bits = llvm_element_type.getScalarSizeInBits();
        if (element_bits == 0)
            return 1;

        return std::max<std::uint64_t>(simd_target_info.preferred_vector_bits / element_bits, 1);
    }

    llvm::FixedVectorType* create_simd_llvm_type(
        llvm::Type& llvm_element_type,
        std::optional<std::uint64_t> const lane_count,
        bool const is_mask,
        Simd_target_info const& simd_target_info
    )
    {
        std::uint64_t const resolved_lane_count = resolve_simd_lane_count(llvm_element_type, lane_count, simd_target_info);
        llvm::Type* const llvm_lane_type = is_mask ? llvm::Type::getInt1Ty(llvm_element_type.getContext()) : &llvm_element_type;
        return llvm::FixedVectorType::get(llvm_lane_type, static_cast<unsigned int>(resolved_lane_count));
    }

    llvm::DIType* simd_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Type_reference const& type,
        Debug_type_database const& debug_type_database
    )
    {
        std::optional<Type_reference> const element_type = get_simd_element_type(type);
        bool const is_mask = is_simd_mask_type_reference(type);

        llvm::DIType* const element_debug_type =
            is_mask ? llvm_debug_builder.createBasicType("Bool", 8, llvm::dwarf::DW_ATE_boolean) :
            element_type.has_value() ? type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, element_type.value(), debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();

        std::uint64_t const element_bits = element_debug_type != nullptr ? element_debug_type->getSizeInBits() : 0;
        std::optional<std::uint64_t> const lane_count = get_simd_lane_count(type);
        std::uint64_t const resolved_lane_count =
            lane_count.has_value() ? lane_count.value() :
            element_bits > 0 ? std::max<std::uint64_t>(debug_type_database.simd_target_info.preferred_vector_bits / element_bits, 1) :
            1;

        llvm::Metadata* const subscript = llvm_debug_builder.getOrCreateSubrange(0, static_cast<std::int64_t>(resolved_lane_count));
        std::uint64_t const size_in_bits = is_mask ? resolved_lane_count : resolved_lane_count * element_bits;

        return llvm_debug_builder.createVectorType(
            size_in_bits,
            0,
            element_debug_type,
            llvm_debug_builder.getOrCreateArray({ subscript })
        );
    }

    llvm::DIType* constant_array_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Constant_array_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        llvm::DIType* const element_type = 
            !type.value_type.empty() ?
            type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.value_type[0], debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();

        llvm::DICompositeType* const array_type = llvm_debug_builder.createArrayType(
            type.size,
            0,
            element_type,
            {}
        );

        return array_type;
    }

    llvm::DIType* fixed_capacity_array_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Fixed_capacity_array_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        llvm::DIType* const element_type =
            !type.value_type.empty() ?
            type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.value_type[0], debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();

        std::uint64_t const element_size_in_bits = element_type->getSizeInBits();
        std::uint32_t const element_alignment_in_bits = std::max(element_type->getAlignInBits(), 8u);
        std::uint64_t const values_size_in_bits = element_size_in_bits * type.capacity;

        std::array<llvm::Metadata*, 1> const subscripts
        {
            llvm_debug_builder.getOrCreateSubrange(0, static_cast<std::int64_t>(type.capacity))
        };

        llvm::DICompositeType* const values_type = llvm_debug_builder.createArrayType(
            values_size_in_bits,
            element_alignment_in_bits,
            element_type,
            llvm_debug_builder.getOrCreateArray(subscripts)
        );

        llvm::DIType* const length_type = llvm_debug_builder.createBasicType("Uint64", 64, llvm::dwarf::DW_ATE_unsigned);

        std::uint32_t const alignment_in_bits = std::max(element_alignment_in_bits, 64u);
        std::uint64_t const length_offset_in_bits = align_to(values_size_in_bits, 64);
        std::uint64_t const size_in_bits = align_to(length_offset_in_bits + 64, alignment_in_bits);

        std::array<llvm::Metadata*, 2> const elements
        {
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "values",
                nullptr,
                0,
                values_size_in_bits,
                element_alignment_in_bits,
                0,
                llvm::DINode::DIFlags::FlagZero,
                values_type
            ),
            llvm_debug_builder.createMemberType(
                &llvm_debug_scope,
                "length",
                nullptr,
                0,
                64,
                64,
                length_offset_in_bits,
                llvm::DINode::DIFlags::FlagZero,
                length_type
            )
        };

        std::pmr::string const debug_type_name = format_debug_type_name(
            core_module,
            iris::Type_reference{ .data = type },
            debug_type_database,
            {},
            {}
        );

        return llvm_debug_builder.createStructType(
            &llvm_debug_scope,
            debug_type_name.c_str(),
            nullptr,
            0,
            size_in_bits,
            alignment_in_bits,
            llvm::DINode::DIFlags::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );
    }

    static llvm::StructType* create_soa_array_llvm_type(
        llvm::LLVMContext& llvm_context
    )
    {
        if (llvm::StructType* const existing = llvm::StructType::getTypeByName(llvm_context, "__hl_soa_array"))
            return existing;
        
        llvm::Type* const byte_pointer_type = llvm::Type::getInt8Ty(llvm_context)->getPointerTo();
        return llvm::StructType::create({ byte_pointer_type }, "__hl_soa_array");
    }

    static llvm::StructType* create_soa_array_view_llvm_type(
        llvm::LLVMContext& llvm_context
    )
    {
        if (llvm::StructType* const existing = llvm::StructType::getTypeByName(llvm_context, "__hl_soa_array_view"))
            return existing;

        llvm::Type* const uint64_type = llvm::Type::getInt64Ty(llvm_context);
        llvm::Type* const byte_pointer_type = llvm::Type::getInt8Ty(llvm_context)->getPointerTo();
        return llvm::StructType::create({ uint64_type, uint64_type, uint64_type, byte_pointer_type }, "__hl_soa_array_view");
    }

    llvm::DIType* soa_array_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Soa_array_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        (void)llvm_debug_scope;

        llvm::DINamespace* const builtin_scope = debug_type_database.builtin_namespace;

        unsigned const pointer_size_in_bits = llvm_data_layout.getPointerSizeInBits();
        llvm::Align const pointer_alignment = llvm_data_layout.getPointerABIAlignment(0);

        std::pmr::string const byte_type_name = format_debug_primitive_type_name(Fundamental_type::Byte, {});
        llvm::DIType* const byte_type = llvm_debug_builder.createBasicType(byte_type_name.data(), 8, llvm::dwarf::DW_ATE_unsigned_char);
        llvm::DIType* const byte_pointer_type = llvm_debug_builder.createPointerType(byte_type, pointer_size_in_bits);

        std::array<llvm::Metadata*, 1> const elements
        {
            llvm_debug_builder.createMemberType(
                builtin_scope,
                "data",
                nullptr,
                0,
                pointer_size_in_bits,
                8 * pointer_alignment.value(),
                0,
                llvm::DINode::FlagZero,
                byte_pointer_type
            ),
        };

        std::pmr::string const soa_array_name = create_soa_array_debug_type_name(core_module, type, debug_type_database, {}, {});

        return llvm_debug_builder.createStructType(
            builtin_scope,
            soa_array_name.data(),
            nullptr,
            0,
            pointer_size_in_bits,
            8 * pointer_alignment.value(),
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );
    }

    llvm::DIType* soa_array_view_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Soa_array_view_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        (void)llvm_debug_scope;
        (void)debug_type_database;

        llvm::DINamespace* const builtin_scope = debug_type_database.builtin_namespace;

        unsigned const pointer_size_in_bits = llvm_data_layout.getPointerSizeInBits();
        llvm::Align const pointer_alignment = llvm_data_layout.getPointerABIAlignment(0);
        llvm::Align const uint64_alignment = llvm_data_layout.getABIIntegerTypeAlignment(64);

        std::pmr::string const uint64_type_name = format_debug_primitive_type_name(Integer_type{ .number_of_bits = 64, .is_signed = false }, {});
        llvm::DIType* const uint64_type = llvm_debug_builder.createBasicType(uint64_type_name.data(), 64, llvm::dwarf::DW_ATE_unsigned);

        std::pmr::string const byte_type_name = format_debug_primitive_type_name(Fundamental_type::Byte, {});
        llvm::DIType* const byte_type = llvm_debug_builder.createBasicType(byte_type_name.data(), 8, llvm::dwarf::DW_ATE_unsigned_char);
        llvm::DIType* const byte_pointer_type = llvm_debug_builder.createPointerType(byte_type, pointer_size_in_bits);

        std::uint64_t const uint64_alignment_in_bits = 8 * uint64_alignment.value();
        std::uint64_t const pointer_alignment_in_bits = 8 * pointer_alignment.value();

        std::uint64_t const start_index_offset_in_bits = align_to(0, uint64_alignment_in_bits);
        std::uint64_t const end_index_offset_in_bits = align_to(start_index_offset_in_bits + 64, uint64_alignment_in_bits);
        std::uint64_t const length_offset_in_bits = align_to(end_index_offset_in_bits + 64, uint64_alignment_in_bits);
        std::uint64_t const data_offset_in_bits = align_to(length_offset_in_bits + 64, pointer_alignment_in_bits);
        std::uint64_t const struct_alignment_in_bits = std::max(uint64_alignment_in_bits, pointer_alignment_in_bits);
        std::uint64_t const size_in_bits = align_to(data_offset_in_bits + pointer_size_in_bits, struct_alignment_in_bits);

        std::array<llvm::Metadata*, 4> const elements
        {
            llvm_debug_builder.createMemberType(
                builtin_scope,
                "start_index",
                nullptr,
                0,
                64,
                uint64_alignment_in_bits,
                start_index_offset_in_bits,
                llvm::DINode::FlagZero,
                uint64_type
            ),
            llvm_debug_builder.createMemberType(
                builtin_scope,
                "end_index",
                nullptr,
                0,
                64,
                uint64_alignment_in_bits,
                end_index_offset_in_bits,
                llvm::DINode::FlagZero,
                uint64_type
            ),
            llvm_debug_builder.createMemberType(
                builtin_scope,
                "length",
                nullptr,
                0,
                64,
                uint64_alignment_in_bits,
                length_offset_in_bits,
                llvm::DINode::FlagZero,
                uint64_type
            ),
            llvm_debug_builder.createMemberType(
                builtin_scope,
                "data",
                nullptr,
                0,
                pointer_size_in_bits,
                pointer_alignment_in_bits,
                data_offset_in_bits,
                llvm::DINode::FlagZero,
                byte_pointer_type
            ),
        };

        std::pmr::string const soa_array_view_name = create_soa_array_view_debug_type_name(core_module, type, debug_type_database, {}, {});

        return llvm_debug_builder.createStructType(
            builtin_scope,
            soa_array_view_name.data(),
            nullptr,
            0,
            size_in_bits,
            struct_alignment_in_bits,
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );
    }

    static std::string format_source_location(std::optional<Source_range> const& source_range)
    {
        if (!source_range.has_value())
            return "";
        return std::format(" (line {}, column {})", source_range->start.line, source_range->start.column);
    }

    llvm::Type* fundamental_type_to_llvm_type(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        Fundamental_type const type,
        Builtin_types const& builtin_types,
        std::optional<Source_range> const source_range = {}
    )
    {
        switch (type)
        {
        case Fundamental_type::Bool:
            return llvm::Type::getInt8Ty(llvm_context);
        case Fundamental_type::Byte:
            return llvm::Type::getInt8Ty(llvm_context);
        case Fundamental_type::Float16:
            return llvm::Type::getHalfTy(llvm_context);
        case Fundamental_type::Float32:
            return llvm::Type::getFloatTy(llvm_context);
        case Fundamental_type::Float64:
            return llvm::Type::getDoubleTy(llvm_context);
        case Fundamental_type::String_view:
            return builtin_types.string;
        case Fundamental_type::C_string:
            return llvm::PointerType::get(llvm_context, 0);
        case Fundamental_type::C_bool:
        case Fundamental_type::C_char:
        case Fundamental_type::C_schar:
        case Fundamental_type::C_uchar:
            return llvm_data_layout.getSmallestLegalIntType(llvm_context, 8);
        case Fundamental_type::C_short:
        case Fundamental_type::C_ushort:
            return llvm_data_layout.getSmallestLegalIntType(llvm_context, 16);
        case Fundamental_type::C_int:
        case Fundamental_type::C_uint:
        case Fundamental_type::C_long:
        case Fundamental_type::C_ulong:
            return llvm_data_layout.getSmallestLegalIntType(llvm_context, 32);
        case Fundamental_type::C_longlong:
        case Fundamental_type::C_ulonglong:
            return llvm_data_layout.getSmallestLegalIntType(llvm_context, 64);
        default:
            throw std::runtime_error{ std::format("fundamental_type_to_llvm_type: Not implemented.{}", format_source_location(source_range)) };
        }
    }

    llvm::DIType* fundamental_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        Fundamental_type const type,
        Debug_builtin_types const& debug_builtin_types,
        std::optional<Source_range> const source_range = {}
    )
    {
        std::pmr::string const type_name = format_debug_primitive_type_name(type, {});

        switch (type)
        {
        case Fundamental_type::Bool:
            return llvm_debug_builder.createBasicType(type_name.data(), 1, llvm::dwarf::DW_ATE_boolean);
        case Fundamental_type::Byte:
            return llvm_debug_builder.createBasicType(type_name.data(), 8, llvm::dwarf::DW_ATE_unsigned_char);
        case Fundamental_type::Float16:
            return llvm_debug_builder.createBasicType(type_name.data(), 16, llvm::dwarf::DW_ATE_float);
        case Fundamental_type::Float32:
            return llvm_debug_builder.createBasicType(type_name.data(), 32, llvm::dwarf::DW_ATE_float);
        case Fundamental_type::Float64:
            return llvm_debug_builder.createBasicType(type_name.data(), 64, llvm::dwarf::DW_ATE_float);
        case Fundamental_type::String_view:
            return debug_builtin_types.string;
        case Fundamental_type::C_string:
            return debug_builtin_types.c_string;
        case Fundamental_type::C_bool:
            return llvm_debug_builder.createBasicType(type_name.data(), 8, llvm::dwarf::DW_ATE_unsigned_char);
        case Fundamental_type::C_char:
            return llvm_debug_builder.createBasicType(type_name.data(), 8, llvm::dwarf::DW_ATE_signed_char);
        case Fundamental_type::C_schar:
            return llvm_debug_builder.createBasicType(type_name.data(), 8, llvm::dwarf::DW_ATE_signed_char);
        case Fundamental_type::C_uchar:
            return llvm_debug_builder.createBasicType(type_name.data(), 8, llvm::dwarf::DW_ATE_unsigned_char);
        case Fundamental_type::C_short:
            return llvm_debug_builder.createBasicType(type_name.data(), 16, llvm::dwarf::DW_ATE_signed);
        case Fundamental_type::C_ushort:
            return llvm_debug_builder.createBasicType(type_name.data(), 16, llvm::dwarf::DW_ATE_unsigned);
        case Fundamental_type::C_int:
            return llvm_debug_builder.createBasicType(type_name.data(), 32, llvm::dwarf::DW_ATE_signed);
        case Fundamental_type::C_uint:
            return llvm_debug_builder.createBasicType(type_name.data(), 32, llvm::dwarf::DW_ATE_unsigned);
        case Fundamental_type::C_long:
            return llvm_debug_builder.createBasicType(type_name.data(), 32, llvm::dwarf::DW_ATE_signed);
        case Fundamental_type::C_ulong:
            return llvm_debug_builder.createBasicType(type_name.data(), 32, llvm::dwarf::DW_ATE_unsigned);
        case Fundamental_type::C_longlong:
            return llvm_debug_builder.createBasicType(type_name.data(), 64, llvm::dwarf::DW_ATE_signed);
        case Fundamental_type::C_ulonglong:
            return llvm_debug_builder.createBasicType(type_name.data(), 64, llvm::dwarf::DW_ATE_unsigned);
        case Fundamental_type::C_longdouble:
            return llvm_debug_builder.createBasicType(type_name.data(), 128, llvm::dwarf::DW_ATE_float);
        default:
            throw std::runtime_error{ std::format("fundamental_type_to_llvm_debug_type: Not implemented.{}", format_source_location(source_range)) };
        }
    }

    llvm::StructType* create_lambda_llvm_type(
        llvm::LLVMContext& llvm_context
    )
    {
        llvm::Type* const pointer_type = llvm::PointerType::get(llvm_context, 0);
        return llvm::StructType::get(llvm_context, { pointer_type, pointer_type });
    }

    llvm::DIType* lambda_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Lambda_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        unsigned const pointer_size_in_bits = llvm_data_layout.getPointerSizeInBits();
        llvm::Align const pointer_alignment = llvm_data_layout.getPointerABIAlignment(0);

        llvm::DIType* const void_pointer_type = llvm_debug_builder.createPointerType(create_void_type(llvm_debug_builder), pointer_size_in_bits);

        std::array<llvm::Metadata*, 2> const elements
        {
            llvm_debug_builder.createMemberType(&llvm_debug_scope, "function_pointer", nullptr, 0, pointer_size_in_bits, pointer_alignment.value() * 8, 0, llvm::DINode::FlagZero, void_pointer_type),
            llvm_debug_builder.createMemberType(&llvm_debug_scope, "user_data", nullptr, 0, pointer_size_in_bits, pointer_alignment.value() * 8, pointer_size_in_bits, llvm::DINode::FlagZero, void_pointer_type),
        };

        return llvm_debug_builder.createStructType(
            &llvm_debug_scope,
            "lambda",
            nullptr,
            0,
            2 * pointer_size_in_bits,
            pointer_alignment.value() * 8,
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );
    }

    llvm::DIType* function_pointer_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Function_pointer_type const& type,
        Debug_type_database const& debug_type_database
    )
    {
        std::pmr::vector<llvm::Metadata*> parameter_types;
        parameter_types.reserve(1+type.type.input_parameter_types.size());

        // TODO handle multiple return types
        assert(type.type.output_parameter_types.size() <= 1);

        llvm::DIType* const return_type = 
            !type.type.output_parameter_types.empty() ?
            type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.type.output_parameter_types[0], debug_type_database) :
            llvm_debug_builder.createUnspecifiedParameter();
        parameter_types.push_back(return_type);

        for (std::size_t index = 0; index < type.type.input_parameter_types.size(); ++index)
        {
            llvm::DIType* const input_parameter_type = 
                type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.type.input_parameter_types[index], debug_type_database);
            parameter_types.push_back(input_parameter_type);
        }

        llvm::DISubroutineType* const subroutine_type = llvm_debug_builder.createSubroutineType(
            llvm_debug_builder.getOrCreateTypeArray(parameter_types)
        );

        llvm::DIDerivedType* const function_pointer_type = llvm_debug_builder.createPointerType(
            subroutine_type,
            64,
            0,
            std::nullopt,
            llvm::StringRef("function pointer")
        );

        return function_pointer_type;
    }

    llvm::Type* integer_type_to_llvm_type(
        llvm::LLVMContext& llvm_context,
        Integer_type const type
    )
    {
        return llvm::Type::getIntNTy(llvm_context, type.number_of_bits);
    }

    llvm::DIType* integer_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        Integer_type const type
    )
    {
        std::pmr::string const name = format_debug_primitive_type_name(type, {});
        unsigned const encoding = type.is_signed ? llvm::dwarf::DW_ATE_signed : llvm::dwarf::DW_ATE_unsigned;
        return llvm_debug_builder.createBasicType(name.data(), type.number_of_bits, encoding);
    }

    llvm::DIType* decimal_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        Decimal_type const type
    )
    {
        llvm::DINamespace* const scope = llvm_debug_builder.createNameSpace(nullptr, "h", false);

        std::uint32_t const bits = type.scale <= 6 ? 32 : 64;
        std::string const name = std::format("iris::Decimal{}", type.scale);
        llvm::DIType* const storage_type = llvm_debug_builder.createBasicType(std::format("{}_storage", name), bits, llvm::dwarf::DW_ATE_signed);

        std::array<llvm::Metadata*, 1> const elements
        {
            llvm_debug_builder.createMemberType(
                scope,
                "raw",
                nullptr,
                0,
                bits,
                bits,
                0,
                llvm::DINode::FlagZero,
                storage_type
            )
        };

        llvm::DIType* decimal_type = llvm_debug_builder.createStructType(
            scope,
            name,
            nullptr,
            0,
            bits,
            bits,
            llvm::DINode::FlagZero,
            nullptr,
            llvm_debug_builder.getOrCreateArray(elements)
        );

        return decimal_type;
    }

    llvm::DIType* pointer_type_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Pointer_type const type,
        Debug_type_database const& debug_type_database
    )
    {
        llvm::DIType* const pointed_type = !type.element_type.empty() ? type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type.element_type[0], debug_type_database) : create_void_type(llvm_debug_builder);
        return llvm_debug_builder.createPointerType(pointed_type, llvm_data_layout.getPointerSizeInBits());
    }

    llvm::Type* type_reference_to_llvm_type(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        Type_reference const& type_reference,
        Type_database const& type_database
    )
    {
        if (std::holds_alternative<Array_slice_type>(type_reference.data) || iris::is_string_view_type_reference(type_reference))
        {
            LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at("iris.builtin");
            auto const location = llvm_type_map.find("Generic_array_slice");
            if (location == llvm_type_map.end())
                throw std::runtime_error{ std::format("Could not find Generic_array_slice LLVM type!{}", format_source_location(type_reference.source_range)) };

            llvm::Type* const llvm_type = location->second;
            return llvm_type;
        }
        else if (std::holds_alternative<Optional_type>(type_reference.data))
        {
            Optional_type const& data = std::get<Optional_type>(type_reference.data);

            if (iris::is_optional_represented_as_pointer(type_reference))
                return llvm::PointerType::get(llvm_context, 0);

            std::pmr::string const record_name = iris::mangle_optional_type_name(data.value_type);

            LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at("iris.builtin");
            auto const location = llvm_type_map.find(record_name);
            if (location == llvm_type_map.end())
                throw std::runtime_error{ std::format("Could not find {} LLVM type!{}", record_name, format_source_location(type_reference.source_range)) };

            return location->second;
        }
        else if (std::holds_alternative<Fixed_capacity_array_type>(type_reference.data))
        {
            Fixed_capacity_array_type const& data = std::get<Fixed_capacity_array_type>(type_reference.data);
            std::pmr::string const record_name = iris::mangle_fixed_capacity_array_type_name(data.value_type, data.capacity);

            LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at("iris.builtin");
            auto const location = llvm_type_map.find(record_name);
            if (location == llvm_type_map.end())
                throw std::runtime_error{ std::format("Could not find {} LLVM type!{}", record_name, format_source_location(type_reference.source_range)) };

            return location->second;
        }
        else if (std::holds_alternative<Builtin_type_reference>(type_reference.data))
        {
            // Builtin_type_reference const& data = std::get<Builtin_type_reference>(type_reference.data);
            throw std::runtime_error{ std::format("type_reference_to_llvm_type builtin type not implemented.{}", format_source_location(type_reference.source_range)) };
        }
        else if (std::holds_alternative<Constant_array_type>(type_reference.data))
        {
            Constant_array_type const& data = std::get<Constant_array_type>(type_reference.data);
            llvm::Type* const llvm_element_type = type_reference_to_llvm_type(llvm_context, llvm_data_layout, data.value_type, type_database);
            llvm::ArrayType* const llvm_array_type = llvm::ArrayType::get(llvm_element_type, data.size);
            return llvm_array_type;
        }
        else if (std::holds_alternative<Simd_type>(type_reference.data) || std::holds_alternative<Simd_mask_type>(type_reference.data))
        {
            std::optional<Type_reference> const element_type = get_simd_element_type(type_reference);
            if (!element_type.has_value())
                throw std::runtime_error{ std::format("Simd type without element type.{}", format_source_location(type_reference.source_range)) };

            llvm::Type* const llvm_element_type = type_reference_to_llvm_type(llvm_context, llvm_data_layout, element_type.value(), type_database);
            return create_simd_llvm_type(*llvm_element_type, get_simd_lane_count(type_reference), is_simd_mask_type_reference(type_reference), type_database.simd_target_info);
        }
        else if (std::holds_alternative<Soa_array_type>(type_reference.data))
        {
            return create_soa_array_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Soa_array_view_type>(type_reference.data))
        {
            return create_soa_array_view_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& data = std::get<Custom_type_reference>(type_reference.data);
            std::string_view const module_name = data.module_reference.name;

            LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at(module_name.data());
            auto const location = llvm_type_map.find(data.name);
            if (location == llvm_type_map.end())
            {
                throw Compile_error
                {
                    std::format("Could not find the LLVM type of '{}.{}'.", module_name, data.name),
                    type_reference.source_range.has_value() ? std::optional<Source_position>{ type_reference.source_range->start } : std::nullopt
                };
            }

            llvm::Type* const llvm_type = location->second;
            return llvm_type;
        }
        else if (std::holds_alternative<Fundamental_type>(type_reference.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type_reference.data);
            return fundamental_type_to_llvm_type(llvm_context, llvm_data_layout, data, type_database.builtin, type_reference.source_range);
        }
        else if (std::holds_alternative<Function_pointer_type>(type_reference.data))
        {
            return llvm::PointerType::get(llvm_context, 0);
        }
        else if (std::holds_alternative<Lambda_type>(type_reference.data))
        {
            return create_lambda_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Integer_type>(type_reference.data))
        {
            Integer_type const& data = std::get<Integer_type>(type_reference.data);
            return integer_type_to_llvm_type(llvm_context, data);
        }
        else if (std::holds_alternative<Decimal_type>(type_reference.data))
        {
            Decimal_type const& data = std::get<Decimal_type>(type_reference.data);
            std::uint32_t const bits = data.scale <= 6 ? 32 : 64;
            return llvm::Type::getIntNTy(llvm_context, bits);
        }
        else if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            // LLVM pointers are opaque, so the type pointed to is not needed.
            return llvm::PointerType::get(llvm_context, 0);
        }
        else if (std::holds_alternative<Null_pointer_type>(type_reference.data))
        {
            return llvm::PointerType::get(llvm_context, 0);
        }

        throw std::runtime_error{ std::format("type_reference_to_llvm_type: Not implemented.{}", format_source_location(type_reference.source_range)) };
    }

    // LLVM pointers are opaque, so the pointee is never converted: it may be a forward-declared C
    // struct, such as SDL_Thread, that has no LLVM type.
    static llvm::Type* pointer_type_to_llvm_type_on_demand(
        llvm::LLVMContext& llvm_context
    )
    {
        return llvm::PointerType::get(llvm_context, 0);
    }

    llvm::Type* type_reference_to_llvm_type_on_demand(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        Type_reference const& type_reference,
        Declaration_database const& declaration_database,
        Clang_context const& clang_context,
        Simd_target_info const& simd_target_info
    )
    {
        if (std::holds_alternative<Array_slice_type>(type_reference.data) || iris::is_string_view_type_reference(type_reference))
        {
            llvm::Type* const byte_pointer_type = llvm::Type::getInt8Ty(llvm_context)->getPointerTo();
            llvm::Type* const uint64_type = llvm::Type::getInt64Ty(llvm_context);
            return llvm::StructType::create({ byte_pointer_type, uint64_type }, "__hl_array_slice");
        }
        else if (std::holds_alternative<Optional_type>(type_reference.data))
        {
            Optional_type const& data = std::get<Optional_type>(type_reference.data);

            if (iris::is_optional_represented_as_pointer(type_reference))
                return llvm::PointerType::get(llvm_context, 0);

            llvm::Type* const bool_llvm_type = llvm::Type::getInt8Ty(llvm_context);

            llvm::Type* const value_llvm_type = !data.value_type.empty()
                ? type_reference_to_llvm_type_on_demand(llvm_context, llvm_data_layout, data.value_type[0], declaration_database, clang_context, simd_target_info)
                : bool_llvm_type;

            return llvm::StructType::create({ value_llvm_type, bool_llvm_type }, "__hl_optional");
        }
        else if (std::holds_alternative<Fixed_capacity_array_type>(type_reference.data))
        {
            Fixed_capacity_array_type const& data = std::get<Fixed_capacity_array_type>(type_reference.data);
            llvm::Type* const llvm_element_type = type_reference_to_llvm_type_on_demand(llvm_context, llvm_data_layout, data.value_type, declaration_database, clang_context, simd_target_info);
            llvm::Type* const uint64_type = llvm::Type::getInt64Ty(llvm_context);
            return llvm::StructType::create({ llvm::ArrayType::get(llvm_element_type, data.capacity), uint64_type }, "__hl_fixed_capacity_array");
        }
        else if (std::holds_alternative<Builtin_type_reference>(type_reference.data))
        {
            throw std::runtime_error{ std::format("Builtin_type_reference on-demand conversion is not implemented.{}", format_source_location(type_reference.source_range)) };
        }
        else if (std::holds_alternative<Constant_array_type>(type_reference.data))
        {
            Constant_array_type const& data = std::get<Constant_array_type>(type_reference.data);
            llvm::Type* const llvm_element_type = type_reference_to_llvm_type_on_demand(llvm_context, llvm_data_layout, data.value_type, declaration_database, clang_context, simd_target_info);
            return llvm::ArrayType::get(llvm_element_type, data.size);
        }
        else if (std::holds_alternative<Simd_type>(type_reference.data) || std::holds_alternative<Simd_mask_type>(type_reference.data))
        {
            std::optional<Type_reference> const element_type = get_simd_element_type(type_reference);
            if (!element_type.has_value())
                throw std::runtime_error{ std::format("Simd type without element type.{}", format_source_location(type_reference.source_range)) };

            llvm::Type* const llvm_element_type = type_reference_to_llvm_type_on_demand(llvm_context, llvm_data_layout, element_type.value(), declaration_database, clang_context, simd_target_info);
            return create_simd_llvm_type(*llvm_element_type, get_simd_lane_count(type_reference), is_simd_mask_type_reference(type_reference), simd_target_info);
        }
        else if (std::holds_alternative<Soa_array_type>(type_reference.data))
        {
            return create_soa_array_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Soa_array_view_type>(type_reference.data))
        {
            return create_soa_array_view_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& data = std::get<Custom_type_reference>(type_reference.data);
            std::string_view const module_name = data.module_reference.name;
            return convert_type_on_demand(clang_context, declaration_database, module_name, data.name);
        }
        else if (std::holds_alternative<Fundamental_type>(type_reference.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type_reference.data);
            Builtin_types const builtin_types = create_builtin_types(llvm_context);
            return fundamental_type_to_llvm_type(llvm_context, llvm_data_layout, data, builtin_types, type_reference.source_range);
        }
        else if (std::holds_alternative<Function_pointer_type>(type_reference.data))
        {
            return llvm::PointerType::get(llvm_context, 0);
        }
        else if (std::holds_alternative<Lambda_type>(type_reference.data))
        {
            return create_lambda_llvm_type(llvm_context);
        }
        else if (std::holds_alternative<Integer_type>(type_reference.data))
        {
            Integer_type const& data = std::get<Integer_type>(type_reference.data);
            return integer_type_to_llvm_type(llvm_context, data);
        }
        else if (std::holds_alternative<Decimal_type>(type_reference.data))
        {
            Decimal_type const& data = std::get<Decimal_type>(type_reference.data);
            std::uint32_t const bits = data.scale <= 6 ? 32 : 64;
            return llvm::Type::getIntNTy(llvm_context, bits);
        }
        else if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            return pointer_type_to_llvm_type_on_demand(llvm_context);
        }
        else if (std::holds_alternative<Null_pointer_type>(type_reference.data))
        {
            return llvm::PointerType::get(llvm_context, 0);
        }
        else if (std::holds_alternative<Type_instance>(type_reference.data))
        {
            Type_instance const& data = std::get<Type_instance>(type_reference.data);
            return convert_type_instance_on_demand(clang_context, declaration_database, data);
        }

        throw std::runtime_error{ std::format("type_reference_to_llvm_type_on_demand: Not implemented.{}", format_source_location(type_reference.source_range)) };
    }

    llvm::Type* type_reference_to_llvm_type(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        std::span<Type_reference const> const type_reference,
        Type_database const& type_database
    )
    {
        if (type_reference.empty())
            return llvm::Type::getVoidTy(llvm_context);

        return type_reference_to_llvm_type(llvm_context, llvm_data_layout, type_reference[0], type_database);
    }

    llvm::Type* type_reference_to_llvm_type_on_demand(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        std::span<Type_reference const> const type_reference,
        Declaration_database const& declaration_database,
        Clang_context const& clang_context,
        Simd_target_info const& simd_target_info
    )
    {
        if (type_reference.empty())
            return llvm::Type::getVoidTy(llvm_context);

        return type_reference_to_llvm_type_on_demand(llvm_context, llvm_data_layout, type_reference[0], declaration_database, clang_context, simd_target_info);
    }

    std::pmr::vector<llvm::Type*> type_references_to_llvm_types(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        std::span<Type_reference const> const type_references,
        Type_database const& type_database,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<llvm::Type*> output{ output_allocator };
        output.resize(type_references.size());

        std::transform(
            type_references.begin(),
            type_references.end(),
            output.begin(),
            [&](Type_reference const& type_reference) -> llvm::Type* { return type_reference_to_llvm_type(llvm_context, llvm_data_layout, type_reference, type_database); }
        );

        return output;
    }

    llvm::DIType* type_reference_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        Type_reference const& type_reference,
        Debug_type_database const& debug_type_database
    )
    {
        if (std::holds_alternative<Array_slice_type>(type_reference.data))
        {
            Array_slice_type const& data = std::get<Array_slice_type>(type_reference.data);
            return array_slice_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        if (std::holds_alternative<Optional_type>(type_reference.data))
        {
            Optional_type const& data = std::get<Optional_type>(type_reference.data);
            return optional_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        if (std::holds_alternative<Fixed_capacity_array_type>(type_reference.data))
        {
            Fixed_capacity_array_type const& data = std::get<Fixed_capacity_array_type>(type_reference.data);
            return fixed_capacity_array_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        if (std::holds_alternative<Builtin_type_reference>(type_reference.data))
        {
            // Builtin_type_reference const& data = std::get<Builtin_type_reference>(type_reference.data);
            throw std::runtime_error{ std::format("type_reference_to_llvm_debug_type builtin type not implemented.{}", format_source_location(type_reference.source_range)) };
        }
        else if (std::holds_alternative<Constant_array_type>(type_reference.data))
        {
            Constant_array_type const& data = std::get<Constant_array_type>(type_reference.data);
            return constant_array_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Simd_type>(type_reference.data) || std::holds_alternative<Simd_mask_type>(type_reference.data))
        {
            return simd_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type_reference, debug_type_database);
        }
        else if (std::holds_alternative<Soa_array_type>(type_reference.data))
        {
            Soa_array_type const& data = std::get<Soa_array_type>(type_reference.data);
            return soa_array_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Soa_array_view_type>(type_reference.data))
        {
            Soa_array_view_type const& data = std::get<Soa_array_view_type>(type_reference.data);
            return soa_array_view_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& data = std::get<Custom_type_reference>(type_reference.data);
            std::string_view const module_name = data.module_reference.name;
            LLVM_debug_type_map const& llvm_debug_type_map = debug_type_database.name_to_llvm_debug_type.at(module_name.data());

            auto const location = llvm_debug_type_map.find(data.name);
            if (location == llvm_debug_type_map.end())
                return llvm_debug_builder.createBasicType("__hl_opaque_handle", 64, llvm::dwarf::DW_ATE_unsigned);

            llvm::DIType* const llvm_debug_type = location->second;
            return llvm_debug_type;
        }
        else if (std::holds_alternative<Fundamental_type>(type_reference.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type_reference.data);
            return fundamental_type_to_llvm_debug_type(llvm_debug_builder, data, debug_type_database.builtin, type_reference.source_range);
        }
        else if (std::holds_alternative<Function_pointer_type>(type_reference.data))
        {
            Function_pointer_type const& data = std::get<Function_pointer_type>(type_reference.data);
            return function_pointer_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Lambda_type>(type_reference.data))
        {
            Lambda_type const& data = std::get<Lambda_type>(type_reference.data);
            return lambda_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Integer_type>(type_reference.data))
        {
            Integer_type const& data = std::get<Integer_type>(type_reference.data);
            return integer_type_to_llvm_debug_type(llvm_debug_builder, data);
        }
        else if (std::holds_alternative<Decimal_type>(type_reference.data))
        {
            Decimal_type const& data = std::get<Decimal_type>(type_reference.data);
            return decimal_type_to_llvm_debug_type(llvm_debug_builder, data);
        }
        else if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            Pointer_type const& data = std::get<Pointer_type>(type_reference.data);
            return pointer_type_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, data, debug_type_database);
        }
        else if (std::holds_alternative<Null_pointer_type>(type_reference.data))
        {
            return llvm_debug_builder.createPointerType(create_void_type(llvm_debug_builder), llvm_data_layout.getPointerSizeInBits());
        }

        throw std::runtime_error{ std::format("type_reference_to_llvm_debug_type: Not implemented.{}", format_source_location(type_reference.source_range)) };
    }

    llvm::DIType* type_reference_to_llvm_debug_type(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        std::span<Type_reference const> const type_reference,
        Debug_type_database const& debug_type_database
    )
    {
        if (type_reference.empty())
            return create_void_type(llvm_debug_builder);

        return type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type_reference[0], debug_type_database);
    }

    std::pmr::vector<llvm::DIType*> type_references_to_llvm_debug_types(
        llvm::DIBuilder& llvm_debug_builder,
        llvm::DIScope& llvm_debug_scope,
        llvm::DataLayout const& llvm_data_layout,
        iris::Module const& core_module,
        std::span<Type_reference const> const type_references,
        Debug_type_database const& debug_type_database,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<llvm::DIType*> output{ output_allocator };
        output.resize(type_references.size());

        std::transform(
            type_references.begin(),
            type_references.end(),
            output.begin(),
            [&](Type_reference const& type_reference) -> llvm::DIType* { return type_reference_to_llvm_debug_type(llvm_debug_builder, llvm_debug_scope, llvm_data_layout, core_module, type_reference, debug_type_database); }
        );

        return output;
    }

    Struct_layout calculate_struct_layout(
        llvm::DataLayout const& llvm_data_layout,
        Type_database const& type_database,
        std::string_view const module_name,
        std::string_view const struct_name
    )
    {
        LLVM_type_map const& llvm_type_map = type_database.name_to_llvm_type.at(module_name.data());
        auto const llvm_type_location = llvm_type_map.find(struct_name.data());
        if (llvm_type_location == llvm_type_map.end())
            iris::common::print_message_and_exit(std::format("Could not calculate struct layout of '{}.{}'. Could not find it!", module_name, struct_name));

        llvm::Type* const llvm_type = llvm_type_location->second;
        if (llvm_type == nullptr)
            iris::common::print_message_and_exit(std::format("Could not calculate struct layout of '{}.{}'. llvm::Type is null!", module_name, struct_name));

        if (!llvm::StructType::classof(llvm_type))
            iris::common::print_message_and_exit(std::format("Could not calculate struct layout of '{}.{}'. llvm::Type is not llvm::StructType!", module_name, struct_name));


        llvm::StructType* const llvm_struct_type = static_cast<llvm::StructType*>(llvm_type);
        llvm::StructLayout const* const llvm_struct_layout = llvm_data_layout.getStructLayout(llvm_struct_type);

        std::uint64_t const struct_size = llvm_struct_layout->getSizeInBytes();
        std::uint64_t const struct_alignment = llvm_struct_layout->getAlignment().value();

        std::pmr::vector<Struct_member_layout> members;
        members.reserve(llvm_struct_type->getNumElements());

        for (unsigned index = 0; index < llvm_struct_type->getNumElements(); ++index)
        {
            std::uint64_t const member_offset = llvm_struct_layout->getElementOffset(index);

            llvm::Type* const member_type = llvm_struct_type->getElementType(index);
            std::uint64_t const member_size = llvm_data_layout.getTypeStoreSize(member_type);
            std::uint64_t const member_alignment = llvm_data_layout.getABITypeAlign(member_type).value();

            members.push_back(
                {
                    .offset = member_offset,
                    .size = member_size,
                    .alignment = member_alignment
                }
            );
        }

        return
        {
            .size = struct_size,
            .alignment = struct_alignment,
            .members = std::move(members)
        };
    }

    Soa_layout calculate_soa_layout(
        llvm::DataLayout const& llvm_data_layout,
        Type_database const& type_database,
        std::string_view const module_name,
        std::string_view const struct_name,
        std::uint64_t const array_length
    )
    {
        Struct_layout const struct_layout = calculate_struct_layout(
            llvm_data_layout,
            type_database,
            module_name,
            struct_name
        );

        std::pmr::vector<Soa_member_layout> members;
        members.reserve(struct_layout.members.size());

        std::uint64_t current_offset = 0;
        std::uint64_t max_alignment = 1;

        for (Struct_member_layout const& member : struct_layout.members)
        {
            current_offset = align_to(current_offset, member.alignment);
            max_alignment = std::max(max_alignment, member.alignment);

            std::uint64_t const block_size = member.size * array_length;
            members.push_back(
                Soa_member_layout
                {
                    .block_offset = current_offset,
                    .block_size = block_size,
                    .element_size = member.size,
                    .element_alignment = member.alignment,
                }
            );

            current_offset += block_size;
        }

        return
        {
            .size = align_to(current_offset, max_alignment),
            .alignment = max_alignment,
            .members = std::move(members)
        };
    }

    llvm::FunctionType* create_llvm_function_type(
        llvm::LLVMContext& llvm_context,
        llvm::DataLayout const& llvm_data_layout,
        std::span<Type_reference const> const input_parameter_types,
        std::span<Type_reference const> const output_parameter_types,
        bool const is_var_arg,
        Type_database const& type_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<llvm::Type*> const llvm_input_parameter_types = type_references_to_llvm_types(llvm_context, llvm_data_layout, input_parameter_types, type_database, temporaries_allocator);
        std::pmr::vector<llvm::Type*> const llvm_output_parameter_types = type_references_to_llvm_types(llvm_context, llvm_data_layout, output_parameter_types, type_database, temporaries_allocator);

        llvm::Type* llvm_return_type = [&]() -> llvm::Type*
        {
            if (llvm_output_parameter_types.size() == 0)
                return llvm::Type::getVoidTy(llvm_context);

            if (llvm_output_parameter_types.size() == 1)
                return llvm_output_parameter_types.front();

            return llvm::StructType::create(llvm_output_parameter_types);
        }();

        return llvm::FunctionType::get(llvm_return_type, llvm_input_parameter_types, is_var_arg);
    }
}
