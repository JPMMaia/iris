module;

#include <charconv>

module iris.core.types;

import std;

import iris.common;
import iris.core;

namespace iris
{
    Type_reference create_array_slice_type_reference(std::pmr::vector<Type_reference> element_type, bool const is_mutable)
    {
        return
        {
            .data = iris::Array_slice_type
            {
                .element_type = std::move(element_type),
                .is_mutable = is_mutable,
            }
        };
    }

    bool is_array_slice_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Array_slice_type>(type.data);
    }

    Type_reference create_string_view_type_reference()
    {
        return create_fundamental_type_type_reference(Fundamental_type::String_view);
    }

    bool is_string_view_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Fundamental_type>(type.data) && std::get<Fundamental_type>(type.data) == Fundamental_type::String_view;
    }

    Type_reference create_string_view_array_slice_type_reference()
    {
        return create_array_slice_type_reference({ create_fundamental_type_type_reference(Fundamental_type::C_char) }, false);
    }

    Type_reference create_optional_type_reference(std::pmr::vector<Type_reference> value_type)
    {
        return
        {
            .data = iris::Optional_type
            {
                .value_type = std::move(value_type),
            }
        };
    }

    bool is_optional_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Optional_type>(type.data);
    }

    std::optional<Type_reference> get_optional_value_type(Type_reference const& type)
    {
        if (!std::holds_alternative<Optional_type>(type.data))
            return std::nullopt;

        Optional_type const& optional_type = std::get<Optional_type>(type.data);
        if (optional_type.value_type.empty())
            return std::nullopt;

        return optional_type.value_type.front();
    }

    bool is_optional_represented_as_pointer(Type_reference const& type)
    {
        std::optional<Type_reference> const value_type = get_optional_value_type(type);
        return value_type.has_value() && (is_pointer(value_type.value()) || is_c_string_type_reference(value_type.value()));
    }

    Type_reference create_bool_type_reference()
    {
        return create_fundamental_type_type_reference(Fundamental_type::Bool);
    }

    bool is_bool(Type_reference const& type)
    {
        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            return data == Fundamental_type::Bool;
        }

        return false;
    }

    bool is_c_bool(Type_reference const& type)
    {
        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            return data == Fundamental_type::C_bool;
        }

        return false;
    }


    Type_reference create_builtin_type_reference(std::pmr::string value)
    {
        return Type_reference
        {
            .data = Builtin_type_reference
            {
                .value = std::move(value),
            }
        }; 
    }

    bool is_builtin_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Builtin_type_reference>(type.data);
    }


    Type_reference create_constant_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t size)
    {
        return Type_reference
        {
            .data = Constant_array_type
            {
                .value_type = std::move(value_type),
                .size = size,
            }
        }; 
    }

    std::uint64_t get_constant_array_type_size(Type_reference const& type_reference)
    {
        return std::get<Constant_array_type>(type_reference.data).size;
    }

    bool is_constant_array_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Constant_array_type>(type.data);
    }

    Type_reference create_fixed_capacity_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t const capacity)
    {
        return Type_reference
        {
            .data = Fixed_capacity_array_type
            {
                .value_type = std::move(value_type),
                .capacity = capacity,
            }
        };
    }

    bool is_fixed_capacity_array_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Fixed_capacity_array_type>(type.data);
    }

    std::optional<Type_reference> get_fixed_capacity_array_value_type(Type_reference const& type)
    {
        if (!std::holds_alternative<Fixed_capacity_array_type>(type.data))
            return std::nullopt;

        Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<Fixed_capacity_array_type>(type.data);
        if (fixed_capacity_array_type.value_type.empty())
            return std::nullopt;

        return fixed_capacity_array_type.value_type.front();
    }

    std::uint64_t get_fixed_capacity_array_capacity(Type_reference const& type)
    {
        return std::get<Fixed_capacity_array_type>(type.data).capacity;
    }

    std::optional<std::string_view> get_fixed_capacity_array_method_builtin_name(std::string_view const member_name)
    {
        if (member_name == "push")
            return "fixed_capacity_array_push";
        if (member_name == "pop")
            return "fixed_capacity_array_pop";
        if (member_name == "clear")
            return "fixed_capacity_array_clear";
        return std::nullopt;
    }

    Type_reference create_simd_type_reference(std::pmr::vector<Type_reference> element_type, std::optional<std::uint64_t> const lane_count)
    {
        return Type_reference
        {
            .data = Simd_type
            {
                .element_type = std::move(element_type),
                .lane_count = lane_count,
            }
        };
    }

    Type_reference create_simd_mask_type_reference(std::pmr::vector<Type_reference> element_type, std::optional<std::uint64_t> const lane_count)
    {
        return Type_reference
        {
            .data = Simd_mask_type
            {
                .element_type = std::move(element_type),
                .lane_count = lane_count,
            }
        };
    }

    bool is_simd_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Simd_type>(type.data);
    }

    bool is_simd_mask_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Simd_mask_type>(type.data);
    }

    std::optional<Type_reference> get_simd_element_type(Type_reference const& type)
    {
        std::pmr::vector<Type_reference> const* element_type = nullptr;
        if (std::holds_alternative<Simd_type>(type.data))
            element_type = &std::get<Simd_type>(type.data).element_type;
        else if (std::holds_alternative<Simd_mask_type>(type.data))
            element_type = &std::get<Simd_mask_type>(type.data).element_type;

        if (element_type == nullptr || element_type->empty())
            return std::nullopt;

        return element_type->front();
    }

    std::optional<std::uint64_t> get_simd_lane_count(Type_reference const& type)
    {
        if (std::holds_alternative<Simd_type>(type.data))
            return std::get<Simd_type>(type.data).lane_count;
        if (std::holds_alternative<Simd_mask_type>(type.data))
            return std::get<Simd_mask_type>(type.data).lane_count;
        return std::nullopt;
    }

    Type_reference create_simd_mask_type_reference_for(Type_reference const& simd_type)
    {
        Simd_type const& data = std::get<Simd_type>(simd_type.data);
        return create_simd_mask_type_reference(data.element_type, data.lane_count);
    }

    Type_reference create_simd_type_reference_for(Type_reference const& simd_mask_type)
    {
        Simd_mask_type const& data = std::get<Simd_mask_type>(simd_mask_type.data);
        return create_simd_type_reference(data.element_type, data.lane_count);
    }

    bool is_valid_simd_element_type(Type_reference const& type)
    {
        if (is_floating_point(type))
            return true;

        if (std::holds_alternative<Integer_type>(type.data))
        {
            std::uint32_t const number_of_bits = std::get<Integer_type>(type.data).number_of_bits;
            return number_of_bits == 8 || number_of_bits == 16 || number_of_bits == 32 || number_of_bits == 64;
        }

        return false;
    }

    bool is_valid_simd_lane_count(std::uint64_t const lane_count)
    {
        return lane_count >= 1 && lane_count <= 64 && std::has_single_bit(lane_count);
    }

    namespace
    {
        enum class Simd_deduction
        {
            // The lane type is deduced from a scalar argument, the width is native.
            From_scalar,
            // The lane type is deduced from an Array_slice argument, the width is native.
            From_slice,
            // Lane type and width come from a Simd argument.
            From_simd,
            // Lane type and width come from a Simd_mask argument.
            From_simd_mask,
            // Nothing to deduce from: type arguments are required.
            None,
        };

        struct Simd_builtin_description
        {
            Simd_deduction deduction;
            std::size_t deduction_argument_index;
            std::size_t argument_count;
        };

        std::optional<Simd_builtin_description> get_simd_builtin_description(std::string_view const name)
        {
            if (name == "simd_splat")
                return Simd_builtin_description{ Simd_deduction::From_scalar, 0, 1 };
            if (name == "simd_load" || name == "simd_load_aligned")
                return Simd_builtin_description{ Simd_deduction::From_slice, 0, 2 };
            if (name == "simd_load_masked")
                return Simd_builtin_description{ Simd_deduction::From_slice, 0, 4 };
            if (name == "simd_store" || name == "simd_store_aligned")
                return Simd_builtin_description{ Simd_deduction::From_simd, 2, 3 };
            if (name == "simd_store_masked")
                return Simd_builtin_description{ Simd_deduction::From_simd, 2, 4 };
            if (name == "simd_select")
                return Simd_builtin_description{ Simd_deduction::From_simd, 1, 3 };
            if (name == "simd_any" || name == "simd_all")
                return Simd_builtin_description{ Simd_deduction::From_simd_mask, 0, 1 };
            if (name == "simd_mask_first_n")
                return Simd_builtin_description{ Simd_deduction::None, 0, 1 };
            if (name == "simd_reduce_add" || name == "simd_reduce_min" || name == "simd_reduce_max" || name == "simd_abs" || name == "simd_sqrt")
                return Simd_builtin_description{ Simd_deduction::From_simd, 0, 1 };
            if (name == "simd_min" || name == "simd_max")
                return Simd_builtin_description{ Simd_deduction::From_simd, 0, 2 };
            if (name == "simd_fma")
                return Simd_builtin_description{ Simd_deduction::From_simd, 0, 3 };
            return std::nullopt;
        }
    }

    std::expected<Simd_builtin_signature, std::pmr::string> get_simd_builtin_signature(
        std::string_view const name,
        Simd_builtin_type_arguments const& type_arguments,
        std::span<std::optional<Type_reference> const> const argument_types
    )
    {
        std::optional<Simd_builtin_description> const description = get_simd_builtin_description(name);
        if (!description.has_value())
            return std::unexpected{ std::pmr::string{ std::format("'{}' is not a Simd builtin.", name) } };

        std::optional<Type_reference> element_type;
        std::optional<std::uint64_t> lane_count;

        if (type_arguments.element_type.has_value())
        {
            element_type = type_arguments.element_type;
            lane_count = type_arguments.lane_count;
        }
        else
        {
            std::optional<Type_reference> const deduction_argument =
                description->deduction_argument_index < argument_types.size() ?
                argument_types[description->deduction_argument_index] :
                std::nullopt;

            switch (description->deduction)
            {
            case Simd_deduction::From_scalar:
                if (deduction_argument.has_value())
                    element_type = deduction_argument;
                break;
            case Simd_deduction::From_slice:
                if (deduction_argument.has_value() && std::holds_alternative<Array_slice_type>(deduction_argument->data))
                {
                    Array_slice_type const& slice_type = std::get<Array_slice_type>(deduction_argument->data);
                    if (!slice_type.element_type.empty())
                        element_type = slice_type.element_type.front();
                }
                else if (deduction_argument.has_value() && std::holds_alternative<Constant_array_type>(deduction_argument->data))
                {
                    Constant_array_type const& array_type = std::get<Constant_array_type>(deduction_argument->data);
                    if (!array_type.value_type.empty())
                        element_type = array_type.value_type.front();
                }
                break;
            case Simd_deduction::From_simd:
                if (deduction_argument.has_value() && is_simd_type_reference(deduction_argument.value()))
                {
                    element_type = get_simd_element_type(deduction_argument.value());
                    lane_count = get_simd_lane_count(deduction_argument.value());
                }
                break;
            case Simd_deduction::From_simd_mask:
                if (deduction_argument.has_value() && is_simd_mask_type_reference(deduction_argument.value()))
                {
                    element_type = get_simd_element_type(deduction_argument.value());
                    lane_count = get_simd_lane_count(deduction_argument.value());
                }
                break;
            case Simd_deduction::None:
                break;
            }

            if (!element_type.has_value())
            {
                switch (description->deduction)
                {
                case Simd_deduction::From_scalar:
                    return std::unexpected{ std::pmr::string{ std::format("Cannot deduce the lane type of '{}' because the type of argument {} is unknown.", name, description->deduction_argument_index + 1) } };
                case Simd_deduction::From_slice:
                    return std::unexpected{ std::pmr::string{ std::format("'{}' expects an Array_slice as argument {}.", name, description->deduction_argument_index + 1) } };
                case Simd_deduction::From_simd:
                    return std::unexpected{ std::pmr::string{ std::format("'{}' expects a Simd value as argument {}.", name, description->deduction_argument_index + 1) } };
                case Simd_deduction::From_simd_mask:
                    return std::unexpected{ std::pmr::string{ std::format("'{}' expects a Simd_mask value as argument {}.", name, description->deduction_argument_index + 1) } };
                case Simd_deduction::None:
                default:
                    return std::unexpected{ std::pmr::string{ std::format("Cannot deduce the lane type of '{0}'. Write it as a type argument, as in {0}::<Float32>(...).", name) } };
                }
            }
        }

        // Generic code checks the lane type once the function constructor is instantiated.
        if (!std::holds_alternative<Parameter_type>(element_type->data) && !is_valid_simd_element_type(element_type.value()))
            return std::unexpected{ std::pmr::string{ std::format("'{}': Simd lanes must be integers or floating point numbers.", name) } };

        if (lane_count.has_value() && !is_valid_simd_lane_count(lane_count.value()))
            return std::unexpected{ std::pmr::string{ std::format("'{}': Simd lane count must be a power of two between 1 and 64, but got {}.", name, lane_count.value()) } };

        bool const is_float = is_floating_point(element_type.value());
        if ((name == "simd_sqrt" || name == "simd_fma") && !is_float && !std::holds_alternative<Parameter_type>(element_type->data))
            return std::unexpected{ std::pmr::string{ std::format("'{}' requires floating point lanes.", name) } };

        std::pmr::vector<Type_reference> const element_type_vector{ element_type.value() };
        Type_reference const vector_type = create_simd_type_reference(element_type_vector, lane_count);
        Type_reference const mask_type = create_simd_mask_type_reference(element_type_vector, lane_count);
        Type_reference const slice_type = create_array_slice_type_reference(element_type_vector, false);
        Type_reference const mutable_slice_type = create_array_slice_type_reference(element_type_vector, true);
        Type_reference const offset_type = create_integer_type_type_reference(64, false);

        Simd_builtin_signature output;
        auto const add_input = [&](Type_reference const& type, std::string_view const parameter_name) -> void
        {
            output.input_parameter_types.push_back(type);
            output.input_parameter_names.push_back(std::pmr::string{ parameter_name });
        };

        if (name == "simd_splat")
        {
            add_input(element_type.value(), "value");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_load" || name == "simd_load_aligned")
        {
            add_input(slice_type, "values");
            add_input(offset_type, "offset");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_load_masked")
        {
            add_input(slice_type, "values");
            add_input(offset_type, "offset");
            add_input(mask_type, "mask");
            add_input(vector_type, "fallback");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_store" || name == "simd_store_aligned")
        {
            add_input(mutable_slice_type, "values");
            add_input(offset_type, "offset");
            add_input(vector_type, "value");
        }
        else if (name == "simd_store_masked")
        {
            add_input(mutable_slice_type, "values");
            add_input(offset_type, "offset");
            add_input(vector_type, "value");
            add_input(mask_type, "mask");
        }
        else if (name == "simd_select")
        {
            add_input(mask_type, "mask");
            add_input(vector_type, "if_true");
            add_input(vector_type, "if_false");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_any" || name == "simd_all")
        {
            add_input(mask_type, "mask");
            output.output_parameter_types.push_back(create_bool_type_reference());
        }
        else if (name == "simd_mask_first_n")
        {
            add_input(offset_type, "count");
            output.output_parameter_types.push_back(mask_type);
        }
        else if (name == "simd_reduce_add" || name == "simd_reduce_min" || name == "simd_reduce_max")
        {
            add_input(vector_type, "value");
            output.output_parameter_types.push_back(element_type.value());
        }
        else if (name == "simd_abs" || name == "simd_sqrt")
        {
            add_input(vector_type, "value");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_min" || name == "simd_max")
        {
            add_input(vector_type, "first");
            add_input(vector_type, "second");
            output.output_parameter_types.push_back(vector_type);
        }
        else if (name == "simd_fma")
        {
            add_input(vector_type, "first");
            add_input(vector_type, "second");
            add_input(vector_type, "addend");
            output.output_parameter_types.push_back(vector_type);
        }

        return output;
    }

    Type_reference create_soa_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t const size)
    {
        return Type_reference
        {
            .data = Soa_array_type
            {
                .value_type = std::move(value_type),
                .size = size,
            }
        };
    }

    bool is_soa_array_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Soa_array_type>(type.data);
    }

    bool is_soa_array_view_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Soa_array_view_type>(type.data);
    }

    std::optional<Type_reference> get_soa_element_type(Type_reference const& type)
    {
        if (std::holds_alternative<Soa_array_type>(type.data))
        {
            Soa_array_type const& soa_array_type = std::get<Soa_array_type>(type.data);
            if (soa_array_type.value_type.empty())
                return std::nullopt;

            return soa_array_type.value_type.front();
        }
        else if (std::holds_alternative<Soa_array_view_type>(type.data))
        {
            Soa_array_view_type const& soa_array_view_type = std::get<Soa_array_view_type>(type.data);
            if (soa_array_view_type.value_type.empty())
                return std::nullopt;

            return soa_array_view_type.value_type.front();
        }

        return std::nullopt;
    }


    Type_reference create_custom_type_reference(std::string_view const module_name, std::string_view const name)
    {
        return Type_reference
        {
            .data = Custom_type_reference
            {
                .module_reference =
                {
                    .name = std::pmr::string{ module_name },
                },
                .name = std::pmr::string{ name }
            }
        };
    }

    bool is_custom_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Custom_type_reference>(type.data);
    }

    Type_reference create_decimal_type_reference(std::uint32_t const scale)
    {
        return Type_reference
        {
            .data = Decimal_type
            {
                .scale = scale,
            }
        };
    }

    bool is_decimal(Type_reference const& type)
    {
        return std::holds_alternative<Decimal_type>(type.data);
    }

    std::uint32_t get_decimal_scale(Type_reference const& type)
    {
        return std::get<Decimal_type>(type.data).scale;
    }

    std::uint32_t get_decimal_size_in_bits(std::uint32_t const scale)
    {
        // N <= 6: 32-bits; N >= 7: 64-bits
        return scale <= 6 ? 32 : 64;
    }

    Type_reference get_decimal_backing_type_reference(std::uint32_t const scale)
    {
        std::uint32_t const bits = get_decimal_size_in_bits(scale);
        return create_integer_type_type_reference(bits, true);
    }

    Custom_type_reference fix_custom_type_reference(
        Custom_type_reference type,
        Module const& core_module
    )
    {
        if (type.module_reference.name.empty() || type.module_reference.name == core_module.name)
        {
            type.module_reference.name = core_module.name;
        }
        else
        {
            auto const location = std::find_if(
                core_module.dependencies.alias_imports.begin(),
                core_module.dependencies.alias_imports.end(),
                [&](Import_module_with_alias const& alias_import) { return alias_import.alias == type.module_reference.name; }
            );

            if (location == core_module.dependencies.alias_imports.end())
                iris::common::print_message_and_exit(std::format("Could not find import alias '{}' in module '{}'", type.module_reference.name, core_module.name));

            type.module_reference.name = location->module_name;
        }

        return type;
    }

    Type_reference fix_custom_type_reference(
        Type_reference type,
        Module const& core_module
    )
    {
        if (std::holds_alternative<Custom_type_reference>(type.data))
        {
            type.data = fix_custom_type_reference(std::get<Custom_type_reference>(type.data), core_module);
        }

        return type;
    }

    void fix_custom_type_references(
        Module& core_module
    )
    {
        auto const process_type_reference = [&](std::string_view const declaration_name, Type_reference const& type_reference) -> bool
        {
            Type_reference* const reference = const_cast<Type_reference*>(&type_reference);
            *reference = fix_custom_type_reference(type_reference, core_module);
            return false;
        };

        visit_type_references_recursively_with_declaration_name(core_module, process_type_reference);
    }


    Type_reference create_function_type_type_reference(
        Function_type const& function_type,
        std::pmr::vector<std::pmr::string> input_parameter_names,
        std::pmr::vector<std::pmr::string> output_parameter_names
    )
    {
        return Type_reference
        {
            .data = iris::Function_pointer_type
            {
                .type = function_type,
                .input_parameter_names = std::move(input_parameter_names),
                .output_parameter_names = std::move(output_parameter_names),
            }
        };
    }

    std::optional<Type_reference> get_function_output_type_reference(Function_type const& function_type, Module const& core_module)
    {
        if (function_type.output_parameter_types.empty())
            return std::nullopt;

        if (function_type.output_parameter_types.size() == 1)
            return function_type.output_parameter_types.front();

        // TODO function with multiple output arguments
        return std::nullopt;
    }

    std::optional<Type_reference> get_function_output_type_reference(Type_reference const& type, Module const& core_module)
    {
        if (std::holds_alternative<Function_pointer_type>(type.data))
        {
            Function_pointer_type const& function_pointer_type = std::get<Function_pointer_type>(type.data);
            return get_function_output_type_reference(function_pointer_type.type, core_module);
        }

        throw std::runtime_error{ "Type is not a function type!" };
    }

    bool is_function_pointer(Type_reference const& type)
    {
        return std::holds_alternative<Function_pointer_type>(type.data);
    }

    Type_reference create_lambda_type_type_reference(
        std::pmr::vector<Type_reference> input_parameter_types,
        std::pmr::vector<Type_reference> output_parameter_types
    )
    {
        return Type_reference
        {
            .data = iris::Lambda_type
            {
                .input_parameter_types = std::move(input_parameter_types),
                .output_parameter_types = std::move(output_parameter_types),
            }
        };
    }

    bool is_lambda_type(Type_reference const& type)
    {
        return std::holds_alternative<Lambda_type>(type.data);
    }

    std::optional<Type_reference> get_lambda_output_type_reference(Lambda_type const& lambda_type)
    {
        if (lambda_type.output_parameter_types.empty())
            return std::nullopt;

        if (lambda_type.output_parameter_types.size() == 1)
            return lambda_type.output_parameter_types.front();

        // TODO lambda with multiple output arguments
        return std::nullopt;
    }

    Struct_declaration create_lambda_struct_declaration(
        std::pmr::string name,
        std::optional<std::pmr::string> unique_name,
        std::span<Type_reference const> const input_parameter_types,
        std::span<Type_reference const> const output_parameter_types,
        std::span<std::pmr::string const> const input_parameter_names
    )
    {
        Type_reference const user_data_type = create_pointer_type_type_reference({}, true);

        std::pmr::vector<Type_reference> function_input_parameter_types{ input_parameter_types.begin(), input_parameter_types.end() };
        function_input_parameter_types.push_back(user_data_type);

        std::pmr::vector<std::pmr::string> function_input_parameter_names{ input_parameter_names.begin(), input_parameter_names.end() };
        function_input_parameter_names.resize(input_parameter_types.size());
        for (std::size_t index = 0; index < function_input_parameter_names.size(); ++index)
        {
            if (function_input_parameter_names[index].empty())
                function_input_parameter_names[index] = std::pmr::string{ std::format("parameter_{}", index) };
        }
        function_input_parameter_names.push_back(std::pmr::string{ "user_data" });

        std::pmr::vector<std::pmr::string> function_output_parameter_names;
        function_output_parameter_names.reserve(output_parameter_types.size());
        for (std::size_t index = 0; index < output_parameter_types.size(); ++index)
            function_output_parameter_names.push_back(std::pmr::string{ std::format("result_{}", index) });

        Type_reference const function_pointer_type = create_function_type_type_reference(
            Function_type
            {
                .input_parameter_types = std::move(function_input_parameter_types),
                .output_parameter_types = { output_parameter_types.begin(), output_parameter_types.end() },
                .is_variadic = false,
            },
            std::move(function_input_parameter_names),
            std::move(function_output_parameter_names)
        );

        std::pmr::vector<Type_reference> member_types;
        member_types.push_back(function_pointer_type);
        member_types.push_back(user_data_type);

        std::pmr::vector<std::pmr::string> member_names;
        member_names.push_back(std::pmr::string{ "function_pointer" });
        member_names.push_back(std::pmr::string{ "user_data" });

        // Both members default to null, so an uninitialized lambda is a well-defined empty one.
        auto const create_null_pointer_default_value = []() -> Statement
        {
            Statement statement;
            statement.expressions.push_back(Expression{ .data = Null_pointer_expression{} });
            return statement;
        };

        std::pmr::vector<Statement> member_default_values;
        member_default_values.push_back(create_null_pointer_default_value());
        member_default_values.push_back(create_null_pointer_default_value());

        return Struct_declaration
        {
            .name = std::move(name),
            .unique_name = std::move(unique_name),
            .member_types = std::move(member_types),
            .member_names = std::move(member_names),
            .member_bit_fields = { std::nullopt, std::nullopt },
            .member_default_values = std::move(member_default_values),
            .is_packed = false,
            .is_literal = false,
        };
    }

    Struct_declaration create_lambda_struct_declaration(Lambda_declaration const& lambda_declaration)
    {
        return create_lambda_struct_declaration(
            lambda_declaration.name,
            lambda_declaration.unique_name,
            lambda_declaration.input_parameter_types,
            lambda_declaration.output_parameter_types,
            lambda_declaration.input_parameter_names
        );
    }

    std::pmr::vector<Struct_declaration> create_lambda_struct_declarations(std::span<Lambda_declaration const> const lambda_declarations)
    {
        std::pmr::vector<Struct_declaration> struct_declarations;
        struct_declarations.reserve(lambda_declarations.size());

        for (Lambda_declaration const& lambda_declaration : lambda_declarations)
            struct_declarations.push_back(create_lambda_struct_declaration(lambda_declaration));

        return struct_declarations;
    }


    Type_reference create_fundamental_type_type_reference(Fundamental_type const value)
    {
        return Type_reference
        {
            .data = value
        };
    }

    bool is_byte(Type_reference const& type)
    {
        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            return (data == Fundamental_type::Byte);
        }

        return false;
    }

    bool is_floating_point(Type_reference const& type)
    {
        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            return (data == Fundamental_type::Float16) || (data == Fundamental_type::Float32) || (data == Fundamental_type::Float64);
        }

        return false;
    }

    bool is_any_type(Type_reference const& type)
    {
        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            return (data == Fundamental_type::Any_type);
        }

        return false;
    }

    Type_reference create_c_string_type_reference()
    {
        return create_fundamental_type_type_reference(Fundamental_type::C_string);
    }

    bool is_c_string_type_reference(Type_reference const& type)
    {
        return std::holds_alternative<Fundamental_type>(type.data) && std::get<Fundamental_type>(type.data) == Fundamental_type::C_string;
    }

    Type_reference create_c_char_pointer_type_reference(bool const is_mutable)
    {
        return Type_reference
        {
            .data = Pointer_type
            {
                .element_type =
                {
                    Type_reference
                    {
                        .data = Fundamental_type::C_char
                    }
                },
                .is_mutable = is_mutable
            }
        };
    }

    bool is_c_string(Type_reference const& type_reference)
    {
        if (is_c_string_type_reference(type_reference))
            return true;

        if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            Pointer_type const& pointer_type = std::get<Pointer_type>(type_reference.data);

            if (!pointer_type.element_type.empty())
            {
                Type_reference const& value_type = pointer_type.element_type[0];
                if (std::holds_alternative<Fundamental_type>(value_type.data))
                {
                    Fundamental_type const fundamental_type = std::get<Fundamental_type>(value_type.data);
                    if (fundamental_type == Fundamental_type::C_char)
                    {
                        return true;
                    }
                }
            }
        }

        return false;
    }

    Type_reference create_integer_type_type_reference(std::uint32_t const number_of_bits, bool const is_signed)
    {
        return Type_reference
        {
            .data = Integer_type
            {
                .number_of_bits = number_of_bits,
                .is_signed = is_signed
            }
        };
    }

    bool is_integer(Fundamental_type const type)
    {
        switch (type)
        {
        case Fundamental_type::C_char:
        case Fundamental_type::C_schar:
        case Fundamental_type::C_uchar:
        case Fundamental_type::C_short:
        case Fundamental_type::C_ushort:
        case Fundamental_type::C_int:
        case Fundamental_type::C_uint:
        case Fundamental_type::C_long:
        case Fundamental_type::C_ulong:
        case Fundamental_type::C_longlong:
        case Fundamental_type::C_ulonglong:
            return true;
        default:
            return false;
        }
    }

    std::optional<std::uint64_t> parse_integer_constant(std::pmr::string const& text)
    {
        char* end = nullptr;
        std::uint64_t const value = std::strtoull(text.c_str(), &end, 0);
        if (text.empty() || end != text.c_str() + text.size())
            return std::nullopt;

        return value;
    }

    bool is_integer(Type_reference const& type)
    {
        return std::holds_alternative<Integer_type>(type.data)
            || (std::holds_alternative<Fundamental_type>(type.data) && is_integer(std::get<Fundamental_type>(type.data)));
    }

    bool is_signed_integer(Type_reference const& type)
    {
        if (std::holds_alternative<Integer_type>(type.data))
        {
            Integer_type const& data = std::get<Integer_type>(type.data);
            return data.is_signed;
        }
        else if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const& data = std::get<Fundamental_type>(type.data);

            switch (data)
            {
            case Fundamental_type::C_char:
                // TODO this is implementation defined
            case Fundamental_type::C_schar:
            case Fundamental_type::C_short:
            case Fundamental_type::C_int:
            case Fundamental_type::C_long:
            case Fundamental_type::C_longlong:
                return true;
            case Fundamental_type::C_uchar:
            case Fundamental_type::C_ushort:
            case Fundamental_type::C_uint:
            case Fundamental_type::C_ulong:
            case Fundamental_type::C_ulonglong:
                return false;
            default:
                return false;
            }
        }

        return false;
    }

    bool is_unsigned_integer(Type_reference const& type)
    {
        if (std::holds_alternative<Integer_type>(type.data))
        {
            Integer_type const& data = std::get<Integer_type>(type.data);
            return !data.is_signed;
        }
        else if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const& data = std::get<Fundamental_type>(type.data);

            switch (data)
            {
            case Fundamental_type::C_uchar:
            case Fundamental_type::C_ushort:
            case Fundamental_type::C_uint:
            case Fundamental_type::C_ulong:
            case Fundamental_type::C_ulonglong:
                return true;
            default:
                return false;
            }
        }

        return false;
    }

    bool is_number_or_c_number(Type_reference const& type)
    {
        if (is_integer(type))
            return true;
        
        if (is_floating_point(type))
            return true;

        if (is_decimal(type))
            return true;

        if (std::holds_alternative<Fundamental_type>(type.data))
        {
            Fundamental_type const data = std::get<Fundamental_type>(type.data);
            switch (data)
            {
                case Fundamental_type::Float16:
                case Fundamental_type::Float32:
                case Fundamental_type::Float64:
                case Fundamental_type::C_char:
                case Fundamental_type::C_schar:
                case Fundamental_type::C_uchar:
                case Fundamental_type::C_short:
                case Fundamental_type::C_ushort:
                case Fundamental_type::C_int:
                case Fundamental_type::C_uint:
                case Fundamental_type::C_long:
                case Fundamental_type::C_ulong:
                case Fundamental_type::C_longlong:
                case Fundamental_type::C_ulonglong:
                case Fundamental_type::C_longdouble:
                    return true;
                default:
                    return false;
            }
        }

        return false;
    }

    Type_reference create_null_pointer_type_type_reference()
    {
        Null_pointer_type pointer_type
        {
        };

        return Type_reference
        {
            .data = std::move(pointer_type)
        };
    }

    bool is_null_pointer_type(Type_reference const& type)
    {
        return std::holds_alternative<Null_pointer_type>(type.data);
    }

    Type_reference create_pointer_type_type_reference(std::pmr::vector<Type_reference> element_type, bool const is_mutable)
    {
        Pointer_type pointer_type
        {
            .element_type = std::move(element_type),
            .is_mutable = is_mutable
        };

        return Type_reference
        {
            .data = std::move(pointer_type)
        };
    }

    std::optional<Type_reference> remove_pointer(Type_reference const& type)
    {
        if (std::holds_alternative<Pointer_type>(type.data))
        {
            Pointer_type const& pointer_type = std::get<Pointer_type>(type.data);
            if (pointer_type.element_type.empty())
                return {};

            return pointer_type.element_type.front();
        }

        throw std::runtime_error("Type is not a pointer type!");
    }

    bool is_pointer(Type_reference const& type)
    {
        return std::holds_alternative<Pointer_type>(type.data) || std::holds_alternative<Null_pointer_type>(type.data);
    }

    bool is_non_void_pointer(Type_reference const& type)
    {
        if (std::holds_alternative<Pointer_type>(type.data))
        {
            Pointer_type const& pointer_type = std::get<Pointer_type>(type.data);
            return !pointer_type.element_type.empty();
        }

        return false;
    }

    bool is_primitive_type(Type_reference const& type)
    {
        return is_integer(type) || is_floating_point(type) ||
               is_bool(type) || is_c_bool(type) || is_byte(type) ||
               is_decimal(type) || is_pointer(type) || is_null_pointer_type(type) ||
               is_function_pointer(type);
    }

    std::optional<Type_reference> get_element_or_pointee_type(Type_reference const& type)
    {
        if (std::holds_alternative<Array_slice_type>(type.data))
        {
            Array_slice_type const& array_slice_type = std::get<Array_slice_type>(type.data);
            if (array_slice_type.element_type.empty())
                return std::nullopt;

            return array_slice_type.element_type.front();
        }
        else if (std::holds_alternative<Constant_array_type>(type.data))
        {
            Constant_array_type const& constant_array_type = std::get<Constant_array_type>(type.data);
            if (constant_array_type.value_type.empty())
                return std::nullopt;

            return constant_array_type.value_type.front();
        }
        else if (std::holds_alternative<Fixed_capacity_array_type>(type.data))
        {
            return get_fixed_capacity_array_value_type(type);
        }
        else if (std::holds_alternative<Simd_type>(type.data))
        {
            return get_simd_element_type(type);
        }
        else if (std::holds_alternative<Soa_array_type>(type.data))
        {
            return get_soa_element_type(type);
        }
        else if (std::holds_alternative<Soa_array_view_type>(type.data))
        {
            return get_soa_element_type(type);
        }
        else if (std::holds_alternative<Pointer_type>(type.data))
        {
            Pointer_type const& pointer_type = std::get<Pointer_type>(type.data);
            if (pointer_type.element_type.empty())
                return std::nullopt;

            return pointer_type.element_type.front();
        }

        return std::nullopt;
    }

    std::optional<std::string_view> get_type_module_name(Type_reference const& type)
    {
        if (std::holds_alternative<iris::Custom_type_reference>(type.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type.data);
            return data.module_reference.name;
        }
        else if (std::holds_alternative<iris::Type_instance>(type.data))
        {
            iris::Type_instance const& data = std::get<iris::Type_instance>(type.data);
            return data.type_constructor.module_reference.name;
        }

        return std::nullopt;
    }

    iris::Struct_declaration create_array_slice_type_struct_declaration(std::pmr::vector<Type_reference> const& element_type)
    {
        iris::Type_reference const uint64_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 64,
                .is_signed = false
            }
        };

        return iris::Struct_declaration
        {
            .name = "Generic_array_slice",
            .member_types = {
                iris::create_pointer_type_type_reference(element_type, false),
                iris::create_integer_type_type_reference(64, false)
            },
            .member_names = {
                "data",
                "length"
            },
            .member_bit_fields = {
                std::nullopt,
                std::nullopt
            },
            .member_default_values = {
                iris::Statement{ 
                    .expressions = {
                        iris::Expression{ .data = iris::Null_pointer_expression{} }
                    }
                },
                iris::Statement{
                    .expressions = {
                        iris::Expression{
                            .data = iris::Constant_expression {
                                .type = uint64_type,
                                .data = "0"
                            }
                        }
                    }
                }
            },
            .is_packed = false,
            .is_literal = false,
        };
    }

    namespace
    {
        void append_mangled_type_name(std::pmr::string& output, Type_reference const& type)
        {
            if (std::holds_alternative<Integer_type>(type.data))
            {
                Integer_type const& integer_type = std::get<Integer_type>(type.data);
                output += integer_type.is_signed ? "Int" : "Uint";
                output += std::to_string(integer_type.number_of_bits);
            }
            else if (std::holds_alternative<Fundamental_type>(type.data))
            {
                Fundamental_type const fundamental_type = std::get<Fundamental_type>(type.data);

                switch (fundamental_type)
                {
                case Fundamental_type::Bool: output += "Bool"; break;
                case Fundamental_type::Byte: output += "Byte"; break;
                case Fundamental_type::Float16: output += "Float16"; break;
                case Fundamental_type::Float32: output += "Float32"; break;
                case Fundamental_type::Float64: output += "Float64"; break;
                case Fundamental_type::String_view: output += "String_view"; break;
                case Fundamental_type::Any_type: output += "Any_type"; break;
                case Fundamental_type::C_bool: output += "C_bool"; break;
                case Fundamental_type::C_char: output += "C_char"; break;
                case Fundamental_type::C_schar: output += "C_schar"; break;
                case Fundamental_type::C_uchar: output += "C_uchar"; break;
                case Fundamental_type::C_short: output += "C_short"; break;
                case Fundamental_type::C_ushort: output += "C_ushort"; break;
                case Fundamental_type::C_int: output += "C_int"; break;
                case Fundamental_type::C_uint: output += "C_uint"; break;
                case Fundamental_type::C_long: output += "C_long"; break;
                case Fundamental_type::C_ulong: output += "C_ulong"; break;
                case Fundamental_type::C_longlong: output += "C_longlong"; break;
                case Fundamental_type::C_ulonglong: output += "C_ulonglong"; break;
                case Fundamental_type::C_longdouble: output += "C_longdouble"; break;
                case Fundamental_type::C_string: output += "C_string"; break;
                }
            }
            else if (std::holds_alternative<Decimal_type>(type.data))
            {
                Decimal_type const& decimal_type = std::get<Decimal_type>(type.data);
                output += "Decimal";
                output += std::to_string(static_cast<std::uint64_t>(decimal_type.scale));
            }
            else if (std::holds_alternative<Custom_type_reference>(type.data))
            {
                Custom_type_reference const& custom_type_reference = std::get<Custom_type_reference>(type.data);

                for (char const character : custom_type_reference.module_reference.name)
                    output += (character == '.') ? '_' : character;

                output += '_';
                output += custom_type_reference.name;
            }
            else if (std::holds_alternative<Pointer_type>(type.data))
            {
                Pointer_type const& pointer_type = std::get<Pointer_type>(type.data);
                output += pointer_type.is_owned ? "owned_pointer_to_" : pointer_type.is_mutable ? "mutable_pointer_to_" : "pointer_to_";

                if (pointer_type.element_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, pointer_type.element_type.front());
            }
            else if (std::holds_alternative<Array_slice_type>(type.data))
            {
                Array_slice_type const& array_slice_type = std::get<Array_slice_type>(type.data);
                output += "Array_slice_";

                if (array_slice_type.is_owned)
                    output += "owned_";
                else if (array_slice_type.is_mutable)
                    output += "mutable_";

                if (array_slice_type.element_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, array_slice_type.element_type.front());
            }
            else if (std::holds_alternative<Soa_array_view_type>(type.data))
            {
                Soa_array_view_type const& view_type = std::get<Soa_array_view_type>(type.data);
                output += "Soa_array_view_";

                if (view_type.is_owned)
                    output += "owned_";
                else if (view_type.is_mutable)
                    output += "mutable_";

                if (view_type.value_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, view_type.value_type.front());
            }
            else if (std::holds_alternative<Soa_array_type>(type.data))
            {
                Soa_array_type const& soa_array_type = std::get<Soa_array_type>(type.data);
                output += "Soa_array_";

                if (soa_array_type.value_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, soa_array_type.value_type.front());

                output += '_';
                output += std::to_string(soa_array_type.size);
            }
            else if (std::holds_alternative<Constant_array_type>(type.data))
            {
                Constant_array_type const& constant_array_type = std::get<Constant_array_type>(type.data);
                output += "Constant_array_";

                if (constant_array_type.value_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, constant_array_type.value_type.front());

                output += '_';
                output += std::to_string(constant_array_type.size);
            }
            else if (std::holds_alternative<Fixed_capacity_array_type>(type.data))
            {
                Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<Fixed_capacity_array_type>(type.data);
                output += "Fixed_capacity_array_";

                if (fixed_capacity_array_type.value_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, fixed_capacity_array_type.value_type.front());

                output += '_';
                output += std::to_string(fixed_capacity_array_type.capacity);
            }
            else if (std::holds_alternative<Simd_type>(type.data) || std::holds_alternative<Simd_mask_type>(type.data))
            {
                output += std::holds_alternative<Simd_mask_type>(type.data) ? "Simd_mask_" : "Simd_";

                std::optional<Type_reference> const element_type = get_simd_element_type(type);
                if (element_type.has_value())
                    append_mangled_type_name(output, element_type.value());
                else
                    output += "void";

                output += '_';
                std::optional<std::uint64_t> const lane_count = get_simd_lane_count(type);
                output += lane_count.has_value() ? std::to_string(lane_count.value()) : std::string{"native"};
            }
            else if (std::holds_alternative<Optional_type>(type.data))
            {
                Optional_type const& optional_type = std::get<Optional_type>(type.data);
                output += "Optional_";

                if (optional_type.value_type.empty())
                    output += "void";
                else
                    append_mangled_type_name(output, optional_type.value_type.front());
            }
            else
            {
                // Anything without a readable spelling still needs a stable name.
                output += "type_";
                output += std::to_string(type.data.index());
            }
        }
    }

    std::pmr::string mangle_type_name(Type_reference const& type_reference)
    {
        std::pmr::string result;
        append_mangled_type_name(result, type_reference);
        return result;
    }

    std::pmr::string mangle_optional_type_name(std::pmr::vector<Type_reference> const& value_type)
    {
        std::pmr::string result = "Optional_";

        if (value_type.empty())
            result += "void";
        else
            append_mangled_type_name(result, value_type.front());

        return result;
    }

    iris::Struct_declaration create_optional_type_struct_declaration(std::pmr::vector<Type_reference> const& value_type)
    {
        return iris::Struct_declaration
        {
            .name = mangle_optional_type_name(value_type),
            .member_types = {
                value_type.empty() ? iris::create_bool_type_reference() : value_type.front(),
                iris::create_bool_type_reference()
            },
            .member_names = {
                "value",
                "has_value"
            },
            .member_bit_fields = {
                std::nullopt,
                std::nullopt
            },
            .member_default_values = {
                iris::Statement{
                    .expressions = {
                        iris::Expression{ .data = iris::Instantiate_expression{} }
                    }
                },
                iris::Statement{
                    .expressions = {
                        iris::Expression{
                            .data = iris::Constant_expression {
                                .type = iris::create_bool_type_reference(),
                                .data = "false"
                            }
                        }
                    }
                }
            },
            .is_packed = false,
            .is_literal = false,
        };
    }

    std::pmr::string mangle_fixed_capacity_array_type_name(std::pmr::vector<Type_reference> const& value_type, std::uint64_t const capacity)
    {
        std::pmr::string result;
        append_mangled_type_name(result, create_fixed_capacity_array_type_reference(value_type, capacity));
        return result;
    }

    iris::Struct_declaration create_fixed_capacity_array_type_struct_declaration(std::pmr::vector<Type_reference> const& value_type, std::uint64_t const capacity)
    {
        return iris::Struct_declaration
        {
            .name = mangle_fixed_capacity_array_type_name(value_type, capacity),
            .member_types = {
                iris::create_constant_array_type_reference(value_type, capacity),
                iris::create_integer_type_type_reference(64, false)
            },
            .member_names = {
                "values",
                "length"
            },
            .member_bit_fields = {
                std::nullopt,
                std::nullopt
            },
            .member_default_values = {
                iris::Statement{
                    .expressions = {
                        iris::Expression{ .data = iris::Instantiate_expression{} }
                    }
                },
                iris::Statement{
                    .expressions = {
                        iris::Expression{
                            .data = iris::Constant_expression {
                                .type = iris::create_integer_type_type_reference(64, false),
                                .data = "0"
                            }
                        }
                    }
                }
            },
            .is_packed = false,
            .is_literal = false,
        };
    }

    void visit_array_slice_types(
        Type_reference& type_reference,
        std::function<void(Array_slice_type&)> const& visitor
    )
    {
        auto const visit_all = [&](std::pmr::vector<Type_reference>& types) -> void
        {
            for (Type_reference& type : types)
                visit_array_slice_types(type, visitor);
        };

        if (Array_slice_type* const array_slice_type = std::get_if<Array_slice_type>(&type_reference.data))
        {
            visitor(*array_slice_type);
            visit_all(array_slice_type->element_type);
        }
        else if (Pointer_type* const pointer_type = std::get_if<Pointer_type>(&type_reference.data))
        {
            visit_all(pointer_type->element_type);
        }
        else if (Constant_array_type* const constant_array_type = std::get_if<Constant_array_type>(&type_reference.data))
        {
            visit_all(constant_array_type->value_type);
        }
        else if (Fixed_capacity_array_type* const fixed_capacity_array_type = std::get_if<Fixed_capacity_array_type>(&type_reference.data))
        {
            visit_all(fixed_capacity_array_type->value_type);
        }
        else if (Optional_type* const optional_type = std::get_if<Optional_type>(&type_reference.data))
        {
            visit_all(optional_type->value_type);
        }
        else if (Function_pointer_type* const function_pointer_type = std::get_if<Function_pointer_type>(&type_reference.data))
        {
            visit_all(function_pointer_type->type.input_parameter_types);
            visit_all(function_pointer_type->type.output_parameter_types);
        }
    }

    std::optional<iris::Struct_declaration> try_get_builtin_struct_declaration(Type_reference const& type_reference)
    {
        if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            return create_fixed_capacity_array_type_struct_declaration(fixed_capacity_array_type.value_type, fixed_capacity_array_type.capacity);
        }

        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            iris::Array_slice_type const& array_slice_type = std::get<iris::Array_slice_type>(type_reference.data);
            return create_array_slice_type_struct_declaration(array_slice_type.element_type);
        }

        if (is_string_view_type_reference(type_reference))
        {
            Type_reference const array_slice_type_reference = create_string_view_array_slice_type_reference();
            return create_array_slice_type_struct_declaration(std::get<iris::Array_slice_type>(array_slice_type_reference.data).element_type);
        }

        // Optional of a pointer is represented as a bare pointer, so it has no member record.
        if (std::holds_alternative<iris::Optional_type>(type_reference.data) && !is_optional_represented_as_pointer(type_reference))
        {
            iris::Optional_type const& optional_type = std::get<iris::Optional_type>(type_reference.data);
            return create_optional_type_struct_declaration(optional_type.value_type);
        }

        return std::nullopt;
    }

    namespace
    {
        template<typename Constructor_parameter_type>
        std::optional<Type_reference> get_instance_argument_type(
            std::span<Constructor_parameter_type const> const constructor_parameters,
            std::span<Statement const> const instance_arguments,
            std::string_view const parameter_name
        )
        {
            auto const location = std::find_if(
                constructor_parameters.begin(),
                constructor_parameters.end(),
                [&](Constructor_parameter_type const& parameter) -> bool {
                    return parameter.name == parameter_name;
                }
            );
            if (location == constructor_parameters.end())
                return std::nullopt;

            std::size_t const parameter_index = std::distance(constructor_parameters.begin(), location);
            if (parameter_index >= instance_arguments.size())
                return std::nullopt;

            Statement const& argument_statement = instance_arguments[parameter_index];
            if (argument_statement.expressions.empty())
                return std::nullopt;

            // Index 0 is the root. A compile-time reflection call that was rewritten into a type
            // leaves its own operands behind as invalidated slots, so the statement is not
            // necessarily one expression long.
            Expression const& argument_expression = argument_statement.expressions[0];
            if (!std::holds_alternative<Type_expression>(argument_expression.data))
                return std::nullopt;

            Type_expression const& type_expression = std::get<Type_expression>(argument_expression.data);
            return type_expression.type;
        }

        
        template<typename Constructor_parameter_type>
        bool replace_parameter_types_by_instance_arguments_impl(
            Function_type& function_type,
            std::span<Constructor_parameter_type const> const constructor_parameters,
            std::span<Statement const> const instance_arguments
        );

        template<typename Constructor_parameter_type>
        bool replace_parameter_types_by_instance_arguments_impl(
            Type_reference& type_reference,
            std::span<Constructor_parameter_type const> const constructor_parameters,
            std::span<Statement const> const instance_arguments
        )
        {
            if (std::holds_alternative<Parameter_type>(type_reference.data))
            {
                Parameter_type const& parameter_type = std::get<Parameter_type>(type_reference.data);
                std::optional<Type_reference> const replacement_type = get_instance_argument_type(
                    constructor_parameters,
                    instance_arguments,
                    parameter_type.name
                );
                if (!replacement_type.has_value())
                    return false;

                type_reference = replacement_type.value();
            }
            else if (std::holds_alternative<Custom_type_reference>(type_reference.data))
            {
                Custom_type_reference const& custom_type_reference = std::get<Custom_type_reference>(type_reference.data);
                std::optional<Type_reference> const replacement_type = get_instance_argument_type(
                    constructor_parameters,
                    instance_arguments,
                    custom_type_reference.name
                );
                if (replacement_type.has_value())
                    type_reference = replacement_type.value();
            }
            else if (std::holds_alternative<Array_slice_type>(type_reference.data))
            {
                Array_slice_type& array_slice_type = std::get<Array_slice_type>(type_reference.data);
                for (Type_reference& element_type : array_slice_type.element_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(element_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Optional_type>(type_reference.data))
            {
                Optional_type& optional_type = std::get<Optional_type>(type_reference.data);
                for (Type_reference& value_type : optional_type.value_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Constant_array_type>(type_reference.data))
            {
                Constant_array_type& constant_array_type = std::get<Constant_array_type>(type_reference.data);
                for (Type_reference& value_type : constant_array_type.value_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Fixed_capacity_array_type>(type_reference.data))
            {
                Fixed_capacity_array_type& fixed_capacity_array_type = std::get<Fixed_capacity_array_type>(type_reference.data);
                for (Type_reference& value_type : fixed_capacity_array_type.value_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Simd_type>(type_reference.data) || std::holds_alternative<Simd_mask_type>(type_reference.data))
            {
                std::pmr::vector<Type_reference>& element_type = std::holds_alternative<Simd_type>(type_reference.data) ?
                    std::get<Simd_type>(type_reference.data).element_type :
                    std::get<Simd_mask_type>(type_reference.data).element_type;
                for (Type_reference& value_type : element_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Function_pointer_type>(type_reference.data))
            {
                Function_pointer_type& function_pointer_type = std::get<Function_pointer_type>(type_reference.data);
                if (!replace_parameter_types_by_instance_arguments_impl(function_pointer_type.type, constructor_parameters, instance_arguments))
                    return false;
            }
            else if (std::holds_alternative<Lambda_type>(type_reference.data))
            {
                Lambda_type& lambda_type = std::get<Lambda_type>(type_reference.data);
                for (Type_reference& input_parameter_type : lambda_type.input_parameter_types)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(input_parameter_type, constructor_parameters, instance_arguments))
                        return false;
                }
                for (Type_reference& output_parameter_type : lambda_type.output_parameter_types)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(output_parameter_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Pointer_type>(type_reference.data))
            {
                Pointer_type& pointer_type = std::get<Pointer_type>(type_reference.data);
                for (Type_reference& element_type : pointer_type.element_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(element_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Soa_array_type>(type_reference.data))
            {
                Soa_array_type& soa_array_type = std::get<Soa_array_type>(type_reference.data);
                for (Type_reference& value_type : soa_array_type.value_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Soa_array_view_type>(type_reference.data))
            {
                Soa_array_view_type& soa_array_view_type = std::get<Soa_array_view_type>(type_reference.data);
                for (Type_reference& value_type : soa_array_view_type.value_type)
                {
                    if (!replace_parameter_types_by_instance_arguments_impl(value_type, constructor_parameters, instance_arguments))
                        return false;
                }
            }
            else if (std::holds_alternative<Type_instance>(type_reference.data))
            {
                Type_instance& type_instance = std::get<Type_instance>(type_reference.data);
                for (Statement& argument_statement : type_instance.arguments)
                {
                    for (Expression& argument_expression : argument_statement.expressions)
                    {
                        if (!std::holds_alternative<Type_expression>(argument_expression.data))
                            continue;

                        Type_expression& argument_type_expression = std::get<Type_expression>(argument_expression.data);
                        if (!replace_parameter_types_by_instance_arguments_impl(argument_type_expression.type, constructor_parameters, instance_arguments))
                            return false;
                    }
                }
            }

            return true;
        }

        template<typename Constructor_parameter_type>
        bool replace_parameter_types_by_instance_arguments_impl(
            Function_type& function_type,
            std::span<Constructor_parameter_type const> const constructor_parameters,
            std::span<Statement const> const instance_arguments
        )
        {
            for (Type_reference& input_type : function_type.input_parameter_types)
            {
                if (!replace_parameter_types_by_instance_arguments_impl(input_type, constructor_parameters, instance_arguments))
                    return false;
            }

            for (Type_reference& output_type : function_type.output_parameter_types)
            {
                if (!replace_parameter_types_by_instance_arguments_impl(output_type, constructor_parameters, instance_arguments))
                    return false;
            }

            return true;
        }
    }

    bool replace_parameter_types_by_instance_arguments(
        Type_reference& type_reference,
        std::span<Function_constructor_parameter const> const function_constructor_parameters,
        std::span<Statement const> const instance_arguments
    )
    {
        return replace_parameter_types_by_instance_arguments_impl(type_reference, function_constructor_parameters, instance_arguments);
    }

    bool replace_parameter_types_by_instance_arguments(
        Type_reference& type_reference,
        std::span<Type_constructor_parameter const> const type_constructor_parameters,
        std::span<Statement const> const instance_arguments
    )
    {
        return replace_parameter_types_by_instance_arguments_impl(type_reference, type_constructor_parameters, instance_arguments);
    }

    bool replace_parameter_types_by_instance_arguments(
        Function_type& function_type,
        std::span<Function_constructor_parameter const> const function_constructor_parameters,
        std::span<Statement const> const instance_arguments
    )
    {
        return replace_parameter_types_by_instance_arguments_impl(function_type, function_constructor_parameters, instance_arguments);
    }

    bool replace_parameter_types_by_instance_arguments(
        Function_type& function_type,
        std::span<Type_constructor_parameter const> const type_constructor_parameters,
        std::span<Statement const> const instance_arguments
    )
    {
        return replace_parameter_types_by_instance_arguments_impl(function_type, type_constructor_parameters, instance_arguments);
    }
}
