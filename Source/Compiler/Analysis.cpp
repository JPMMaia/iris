module;

#include <assert.h>

module iris.compiler.analysis;

import std;

import iris.compiler.diagnostic;
import iris.compiler.validation;
import iris.core;
import iris.core.declarations;
import iris.core.lifetimes;
import iris.core.types;

namespace iris::compiler
{
    Variable create_variable(
        std::pmr::string name,
        iris::Type_reference type,
        bool is_mutable,
        bool is_compile_time,
        std::optional<iris::Source_position> source_position
    )
    {
        return
        {
            .name = std::move(name),
            .type = std::move(type),
            .is_mutable = is_mutable,
            .is_compile_time = is_compile_time,
            .source_position = source_position,
        };
    }

    Variable create_variable(
        std::pmr::string name,
        iris::Type_reference type,
        bool is_mutable,
        bool is_compile_time,
        std::optional<iris::Source_range> source_range
    )
    {
        return
        {
            .name = std::move(name),
            .type = std::move(type),
            .is_mutable = is_mutable,
            .is_compile_time = is_compile_time,
            .source_position = source_range.has_value() ? std::optional<iris::Source_position>{source_range->start} : std::optional<iris::Source_position>{std::nullopt},
        };
    }

    std::optional<Simd_builtin_call> find_simd_builtin_call(
        iris::Statement const& statement,
        iris::Call_expression const& expression
    )
    {
        iris::Expression const& callable_expression = statement.expressions[expression.expression.expression_index];

        if (std::holds_alternative<iris::Variable_expression>(callable_expression.data))
        {
            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(callable_expression.data);
            if (!is_simd_builtin_function_name(variable_expression.name))
                return std::nullopt;

            return Simd_builtin_call
            {
                .name = variable_expression.name,
                .type_arguments = {},
            };
        }

        if (!std::holds_alternative<iris::Instance_call_expression>(callable_expression.data))
            return std::nullopt;

        iris::Instance_call_expression const& instance_call_expression = std::get<iris::Instance_call_expression>(callable_expression.data);
        iris::Expression const& instance_call_left_expression = statement.expressions[instance_call_expression.left_hand_side.expression_index];
        if (!std::holds_alternative<iris::Variable_expression>(instance_call_left_expression.data))
            return std::nullopt;

        iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(instance_call_left_expression.data);
        if (!is_simd_builtin_function_name(variable_expression.name))
            return std::nullopt;

        Simd_builtin_call output
        {
            .name = variable_expression.name,
            .type_arguments = {},
            .type_argument_count = instance_call_expression.arguments.size(),
        };

        // simd_load::<T> or simd_load::<T, N>, mirroring Simd::<T> and Simd::<T, N>.
        if (instance_call_expression.arguments.size() > 2)
            output.has_invalid_type_arguments = true;

        if (instance_call_expression.arguments.size() >= 1)
        {
            iris::Statement const& argument = instance_call_expression.arguments[0];
            if (!argument.expressions.empty() && std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                output.type_arguments.element_type = std::get<iris::Type_expression>(argument.expressions[0].data).type;
            else
                output.has_invalid_type_arguments = true;
        }

        if (instance_call_expression.arguments.size() >= 2)
        {
            iris::Statement const& argument = instance_call_expression.arguments[1];
            bool is_valid = false;
            if (!argument.expressions.empty() && std::holds_alternative<iris::Constant_expression>(argument.expressions[0].data))
            {
                iris::Constant_expression const& constant_expression = std::get<iris::Constant_expression>(argument.expressions[0].data);
                std::optional<std::uint64_t> const lane_count = parse_integer_constant(constant_expression.data);
                if (lane_count.has_value() && is_integer(constant_expression.type))
                {
                    output.type_arguments.lane_count = lane_count.value();
                    is_valid = true;
                }
            }

            if (!is_valid)
                output.has_invalid_type_arguments = true;
        }

        return output;
    }

    std::expected<Simd_builtin_signature, std::pmr::string> get_simd_builtin_call_signature(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Call_expression const& expression,
        Simd_builtin_call const& simd_builtin_call,
        Declaration_database const& declaration_database
    )
    {
        std::pmr::vector<std::optional<iris::Type_reference>> argument_types;
        argument_types.reserve(expression.arguments.size());

        for (iris::Expression_index const argument : expression.arguments)
        {
            std::optional<iris::Type_reference> const argument_type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[argument.expression_index], std::nullopt, declaration_database);
            argument_types.push_back(argument_type.has_value() ? get_underlying_type(declaration_database, argument_type.value()) : std::nullopt);
        }

        Simd_builtin_type_arguments type_arguments = simd_builtin_call.type_arguments;
        if (type_arguments.element_type.has_value())
        {
            std::optional<iris::Type_reference> underlying_element_type = get_underlying_type(declaration_database, type_arguments.element_type.value());
            if (underlying_element_type.has_value())
                type_arguments.element_type = std::move(underlying_element_type);
        }

        return get_simd_builtin_signature(simd_builtin_call.name, type_arguments, argument_types);
    }

    Analysis_result process_module(
        iris::Module& core_module,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        Analysis_result result;

        if (options.validate)
        {
            std::pmr::vector<iris::compiler::Diagnostic> const diagnostics = validate_module_and_instances(
                core_module,
                declaration_database,
                temporaries_allocator
            );

            if (!diagnostics.empty())
            {
                result.diagnostics.insert(result.diagnostics.end(), diagnostics.begin(), diagnostics.end());
                return result;
            }
        }

        process_declarations(result, core_module, core_module.export_declarations, core_module.definitions, declaration_database, options, temporaries_allocator);
        process_declarations(result, core_module, core_module.internal_declarations, core_module.definitions, declaration_database, options, temporaries_allocator);
        return result;
    }

    void process_declarations(
        Analysis_result& result,
        iris::Module& core_module,
        Module_declarations& declarations,
        Module_definitions& definitions,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        for (iris::Function_declaration& declaration : declarations.function_declarations)
        {
            auto location = std::find_if(
                definitions.function_definitions.begin(),
                definitions.function_definitions.end(),
                [&declaration](Function_definition const& definition) {
                    return definition.name == declaration.name;
                });

            if (location != definitions.function_definitions.end())
                process_function(result, core_module, declaration, *location, declaration_database, options, temporaries_allocator);
        }
    }

    void add_parameters_to_scope(
        Scope& scope,
        std::span<std::pmr::string const> const parameter_names,
        std::span<iris::Type_reference const> const parameter_types,
        std::optional<std::pmr::vector<Source_position>> const parameter_source_positions
    )
    {
        for (std::size_t parameter_index = 0; parameter_index < parameter_names.size(); ++parameter_index)
        {
            scope.variables.push_back(
                create_variable(
                    parameter_names[parameter_index],
                    parameter_types[parameter_index],
                    false,
                    false,
                    parameter_source_positions.has_value() ? std::optional<iris::Source_position>{(*parameter_source_positions)[parameter_index]} : std::optional<iris::Source_position>{std::nullopt}
                )
            );
        }
    }

    void process_function(
        Analysis_result& result,
        iris::Module& core_module,
        iris::Function_declaration& function_declaration,
        iris::Function_definition& function_definition,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        Scope scope{ .variables = std::pmr::vector<Variable>{temporaries_allocator} };
        scope.variables.reserve(64);

        add_parameters_to_scope(scope, function_declaration.input_parameter_names, function_declaration.type.input_parameter_types, function_declaration.input_parameter_source_positions);
        add_module_pipelines_to_scope(scope, core_module);

        for (iris::Function_condition& condition : function_declaration.preconditions)
        {
            process_statement(
                result,
                core_module,
                &function_declaration,
                scope,
                condition.condition,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
        }

        {
            add_parameters_to_scope(scope, function_declaration.output_parameter_names, function_declaration.type.output_parameter_types, function_declaration.output_parameter_source_positions);

            for (iris::Function_condition& condition : function_declaration.postconditions)
            {
                process_statement(
                    result,
                    core_module,
                    &function_declaration,
                    scope,
                    condition.condition,
                    std::nullopt,
                    declaration_database,
                    options,
                    temporaries_allocator
                );
            }

            for (std::size_t index = 0; index < function_declaration.output_parameter_names.size(); ++index)
            {
                scope.variables.pop_back();
            }
        }

        process_block(
            result,
            core_module,
            &function_declaration,
            scope,
            function_definition.statements,
            declaration_database,
            options,
            temporaries_allocator
        );
    }

    void process_block(
        Analysis_result& result,
        iris::Module& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        std::span<Statement> const statements,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::size_t const original_count = scope.variables.size();
        std::size_t const original_pipeline_count = scope.pipelines.size();

        for (Statement& statement : statements)
        {
            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                statement,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
        }

        while (scope.variables.size() > original_count)
        {
            scope.variables.pop_back();
        }

        while (scope.pipelines.size() > original_pipeline_count)
        {
            scope.pipelines.pop_back();
        }
    }

    void add_pipeline_to_scope(
        Scope& scope,
        Pipeline_expression const& pipeline
    )
    {
        scope.pipelines.push_back(Scope_pipeline{ .pipeline = &pipeline, .visible_variable_count = scope.variables.size() });
    }

    Scope_pipeline const* find_scope_pipeline(
        Scope const& scope,
        std::string_view const name
    )
    {
        for (auto iterator = scope.pipelines.rbegin(); iterator != scope.pipelines.rend(); ++iterator)
        {
            if (iterator->pipeline->name == name)
                return &(*iterator);
        }

        return nullptr;
    }

    Pipeline_expression const* find_pipeline_from_scope(
        Scope const& scope,
        std::string_view const name
    )
    {
        Scope_pipeline const* const scope_pipeline = find_scope_pipeline(scope, name);
        return scope_pipeline != nullptr ? scope_pipeline->pipeline : nullptr;
    }

    std::span<Scope_pipeline const> get_pipelines_visible_at_declaration(
        Scope const& scope,
        Scope_pipeline const& scope_pipeline
    )
    {
        std::size_t const index = static_cast<std::size_t>(&scope_pipeline - scope.pipelines.data());
        return std::span<Scope_pipeline const>{ scope.pipelines.data(), index };
    }

    Pipeline_expression const* get_pipeline_from_call_expression(
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        if (!std::holds_alternative<iris::Call_expression>(expression.data))
            return nullptr;

        iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);
        if (call_expression.expression.expression_index >= statement.expressions.size())
            return nullptr;

        iris::Expression const& callee = statement.expressions[call_expression.expression.expression_index];
        if (!std::holds_alternative<iris::Variable_expression>(callee.data))
            return nullptr;

        iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(callee.data);
        return find_pipeline_from_scope(scope, variable_expression.name);
    }

    std::optional<iris::Type_reference> get_pipeline_input_element_type(
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& input_type
    )
    {
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, input_type);
        if (!underlying_type.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Array_slice_type>(underlying_type->data))
        {
            iris::Array_slice_type const& array_slice_type = std::get<iris::Array_slice_type>(underlying_type->data);
            if (array_slice_type.element_type.empty())
                return std::nullopt;

            return array_slice_type.element_type[0];
        }
        else if (std::holds_alternative<iris::Soa_array_view_type>(underlying_type->data))
        {
            iris::Soa_array_view_type const& soa_array_view_type = std::get<iris::Soa_array_view_type>(underlying_type->data);
            if (soa_array_view_type.value_type.empty())
                return std::nullopt;

            return soa_array_view_type.value_type[0];
        }
        else if (std::holds_alternative<iris::Constant_array_type>(underlying_type->data))
        {
            iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(underlying_type->data);
            if (constant_array_type.value_type.empty())
                return std::nullopt;

            return constant_array_type.value_type[0];
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_type->data))
        {
            return iris::get_fixed_capacity_array_value_type(underlying_type.value());
        }

        return std::nullopt;
    }

    std::optional<std::uint64_t> get_pipeline_input_static_capacity(
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& input_type
    )
    {
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, input_type);
        if (!underlying_type.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Constant_array_type>(underlying_type->data))
            return std::get<iris::Constant_array_type>(underlying_type->data).size;

        if (std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_type->data))
            return std::get<iris::Fixed_capacity_array_type>(underlying_type->data).capacity;

        return std::nullopt;
    }

    std::optional<std::string_view> get_pipeline_output_name(
        Pipeline_expression const& pipeline
    )
    {
        for (auto iterator = pipeline.stages.rbegin(); iterator != pipeline.stages.rend(); ++iterator)
        {
            if (iterator->kind == iris::Pipeline_stage_kind::Map && iterator->binding_name.has_value())
                return std::string_view{iterator->binding_name.value()};
        }

        if (pipeline.input_parameter_names.size() == 1)
            return std::string_view{pipeline.input_parameter_names[0]};

        return std::nullopt;
    }

    static std::optional<iris::Source_position> get_pipeline_parameter_source_position(
        Pipeline_expression const& pipeline,
        std::size_t const index
    )
    {
        if (!pipeline.input_parameter_source_positions.has_value() || index >= pipeline.input_parameter_source_positions->size())
            return std::nullopt;

        return (*pipeline.input_parameter_source_positions)[index];
    }

    void add_module_pipelines_to_scope(
        Scope& scope,
        iris::Module const& core_module
    )
    {
        for (Module_declarations const* declarations : { &core_module.internal_declarations, &core_module.export_declarations })
        {
            for (Pipeline_expression const& pipeline : declarations->pipeline_declarations)
                scope.pipelines.push_back(Scope_pipeline{ .pipeline = &pipeline, .visible_variable_count = 0 });
        }
    }

    bool is_pipeline_parameter_mutable(
        Pipeline_expression const& pipeline,
        std::size_t const index
    )
    {
        return index < pipeline.input_parameter_is_mutable.size() && pipeline.input_parameter_is_mutable[index];
    }

    bool is_pipeline_for_each_variable_mutable(
        Pipeline_expression const& pipeline,
        std::string_view const variable_name
    )
    {
        std::optional<std::string_view> const output_name = get_pipeline_output_name(pipeline);
        if (!output_name.has_value() || output_name.value() != variable_name)
            return false;

        for (std::size_t index = 0; index < pipeline.input_parameter_names.size(); ++index)
        {
            if (pipeline.input_parameter_names[index] == variable_name)
                return is_pipeline_parameter_mutable(pipeline, index);
        }

        return false;
    }

    void add_for_each_variables_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        Pipeline_expression const& pipeline,
        std::string_view const variable_name,
        std::optional<iris::Source_position> const variable_source_position,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<iris::Type_reference> const output_type = get_pipeline_output_type(module_name, function_declaration, scope, pipeline, declaration_database);

        add_pipeline_bindings_to_scope(module_name, function_declaration, scope, pipeline, declaration_database);

        if (!output_type.has_value())
            return;

        scope.variables.push_back(
            create_variable(
                std::pmr::string{ variable_name },
                output_type.value(),
                is_pipeline_for_each_variable_mutable(pipeline, variable_name),
                false,
                variable_source_position
            )
        );
    }

    void add_pipeline_parameters_to_scope(
        Scope& scope,
        Pipeline_expression const& pipeline
    )
    {
        for (std::size_t index = 0; index < pipeline.input_parameter_names.size() && index < pipeline.input_parameter_types.size(); ++index)
        {
            scope.variables.push_back(
                create_variable(
                    pipeline.input_parameter_names[index],
                    pipeline.input_parameter_types[index],
                    is_pipeline_parameter_mutable(pipeline, index),
                    false,
                    get_pipeline_parameter_source_position(pipeline, index)
                )
            );
        }
    }

    // Where the binding name of a stage was written, or the start of the stage when that is unknown.
    static std::optional<iris::Source_position> get_pipeline_stage_binding_source_position(
        iris::Pipeline_stage const& stage
    )
    {
        if (stage.binding_name_source_position.has_value())
            return stage.binding_name_source_position;

        if (stage.source_range.has_value())
            return stage.source_range->start;

        return std::nullopt;
    }

    void add_pipeline_stage_binding_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        iris::Pipeline_stage const& stage,
        iris::Declaration_database const& declaration_database
    )
    {
        if (!stage.binding_name.has_value())
            return;

        if (stage.kind == iris::Pipeline_stage_kind::Enumerate)
        {
            scope.variables.push_back(
                create_variable(stage.binding_name.value(), create_integer_type_type_reference(64, false), false, false, get_pipeline_stage_binding_source_position(stage))
            );
            return;
        }

        if (stage.kind != iris::Pipeline_stage_kind::Map)
            return;

        std::optional<iris::Type_reference> const type_reference = get_expression_type(
            module_name,
            function_declaration,
            scope,
            stage.expression,
            std::nullopt,
            declaration_database
        );
        if (!type_reference.has_value())
            return;

        scope.variables.push_back(
            create_variable(
                stage.binding_name.value(),
                type_reference.value(),
                false,
                false,
                get_pipeline_stage_binding_source_position(stage)
            )
        );
    }

    void add_pipeline_bindings_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        Pipeline_expression const& pipeline,
        iris::Declaration_database const& declaration_database
    )
    {
        add_pipeline_parameters_to_scope(scope, pipeline);

        for (iris::Pipeline_stage const& stage : pipeline.stages)
            add_pipeline_stage_binding_to_scope(module_name, function_declaration, scope, stage, declaration_database);
    }

    static constexpr std::array<std::string_view, 10> g_pipeline_sink_names
    {
        "count", "any", "all", "into", "fold", "first", "in_place", "into_fixed", "min_by", "max_by"
    };

    std::span<std::string_view const> get_pipeline_sink_names()
    {
        return g_pipeline_sink_names;
    }

    bool is_pipeline_sink_name(std::string_view const name)
    {
        return std::find(g_pipeline_sink_names.begin(), g_pipeline_sink_names.end(), name) != g_pipeline_sink_names.end();
    }

    // When the expression at `index` is `p(inputs).separate(...)` and `p` is a pipeline in scope.
    static std::optional<Pipeline_separate_call> get_pipeline_separate_call(
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression_index const index
    )
    {
        if (index.expression_index >= statement.expressions.size())
            return std::nullopt;

        iris::Expression const& expression = statement.expressions[index.expression_index];
        if (!std::holds_alternative<iris::Call_expression>(expression.data))
            return std::nullopt;

        iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);
        if (call_expression.expression.expression_index >= statement.expressions.size())
            return std::nullopt;

        iris::Expression const& callee = statement.expressions[call_expression.expression.expression_index];
        if (!std::holds_alternative<iris::Access_expression>(callee.data))
            return std::nullopt;

        iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callee.data);
        if (access_expression.member_name != "separate" || access_expression.expression.expression_index >= statement.expressions.size())
            return std::nullopt;

        if (get_pipeline_from_call_expression(scope, statement, statement.expressions[access_expression.expression.expression_index]) == nullptr)
            return std::nullopt;

        return Pipeline_separate_call
        {
            .call = index,
            .call_expression = &call_expression,
            .scratch_argument = !call_expression.arguments.empty() ? std::optional<iris::Expression_index>{ call_expression.arguments[0] } : std::nullopt,
        };
    }

    std::optional<Pipeline_sink_call> get_pipeline_sink_call(
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        if (!std::holds_alternative<iris::Call_expression>(expression.data))
            return std::nullopt;

        iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);
        if (call_expression.expression.expression_index >= statement.expressions.size())
            return std::nullopt;

        iris::Expression const& callee = statement.expressions[call_expression.expression.expression_index];
        if (!std::holds_alternative<iris::Access_expression>(callee.data))
            return std::nullopt;

        iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callee.data);
        if (access_expression.expression.expression_index >= statement.expressions.size())
            return std::nullopt;

        iris::Expression const& object = statement.expressions[access_expression.expression.expression_index];

        // p.<sink>(inputs)
        if (std::holds_alternative<iris::Variable_expression>(object.data))
        {
            iris::Pipeline_expression const* const pipeline = find_pipeline_from_scope(scope, std::get<iris::Variable_expression>(object.data).name);
            if (pipeline == nullptr)
                return std::nullopt;

            return Pipeline_sink_call
            {
                .pipeline = pipeline,
                .sink_name = access_expression.member_name,
                .pipeline_call = access_expression.expression,
                .call_expression = &call_expression,
                .is_on_pipeline_name = true,
                .input_arguments = call_expression.arguments,
            };
        }

        // p(inputs).separate([scratch]).<sink>(arguments)
        if (std::optional<Pipeline_separate_call> const separate = get_pipeline_separate_call(scope, statement, access_expression.expression); separate.has_value())
        {
            iris::Access_expression const& separate_access = std::get<iris::Access_expression>(statement.expressions[separate->call_expression->expression.expression_index].data);
            iris::Expression const& pipeline_call = statement.expressions[separate_access.expression.expression_index];

            return Pipeline_sink_call
            {
                .pipeline = get_pipeline_from_call_expression(scope, statement, pipeline_call),
                .sink_name = access_expression.member_name,
                .pipeline_call = separate_access.expression,
                .call_expression = &call_expression,
                .is_on_pipeline_name = false,
                .input_arguments = std::get<iris::Call_expression>(pipeline_call.data).arguments,
                .separate = separate,
            };
        }

        // p(inputs).<sink>(arguments)
        iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(scope, statement, object);
        if (pipeline == nullptr)
            return std::nullopt;

        return Pipeline_sink_call
        {
            .pipeline = pipeline,
            .sink_name = access_expression.member_name,
            .pipeline_call = access_expression.expression,
            .call_expression = &call_expression,
            .is_on_pipeline_name = false,
            .input_arguments = std::get<iris::Call_expression>(object.data).arguments,
        };
    }

    std::optional<Separated_pipeline_layout> get_separated_pipeline_layout(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Pipeline_expression const& pipeline,
        iris::Declaration_database const& declaration_database
    )
    {
        Scope binding_scope = scope;
        add_pipeline_bindings_to_scope(module_name, function_declaration, binding_scope, pipeline, declaration_database);

        // Pipeline names never collide with visible variables, so the first match is the binding.
        auto const get_binding_type = [&](std::string_view const name) -> std::optional<iris::Type_reference>
        {
            for (auto iterator = binding_scope.variables.rbegin(); iterator != binding_scope.variables.rend(); ++iterator)
            {
                if (iterator->name == name)
                    return iterator->type;
            }
            return std::nullopt;
        };

        std::optional<std::string_view> const output_name = get_pipeline_output_name(pipeline);
        if (!output_name.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> output_type = get_binding_type(output_name.value());
        if (!output_type.has_value())
            return std::nullopt;

        Separated_pipeline_layout layout
        {
            .stages = {},
            .output_type = std::move(output_type.value()),
        };

        std::optional<std::string_view> element_name =
            pipeline.input_parameter_names.size() == 1 ?
            std::optional<std::string_view>{ pipeline.input_parameter_names[0] } :
            std::nullopt;

        for (iris::Pipeline_stage const& stage : pipeline.stages)
        {
            if (stage.kind == iris::Pipeline_stage_kind::Enumerate)
                return std::nullopt;

            if (stage.kind == iris::Pipeline_stage_kind::Map)
            {
                if (!stage.binding_name.has_value())
                    return std::nullopt;
                element_name = stage.binding_name.value();
            }

            // Several inputs have no single element until a map combines them.
            if (!element_name.has_value())
                return std::nullopt;

            std::optional<iris::Type_reference> element_type = get_binding_type(element_name.value());
            if (!element_type.has_value())
                return std::nullopt;

            bool const is_in_scratch = element_type.value() != layout.output_type;
            if (is_in_scratch)
            {
                if (!layout.scratch_type.has_value())
                    layout.scratch_type = element_type.value();
                else if (layout.scratch_type.value() != element_type.value())
                    layout.has_several_scratch_types = true;
            }

            layout.stages.push_back(Separated_pipeline_stage
            {
                .element_name = element_name.value(),
                .element_type = std::move(element_type.value()),
                .is_in_scratch = is_in_scratch,
            });
        }

        return layout;
    }

    // The type of the initial value of a fold, which is also the type of its result.
    static std::optional<iris::Type_reference> get_pipeline_fold_initial_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        Pipeline_sink_call const& sink_call,
        iris::Declaration_database const& declaration_database
    )
    {
        if (sink_call.sink_name != "fold" || sink_call.call_expression->arguments.empty())
            return std::nullopt;

        iris::Expression_index const initial_index = sink_call.call_expression->arguments[0];
        if (initial_index.expression_index >= statement.expressions.size())
            return std::nullopt;

        return get_expression_type(
            module_name,
            function_declaration,
            scope,
            statement,
            statement.expressions[initial_index.expression_index],
            std::nullopt,
            declaration_database
        );
    }

    std::optional<iris::Type_reference> get_pipeline_fold_lambda_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        Pipeline_sink_call const& sink_call,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<iris::Type_reference> initial_type = get_pipeline_fold_initial_type(module_name, function_declaration, scope, statement, sink_call, declaration_database);
        if (!initial_type.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
        if (!output_type.has_value())
            return std::nullopt;

        std::pmr::vector<iris::Type_reference> input_parameter_types;
        input_parameter_types.push_back(initial_type.value());
        input_parameter_types.push_back(std::move(output_type.value()));

        std::pmr::vector<iris::Type_reference> output_parameter_types;
        output_parameter_types.push_back(std::move(initial_type.value()));

        return create_lambda_type_type_reference(std::move(input_parameter_types), std::move(output_parameter_types));
    }

    bool is_pipeline_key_sink_name(std::string_view const name)
    {
        return name == "min_by" || name == "max_by";
    }

    std::optional<iris::Type_reference> get_pipeline_key_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        Pipeline_sink_call const& sink_call,
        iris::Declaration_database const& declaration_database
    )
    {
        if (!is_pipeline_key_sink_name(sink_call.sink_name) || sink_call.call_expression->arguments.size() != 1)
            return std::nullopt;

        iris::Expression const& key_expression = statement.expressions[sink_call.call_expression->arguments[0].expression_index];

        // lambda (element) => key: the type of the body, with the element in scope.
        if (std::holds_alternative<iris::Lambda_expression>(key_expression.data))
        {
            iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(key_expression.data);
            if (lambda_expression.parameter_names.size() != 1 || lambda_expression.body.expressions.empty())
                return std::nullopt;

            if (lambda_expression.return_type.has_value())
                return lambda_expression.return_type;

            std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
            if (!output_type.has_value())
                return std::nullopt;

            Scope lambda_scope = scope;
            lambda_scope.variables.push_back(create_variable(lambda_expression.parameter_names[0], std::move(output_type.value()), false, false, std::optional<iris::Source_position>{}));

            return get_expression_type(module_name, function_declaration, lambda_scope, lambda_expression.body, lambda_expression.body.expressions[0], std::nullopt, declaration_database);
        }

        // A function or a lambda value: its output type.
        std::optional<iris::Type_reference> const function_type = get_expression_type(module_name, function_declaration, scope, statement, key_expression, std::nullopt, declaration_database);
        if (function_type.has_value() && is_function_pointer(function_type.value()))
        {
            iris::Function_type const& callable_type = std::get<iris::Function_pointer_type>(function_type->data).type;
            if (callable_type.output_parameter_types.size() == 1)
                return callable_type.output_parameter_types[0];
        }
        else if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, function_type); lambda_type.has_value())
        {
            if (lambda_type->output_parameter_types.size() == 1)
                return lambda_type->output_parameter_types[0];
        }

        return std::nullopt;
    }

    std::optional<iris::Type_reference> get_pipeline_key_lambda_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        Pipeline_sink_call const& sink_call,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<iris::Type_reference> key_type = get_pipeline_key_type(module_name, function_declaration, scope, statement, sink_call, declaration_database);
        std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
        if (!key_type.has_value() || !output_type.has_value())
            return std::nullopt;

        std::pmr::vector<iris::Type_reference> input_parameter_types;
        input_parameter_types.push_back(std::move(output_type.value()));

        std::pmr::vector<iris::Type_reference> output_parameter_types;
        output_parameter_types.push_back(std::move(key_type.value()));

        return create_lambda_type_type_reference(std::move(input_parameter_types), std::move(output_parameter_types));
    }

    std::optional<iris::Type_reference> get_pipeline_sink_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        Pipeline_sink_call const& sink_call,
        iris::Declaration_database const& declaration_database
    )
    {
        if (sink_call.sink_name == "fold")
            return get_pipeline_fold_initial_type(module_name, function_declaration, scope, statement, sink_call, declaration_database);

        if (sink_call.sink_name == "first" || is_pipeline_key_sink_name(sink_call.sink_name))
        {
            std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
            if (!output_type.has_value())
                return std::nullopt;

            return create_optional_type_reference({ std::move(output_type.value()) });
        }

        if (sink_call.sink_name == "count")
            return create_integer_type_type_reference(64, false);

        if (sink_call.sink_name == "any" || sink_call.sink_name == "all")
            return create_bool_type_reference();

        if (sink_call.sink_name == "into" || sink_call.sink_name == "in_place")
        {
            std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
            if (!output_type.has_value())
                return std::nullopt;

            return create_array_slice_type_reference({ std::move(output_type.value()) }, true);
        }

        if (sink_call.sink_name == "into_fixed")
        {
            if (sink_call.input_arguments.empty())
                return std::nullopt;

            std::optional<iris::Type_reference> const first_input_type = get_expression_type(module_name, function_declaration, scope, statement, statement.expressions[sink_call.input_arguments[0].expression_index], std::nullopt, declaration_database);
            if (!first_input_type.has_value())
                return std::nullopt;

            std::optional<std::uint64_t> const capacity = get_pipeline_input_static_capacity(declaration_database, first_input_type.value());
            if (!capacity.has_value())
                return std::nullopt;

            std::optional<iris::Type_reference> output_type = get_pipeline_output_type(module_name, function_declaration, scope, *sink_call.pipeline, declaration_database);
            if (!output_type.has_value())
                return std::nullopt;

            return create_fixed_capacity_array_type_reference({ std::move(output_type.value()) }, capacity.value());
        }

        return std::nullopt;
    }

    void add_statement_block_variables_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        std::span<iris::Statement const> const statements,
        iris::Declaration_database const& declaration_database
    )
    {
        for (iris::Statement const& statement : statements)
        {
            if (statement.expressions.empty())
                continue;

            iris::Expression const& expression = statement.expressions[0];

            if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
            {
                iris::Variable_declaration_expression const& data = std::get<iris::Variable_declaration_expression>(expression.data);
                std::optional<iris::Type_reference> const type_reference = get_expression_type(module_name, function_declaration, scope, statement, statement.expressions[data.right_hand_side.expression_index], std::nullopt, declaration_database);
                if (type_reference.has_value())
                    scope.variables.push_back(create_variable(data.name, type_reference.value(), data.is_mutable, false, expression.source_range));
            }
            else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
            {
                iris::Variable_declaration_with_type_expression const& data = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                std::optional<iris::Type_reference> const type_reference = iris::get_variable_declaration_with_type_expression_type(statement, data);
                if (type_reference.has_value())
                    scope.variables.push_back(create_variable(data.name, type_reference.value(), data.is_mutable, false, expression.source_range));
            }
        }
    }

    void add_compile_time_variable_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        iris::Statement const& statement,
        iris::Declaration_database const& declaration_database
    )
    {
        if (statement.expressions.empty() || !std::holds_alternative<iris::Compile_time_expression>(statement.expressions[0].data))
            return;

        iris::Compile_time_expression const& compile_time_expression = std::get<iris::Compile_time_expression>(statement.expressions[0].data);
        iris::Expression const& expression = statement.expressions[compile_time_expression.expression.expression_index];
        if (!std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
            return;

        iris::Variable_declaration_expression const& data = std::get<iris::Variable_declaration_expression>(expression.data);
        std::optional<iris::Type_reference> const type_reference = get_expression_type(module_name, function_declaration, scope, statement, statement.expressions[data.right_hand_side.expression_index], std::nullopt, declaration_database);
        if (type_reference.has_value())
            scope.variables.push_back(create_variable(data.name, type_reference.value(), data.is_mutable, true, expression.source_range));
    }

    std::optional<iris::Type_reference> get_pipeline_output_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Pipeline_expression const& pipeline,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<std::string_view> const output_name = get_pipeline_output_name(pipeline);
        if (!output_name.has_value())
            return std::nullopt;

        Scope pipeline_scope = scope;
        add_pipeline_bindings_to_scope(module_name, function_declaration, pipeline_scope, pipeline, declaration_database);

        Variable const* const variable = find_variable_from_scope(pipeline_scope, output_name.value());
        if (variable == nullptr)
            return std::nullopt;

        return variable->type;
    }

    void process_statements(
        Analysis_result& result,
        iris::Module& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        std::span<Statement> const statements,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        for (Statement& statement : statements)
        {
            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                statement,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
    }

    void process_statement(
        Analysis_result& result,
        iris::Module& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        iris::Statement& statement,
        std::optional<iris::Type_reference> const& expected_statement_type,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::size_t count = statement.expressions.size();
        for (std::size_t index = 0; index < count; ++index)
        {
            std::size_t reverse_index = count - index - 1;
            iris::Expression& expression = statement.expressions[reverse_index];

            std::optional<iris::Statement> new_statement = process_expression(
                result,
                core_module,
                function_declaration,
                scope,
                statement,
                expression,
                reverse_index,
                declaration_database,
                options,
                temporaries_allocator
            );
            if (new_statement.has_value())
            {
                process_statement(
                    result,
                    core_module,
                    function_declaration,
                    scope,
                    new_statement.value(),
                    expected_statement_type,
                    declaration_database,
                    options,
                    temporaries_allocator
                );

                statement = new_statement.value();
                return;
            }
        }
    }

    static void visit_statement_with_local_names(
        iris::Statement& statement,
        std::pmr::vector<std::pmr::string>& local_names,
        std::function<void(iris::Statement&, std::span<std::pmr::string const>)> const& callback
    )
    {
        // The callback can add expressions, which need no visit.
        std::size_t const expression_count = statement.expressions.size();
        callback(statement, local_names);

        for (std::size_t index = 0; index < expression_count; ++index)
        {
            std::size_t const name_count = local_names.size();
            auto& expression_data = statement.expressions[index].data;

            if (iris::Assert_expression* const assert_expression = std::get_if<iris::Assert_expression>(&expression_data))
            {
                visit_statement_with_local_names(assert_expression->statement, local_names, callback);
            }
            else if (iris::Block_expression* const block = std::get_if<iris::Block_expression>(&expression_data))
            {
                visit_statements_with_local_names(block->statements, local_names, callback);
            }
            else if (iris::Constant_array_expression* const array = std::get_if<iris::Constant_array_expression>(&expression_data))
            {
                visit_statements_with_local_names(array->array_data, local_names, callback);
            }
            else if (iris::Lambda_expression* const lambda = std::get_if<iris::Lambda_expression>(&expression_data))
            {
                local_names.insert(local_names.end(), lambda->parameter_names.begin(), lambda->parameter_names.end());
                visit_statement_with_local_names(lambda->body, local_names, callback);
            }
            else if (iris::For_loop_expression* const for_loop = std::get_if<iris::For_loop_expression>(&expression_data))
            {
                visit_statement_with_local_names(for_loop->range_end, local_names, callback);
                local_names.push_back(for_loop->variable_name);
                visit_statements_with_local_names(for_loop->then_statements, local_names, callback);
            }
            else if (iris::For_each_expression* const for_each = std::get_if<iris::For_each_expression>(&expression_data))
            {
                local_names.push_back(for_each->variable_name);
                visit_statements_with_local_names(for_each->then_statements, local_names, callback);
            }
            else if (iris::If_expression* const if_expression = std::get_if<iris::If_expression>(&expression_data))
            {
                for (iris::Condition_statement_pair& pair : if_expression->series)
                {
                    if (pair.condition.has_value())
                        visit_statement_with_local_names(pair.condition.value(), local_names, callback);
                    visit_statements_with_local_names(pair.then_statements, local_names, callback);
                }
            }
            else if (iris::Pipeline_expression* const pipeline = std::get_if<iris::Pipeline_expression>(&expression_data))
            {
                local_names.insert(local_names.end(), pipeline->input_parameter_names.begin(), pipeline->input_parameter_names.end());
                for (iris::Pipeline_stage& stage : pipeline->stages)
                {
                    visit_statement_with_local_names(stage.expression, local_names, callback);
                    if (stage.binding_name.has_value())
                        local_names.push_back(stage.binding_name.value());
                }
            }
            else if (iris::Statement_block_expression* const statement_block = std::get_if<iris::Statement_block_expression>(&expression_data))
            {
                for (iris::Statement& nested_statement : statement_block->statements)
                    visit_statement_with_local_names(nested_statement, local_names, callback);
                visit_statement_with_local_names(statement_block->result, local_names, callback);
            }
            else if (iris::Switch_expression* const switch_expression = std::get_if<iris::Switch_expression>(&expression_data))
            {
                for (iris::Switch_case_expression_pair& pair : switch_expression->cases)
                {
                    if (pair.binding_name.has_value())
                        local_names.push_back(pair.binding_name.value());
                    visit_statements_with_local_names(pair.statements, local_names, callback);
                    local_names.resize(name_count);
                }
            }
            else if (iris::Ternary_condition_expression* const ternary = std::get_if<iris::Ternary_condition_expression>(&expression_data))
            {
                visit_statement_with_local_names(ternary->then_statement, local_names, callback);
                visit_statement_with_local_names(ternary->else_statement, local_names, callback);
            }
            else if (iris::While_loop_expression* const while_loop = std::get_if<iris::While_loop_expression>(&expression_data))
            {
                visit_statement_with_local_names(while_loop->condition, local_names, callback);
                visit_statements_with_local_names(while_loop->then_statements, local_names, callback);
            }

            local_names.resize(name_count);
        }

        // The statements after this one can use the variables that it declares.
        for (std::size_t index = 0; index < expression_count; ++index)
        {
            auto const& expression_data = statement.expressions[index].data;
            if (iris::Variable_declaration_expression const* const declaration = std::get_if<iris::Variable_declaration_expression>(&expression_data))
                local_names.push_back(declaration->name);
            else if (iris::Variable_declaration_with_type_expression const* const declaration_with_type = std::get_if<iris::Variable_declaration_with_type_expression>(&expression_data))
                local_names.push_back(declaration_with_type->name);
            else if (iris::Pipeline_expression const* const pipeline = std::get_if<iris::Pipeline_expression>(&expression_data))
                local_names.push_back(pipeline->name);
        }
    }

    void visit_statements_with_local_names(
        std::span<iris::Statement> const statements,
        std::pmr::vector<std::pmr::string>& local_names,
        std::function<void(iris::Statement&, std::span<std::pmr::string const>)> const& callback
    )
    {
        std::size_t const name_count = local_names.size();
        for (iris::Statement& statement : statements)
            visit_statement_with_local_names(statement, local_names, callback);
        local_names.resize(name_count);
    }

    std::pmr::vector<std::pmr::string> get_all_local_names(
        iris::Function_declaration const& function_declaration,
        iris::Function_definition const& function_definition
    )
    {
        std::pmr::vector<std::pmr::string> all_names{ function_declaration.input_parameter_names };
        std::size_t const parameter_count = all_names.size();

        auto const add_names = [&](iris::Statement const&, std::span<std::pmr::string const> const local_names) -> void
        {
            for (std::pmr::string const& name : local_names)
            {
                if (std::find(all_names.begin(), all_names.end(), name) == all_names.end())
                    all_names.push_back(name);
            }
        };

        // Nothing is changed. An empty statement at the end sees the variables of the statements before it.
        std::pmr::vector<iris::Statement> statements{ function_definition.statements };
        statements.push_back({});
        std::pmr::vector<std::pmr::string> local_names{ all_names.begin(), all_names.begin() + parameter_count };
        visit_statements_with_local_names(statements, local_names, add_names);

        return all_names;
    }

    // Capture analysis. A lambda body may reference three kinds of name: its own
    // parameters, variables it declares itself, and variables from the enclosing scope.
    // Only the third kind has to travel in the lambda user_data, so those are what we
    // record. Names are collected in first-reference order so that code generation can
    // lay out the environment struct deterministically.
    struct Capture_collector
    {
        // Names visible from outside the lambda. Null records every name that is not bound.
        std::pmr::vector<std::pmr::string> const* enclosing_names;
        // Pipelines visible from outside the lambda.
        std::span<Scope_pipeline const> enclosing_pipelines;
        // Names bound by the lambda itself: parameters, then body-local declarations.
        std::pmr::vector<std::pmr::string> bound_names;
        // Pipelines declared inside the lambda. Their stages are collected where they are declared.
        std::pmr::vector<Scope_pipeline> bound_pipelines;
        std::pmr::vector<std::pmr::string> captured_names;

        bool is_bound(std::string_view const name) const
        {
            return std::find(bound_names.begin(), bound_names.end(), name) != bound_names.end();
        }

        bool is_enclosing(std::string_view const name) const
        {
            return enclosing_names == nullptr || std::find(enclosing_names->begin(), enclosing_names->end(), name) != enclosing_names->end();
        }

        void record_reference(std::string_view const name)
        {
            if (is_bound(name) || !is_enclosing(name))
                return;

            if (std::find(captured_names.begin(), captured_names.end(), name) != captured_names.end())
                return;

            captured_names.push_back(std::pmr::string{name});
        }

        // A name that refers to an enclosing pipeline consumes it: its expansion, written here,
        // reads what the pipeline's stages read.
        void record_pipeline_reference(std::string_view const name)
        {
            if (is_bound(name))
                return;

            for (Scope_pipeline const& bound_pipeline : bound_pipelines)
            {
                if (bound_pipeline.pipeline->name == name)
                    return;
            }

            for (std::size_t index = enclosing_pipelines.size(); index > 0; --index)
            {
                Scope_pipeline const& scope_pipeline = enclosing_pipelines[index - 1];
                if (scope_pipeline.pipeline->name != name)
                    continue;

                std::pmr::vector<std::pmr::string> const free_names = get_pipeline_free_names(
                    *scope_pipeline.pipeline,
                    enclosing_pipelines.subspan(0, index - 1)
                );
                for (std::pmr::string const& free_name : free_names)
                    record_reference(free_name);

                return;
            }
        }
    };

    void collect_captures_from_statement(Capture_collector& collector, iris::Statement& statement);

    void collect_captures_from_statement(Capture_collector& collector, iris::Statement const& statement)
    {
        // The collector only writes into nested lambdas' capture lists, so a copy is enough when
        // the caller has no mutable statement.
        iris::Statement copy = statement;
        collect_captures_from_statement(collector, copy);
    }

    std::pmr::vector<std::pmr::string> get_pipeline_free_names(
        Pipeline_expression const& pipeline,
        std::span<Scope_pipeline const> const enclosing_pipelines
    )
    {
        Capture_collector collector
        {
            .enclosing_names = nullptr,
            .enclosing_pipelines = enclosing_pipelines,
        };

        collector.bound_names.insert(collector.bound_names.end(), pipeline.input_parameter_names.begin(), pipeline.input_parameter_names.end());

        for (iris::Pipeline_stage const& stage : pipeline.stages)
        {
            if (!stage.expression.expressions.empty())
                collect_captures_from_statement(collector, stage.expression);

            if (stage.binding_name.has_value())
                collector.bound_names.push_back(stage.binding_name.value());
        }

        return std::move(collector.captured_names);
    }

    std::pmr::vector<std::pmr::string> get_statement_free_names(
        iris::Statement const& statement
    )
    {
        Capture_collector collector
        {
            .enclosing_names = nullptr,
        };

        collect_captures_from_statement(collector, statement);
        return std::move(collector.captured_names);
    }

    void collect_captures_from_expression(
        Capture_collector& collector,
        iris::Statement& statement,
        iris::Expression& expression
    )
    {
        if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            iris::Variable_expression const& data = std::get<iris::Variable_expression>(expression.data);
            collector.record_reference(data.name);
            collector.record_pipeline_reference(data.name);
            return;
        }

        if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            // A nested lambda gets its own capture set, computed against everything visible
            // at this point. Whatever it captures from our enclosing scope, rather than from
            // a name we bind ourselves, must also travel in our own environment.
            iris::Lambda_expression& nested = std::get<iris::Lambda_expression>(expression.data);

            if (collector.enclosing_names == nullptr)
            {
                // Collecting free names: everything the nested body reads that it does not bind.
                Capture_collector nested_collector
                {
                    .enclosing_names = nullptr,
                    .enclosing_pipelines = collector.enclosing_pipelines,
                };
                nested_collector.bound_names.insert(nested_collector.bound_names.end(), nested.parameter_names.begin(), nested.parameter_names.end());
                collect_captures_from_statement(nested_collector, nested.body);

                for (std::pmr::string const& name : nested_collector.captured_names)
                    collector.record_reference(name);

                return;
            }

            std::pmr::vector<std::pmr::string> nested_enclosing{*collector.enclosing_names};
            nested_enclosing.insert(nested_enclosing.end(), collector.bound_names.begin(), collector.bound_names.end());

            std::pmr::vector<Scope_pipeline> nested_enclosing_pipelines{ collector.enclosing_pipelines.begin(), collector.enclosing_pipelines.end() };
            nested_enclosing_pipelines.insert(nested_enclosing_pipelines.end(), collector.bound_pipelines.begin(), collector.bound_pipelines.end());

            compute_lambda_captures(nested, nested_enclosing, nested_enclosing_pipelines);

            if (nested.captured_variables.has_value())
            {
                for (std::pmr::string const& captured_name : nested.captured_variables.value())
                    collector.record_reference(captured_name);
            }

            return;
        }

        if (std::holds_alternative<iris::Assert_expression>(expression.data))
        {
            collect_captures_from_statement(collector, std::get<iris::Assert_expression>(expression.data).statement);
            return;
        }

        // Passes create statement blocks; their locals are only visible inside them, like a block's.
        if (std::holds_alternative<iris::Statement_block_expression>(expression.data))
        {
            iris::Statement_block_expression& data = std::get<iris::Statement_block_expression>(expression.data);
            std::size_t const bound_count = collector.bound_names.size();
            for (iris::Statement& nested_statement : data.statements)
                collect_captures_from_statement(collector, nested_statement);
            collect_captures_from_statement(collector, data.result);
            collector.bound_names.resize(bound_count);
            return;
        }

        // Recurse into the nested statements that other expression kinds own.
        if (std::holds_alternative<iris::Block_expression>(expression.data))
        {
            iris::Block_expression& data = std::get<iris::Block_expression>(expression.data);
            for (iris::Statement& nested_statement : data.statements)
                collect_captures_from_statement(collector, nested_statement);
            return;
        }

        if (std::holds_alternative<iris::If_expression>(expression.data))
        {
            iris::If_expression& data = std::get<iris::If_expression>(expression.data);
            for (iris::Condition_statement_pair& serie : data.series)
            {
                if (serie.condition.has_value())
                    collect_captures_from_statement(collector, serie.condition.value());

                for (iris::Statement& nested_statement : serie.then_statements)
                    collect_captures_from_statement(collector, nested_statement);
            }
            return;
        }

        if (std::holds_alternative<iris::For_loop_expression>(expression.data))
        {
            iris::For_loop_expression& data = std::get<iris::For_loop_expression>(expression.data);
            collect_captures_from_statement(collector, data.range_end);
            collector.bound_names.push_back(data.variable_name);
            for (iris::Statement& nested_statement : data.then_statements)
                collect_captures_from_statement(collector, nested_statement);
            return;
        }

        if (std::holds_alternative<iris::For_each_expression>(expression.data))
        {
            iris::For_each_expression& data = std::get<iris::For_each_expression>(expression.data);
            collector.bound_names.push_back(data.variable_name);
            for (iris::Statement& nested_statement : data.then_statements)
                collect_captures_from_statement(collector, nested_statement);
            return;
        }

        if (std::holds_alternative<iris::Pipeline_expression>(expression.data))
        {
            iris::Pipeline_expression& data = std::get<iris::Pipeline_expression>(expression.data);
            collector.bound_names.insert(collector.bound_names.end(), data.input_parameter_names.begin(), data.input_parameter_names.end());
            for (iris::Pipeline_stage& stage : data.stages)
            {
                collect_captures_from_statement(collector, stage.expression);
                if (stage.binding_name.has_value())
                    collector.bound_names.push_back(stage.binding_name.value());
            }
            collector.bound_pipelines.push_back(Scope_pipeline{ .pipeline = &data, .visible_variable_count = 0 });
            return;
        }

        // The branches of a ternary and the cases of a switch are statements of their own, so the
        // names they read are not in this statement's expressions.
        if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
        {
            iris::Ternary_condition_expression& data = std::get<iris::Ternary_condition_expression>(expression.data);
            collect_captures_from_statement(collector, data.then_statement);
            collect_captures_from_statement(collector, data.else_statement);
            return;
        }

        if (std::holds_alternative<iris::Switch_expression>(expression.data))
        {
            iris::Switch_expression& data = std::get<iris::Switch_expression>(expression.data);
            for (iris::Switch_case_expression_pair& pair : data.cases)
            {
                std::size_t const bound_count = collector.bound_names.size();
                if (pair.binding_name.has_value())
                    collector.bound_names.push_back(pair.binding_name.value());
                for (iris::Statement& nested_statement : pair.statements)
                    collect_captures_from_statement(collector, nested_statement);
                collector.bound_names.resize(bound_count);
            }
            return;
        }

        if (std::holds_alternative<iris::While_loop_expression>(expression.data))
        {
            iris::While_loop_expression& data = std::get<iris::While_loop_expression>(expression.data);
            collect_captures_from_statement(collector, data.condition);
            for (iris::Statement& nested_statement : data.then_statements)
                collect_captures_from_statement(collector, nested_statement);
            return;
        }
    }

    void collect_captures_from_statement(
        Capture_collector& collector,
        iris::Statement& statement
    )
    {
        // Expressions are stored flattened with index references, so a single pass over the
        // vector reaches every sub-expression of this statement exactly once.
        for (iris::Expression& expression : statement.expressions)
            collect_captures_from_expression(collector, statement, expression);

        // A variable declared by this statement shadows the enclosing scope from here on.
        for (iris::Expression& expression : statement.expressions)
        {
            if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
            {
                iris::Variable_declaration_expression const& data = std::get<iris::Variable_declaration_expression>(expression.data);
                collector.bound_names.push_back(data.name);
            }
            else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
            {
                iris::Variable_declaration_with_type_expression const& data = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                collector.bound_names.push_back(data.name);
            }
        }
    }

    void compute_lambda_captures(
        iris::Lambda_expression& lambda_expression,
        std::pmr::vector<std::pmr::string> const& enclosing_names,
        std::span<Scope_pipeline const> const enclosing_pipelines
    )
    {
        Capture_collector collector
        {
            .enclosing_names = &enclosing_names,
            .enclosing_pipelines = enclosing_pipelines,
        };

        collector.bound_names.insert(
            collector.bound_names.end(),
            lambda_expression.parameter_names.begin(),
            lambda_expression.parameter_names.end()
        );

        collect_captures_from_statement(collector, lambda_expression.body);

        lambda_expression.captured_variables = std::move(collector.captured_names);
    }

    std::optional<iris::Statement> process_expression(
        Analysis_result& result,
        iris::Module& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        iris::Statement& statement,
        iris::Expression& expression,
        std::size_t const expression_index,
        iris::Declaration_database& declaration_database,
        Analysis_options const& options,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        if (std::holds_alternative<iris::Block_expression>(expression.data))
        {
            iris::Block_expression& data = std::get<iris::Block_expression>(expression.data);
            process_block(
                result,
                core_module,
                function_declaration,
                scope,
                data.statements,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            iris::Constant_array_expression& data = std::get<iris::Constant_array_expression>(expression.data);
            process_statements(
                result,
                core_module,
                function_declaration,
                scope,
                data.array_data,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::For_loop_expression>(expression.data))
        {
            iris::For_loop_expression& data = std::get<iris::For_loop_expression>(expression.data);

            std::optional<iris::Type_reference> const type_reference = get_expression_type(core_module.name, nullptr, scope, statement, statement.expressions[data.range_begin.expression_index], std::nullopt, declaration_database);
            if (type_reference.has_value())
            {
                scope.variables.push_back(
                    create_variable(data.variable_name, type_reference.value(), true, false, expression.source_range)
                );
            }

            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                data.range_end,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
            process_block(
                result,
                core_module,
                function_declaration,
                scope,
                data.then_statements,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::For_each_expression>(expression.data))
        {
            iris::For_each_expression& data = std::get<iris::For_each_expression>(expression.data);

            std::size_t const original_count = scope.variables.size();

            iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(
                scope,
                statement,
                statement.expressions[data.range_expression.expression_index]
            );
            if (pipeline != nullptr)
            {
                std::optional<iris::Source_position> const variable_source_position =
                    data.variable_name_source_position.has_value() ?
                    data.variable_name_source_position :
                    (expression.source_range.has_value() ? std::optional<iris::Source_position>{ expression.source_range->start } : std::nullopt);

                add_for_each_variables_to_scope(core_module.name, function_declaration, scope, *pipeline, data.variable_name, variable_source_position, declaration_database);
            }

            process_block(
                result,
                core_module,
                function_declaration,
                scope,
                data.then_statements,
                declaration_database,
                options,
                temporaries_allocator
            );

            while (scope.variables.size() > original_count)
                scope.variables.pop_back();
        }
        else if (std::holds_alternative<iris::Pipeline_expression>(expression.data))
        {
            iris::Pipeline_expression& data = std::get<iris::Pipeline_expression>(expression.data);

            std::size_t const original_count = scope.variables.size();

            add_pipeline_parameters_to_scope(scope, data);

            // Each stage sees the parameters and every earlier map binding.
            for (iris::Pipeline_stage& stage : data.stages)
            {
                if (stage.kind == iris::Pipeline_stage_kind::Enumerate)
                {
                    add_pipeline_stage_binding_to_scope(core_module.name, function_declaration, scope, stage, declaration_database);
                    continue;
                }

                process_statement(
                    result,
                    core_module,
                    function_declaration,
                    scope,
                    stage.expression,
                    std::nullopt,
                    declaration_database,
                    options,
                    temporaries_allocator
                );

                add_pipeline_stage_binding_to_scope(core_module.name, function_declaration, scope, stage, declaration_database);
            }

            while (scope.variables.size() > original_count)
                scope.variables.pop_back();

            add_pipeline_to_scope(scope, data);
        }
        else if (std::holds_alternative<iris::Function_expression>(expression.data))
        {
            iris::Function_expression& data = std::get<iris::Function_expression>(expression.data);
            process_function(
                result,
                core_module,
                data.declaration,
                data.definition, // TODO pass scope?
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            iris::Lambda_expression& data = std::get<iris::Lambda_expression>(expression.data);

            // Record which enclosing variables the body reads, so that code generation knows
            // what to place in the lambda environment.
            std::pmr::vector<std::pmr::string> enclosing_names;
            enclosing_names.reserve(scope.variables.size());
            for (Variable const& variable : scope.variables)
                enclosing_names.push_back(variable.name);

            compute_lambda_captures(data, enclosing_names, scope.pipelines);

            // Analyse the body with the lambda parameters in scope. Parameter types come from
            // the lambda's own resolved type, which needs the expected type from the context;
            // when that is unavailable the parameters are still bound so that references to
            // them are not mistaken for captures or unknown names.
            std::optional<Type_info> const lambda_type_info = get_expression_type_info(
                core_module.name,
                function_declaration,
                scope,
                statement,
                expression,
                std::nullopt,
                declaration_database
            );

            std::optional<iris::Lambda_type> const lambda_type =
                lambda_type_info.has_value() ?
                resolve_lambda_type(declaration_database, lambda_type_info->type) :
                std::nullopt;

            std::size_t const original_count = scope.variables.size();

            for (std::size_t index = 0; index < data.parameter_names.size(); ++index)
            {
                std::optional<iris::Type_reference> parameter_type =
                    (index < data.parameter_types.size() && data.parameter_types[index].has_value()) ?
                    data.parameter_types[index] :
                    std::nullopt;

                if (!parameter_type.has_value() && lambda_type.has_value() && index < lambda_type->input_parameter_types.size())
                    parameter_type = lambda_type->input_parameter_types[index];

                scope.variables.push_back(
                    create_variable(
                        data.parameter_names[index],
                        parameter_type.has_value() ? parameter_type.value() : iris::Type_reference{},
                        false,
                        false,
                        expression.source_range
                    )
                );
            }

            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                data.body,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );

            while (scope.variables.size() > original_count)
                scope.variables.pop_back();
        }
        else if (std::holds_alternative<iris::Instance_call_expression>(expression.data))
        {
            iris::Instance_call_expression& data = std::get<iris::Instance_call_expression>(expression.data);
            process_statements(
                result,
                core_module,
                function_declaration,
                scope,
                data.arguments,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::If_expression>(expression.data))
        {
            iris::If_expression& data = std::get<iris::If_expression>(expression.data);
            for (iris::Condition_statement_pair& serie : data.series)
            {
                if (serie.condition.has_value())
                {
                    process_statement(
                        result,
                        core_module,
                        function_declaration,
                        scope,
                        serie.condition.value(),
                        std::nullopt,
                        declaration_database,
                        options,
                        temporaries_allocator
                    );
                }

                process_block(
                    result,
                    core_module,
                    function_declaration,
                    scope,
                    serie.then_statements,
                    declaration_database,
                    options,
                    temporaries_allocator
                );
            }
        }
        else if (std::holds_alternative<iris::Switch_expression>(expression.data))
        {
            iris::Switch_expression& data = std::get<iris::Switch_expression>(expression.data);
            for (iris::Switch_case_expression_pair& serie : data.cases)
            {
                std::size_t const original_count = scope.variables.size();
                add_switch_case_binding_to_scope(core_module.name, function_declaration, scope, statement, data, serie, declaration_database);

                process_block(
                    result,
                    core_module,
                    function_declaration,
                    scope,
                    serie.statements,
                    declaration_database,
                    options,
                    temporaries_allocator
                );

                scope.variables.erase(scope.variables.begin() + original_count, scope.variables.end());
            }
        }
        else if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
        {
            iris::Ternary_condition_expression& data = std::get<iris::Ternary_condition_expression>(expression.data);
            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                data.then_statement,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                data.else_statement,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
        {
            iris::Variable_declaration_expression& data = std::get<iris::Variable_declaration_expression>(expression.data);
            std::optional<iris::Type_reference> const type_reference = get_expression_type(core_module.name, nullptr, scope, statement, statement.expressions[data.right_hand_side.expression_index], std::nullopt, declaration_database);
            if (type_reference.has_value())
                scope.variables.push_back(
                    create_variable(data.name, type_reference.value(), data.is_mutable, false, expression.source_range)
                );
            
            // TODO error if type is nullopt
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
        {
            iris::Variable_declaration_with_type_expression& data = std::get<iris::Variable_declaration_with_type_expression>(expression.data);

            std::optional<iris::Type_reference> const variable_type = iris::get_variable_declaration_with_type_expression_type(statement, data);
            if (variable_type.has_value())
            {
                scope.variables.push_back(
                    create_variable(data.name, std::move(variable_type.value()), data.is_mutable, false, expression.source_range)
                );
            }
        }
        else if (std::holds_alternative<iris::While_loop_expression>(expression.data))
        {
            iris::While_loop_expression& data = std::get<iris::While_loop_expression>(expression.data);
            process_statement(
                result,
                core_module,
                function_declaration,
                scope,
                data.condition,
                std::nullopt,
                declaration_database,
                options,
                temporaries_allocator
            );
            process_block(
                result,
                core_module,
                function_declaration,
                scope,
                data.then_statements,
                declaration_database,
                options,
                temporaries_allocator
            );
        }

        return std::nullopt;
    }

    std::optional<iris::Type_reference> get_expression_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const& expected_statement_type,
        iris::Declaration_database const& declaration_database
    )
    {
        if (statement.expressions.empty())
            return std::nullopt;

        return get_expression_type(
            module_name,
            function_declaration,
            scope,
            statement,
            statement.expressions[0],
            expected_statement_type,
            declaration_database
        );
    }

    
    std::optional<iris::Function_type> get_function_type_to_call(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        iris::Declaration_database const& declaration_database
    )
    {
        // The callable expression can be a plain variable that names a function, a module
        // qualified access such as 'my_module.my_function', a function pointer variable, and so on.
        // All of these evaluate to a function pointer type, so ask for the expression type instead
        // of pattern matching on each expression kind.
        std::optional<iris::Type_reference> const callable_type = get_expression_type(
            module_name,
            nullptr,
            scope,
            statement,
            expression,
            std::nullopt,
            declaration_database
        );
        if (!callable_type.has_value())
            return std::nullopt;

        // A lambda-typed value is callable through the function pointer in its struct, so its
        // signature is the lambda's own signature.
        if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, callable_type); lambda_type.has_value())
        {
            return iris::Function_type
            {
                .input_parameter_types = lambda_type->input_parameter_types,
                .output_parameter_types = lambda_type->output_parameter_types,
                .is_variadic = false,
            };
        }

        std::optional<iris::Type_reference> const underlying_callable_type = get_underlying_type(
            declaration_database,
            callable_type.value()
        );
        if (!underlying_callable_type.has_value())
            return std::nullopt;

        if (!std::holds_alternative<iris::Function_pointer_type>(underlying_callable_type->data))
            return std::nullopt;

        iris::Function_pointer_type const& function_pointer_type = std::get<iris::Function_pointer_type>(underlying_callable_type->data);
        return function_pointer_type.type;
    }

    std::optional<iris::Type_reference> get_type_to_instantiate(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_statement_type,
        iris::Declaration_database const& declaration_database
    )
    {
        std::uint64_t expression_index = statement.expressions.size();
        for (std::size_t index = 0; index < statement.expressions.size(); ++index)
        {
            if (&statement.expressions[index] == &expression)
            {
                expression_index = index;
                break;
            }
        }

        if (expression_index == statement.expressions.size())
            return std::nullopt;

        if (expression_index == 0 && expected_statement_type.has_value())
            return expected_statement_type;

        for (std::size_t index = 0; index < statement.expressions.size(); ++index)
        {
            iris::Expression const& current_expression = statement.expressions[index];
            
            if (std::holds_alternative<iris::Assignment_expression>(current_expression.data))
            {
                iris::Assignment_expression const& assignment_expression = std::get<iris::Assignment_expression>(current_expression.data);

                if (assignment_expression.right_hand_side.expression_index == expression_index)
                {
                    std::optional<iris::Type_reference> const left_hand_side_type = get_expression_type(
                        module_name,
                        function_declaration,
                        scope,
                        statement,
                        statement.expressions[assignment_expression.left_hand_side.expression_index],
                        std::nullopt,
                        declaration_database
                    );
                    return left_hand_side_type;
                }
            }
            else if (std::holds_alternative<iris::Call_expression>(current_expression.data))
            {
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(current_expression.data);

                for (std::size_t argument_index = 0; argument_index < call_expression.arguments.size(); ++argument_index)
                {
                    iris::Expression_index const& argument_expression = call_expression.arguments[argument_index];
                    if (argument_expression.expression_index == expression_index)
                    {
                        std::optional<iris::Function_type> const function_type_to_call = get_function_type_to_call(
                            module_name,
                            scope,
                            statement,
                            statement.expressions[call_expression.expression.expression_index],
                            declaration_database
                        );
                        if (function_type_to_call.has_value() && argument_index < function_type_to_call->input_parameter_types.size())
                            return function_type_to_call->input_parameter_types[argument_index];
                        else
                            return std::nullopt;
                    }
                }
            }
            else if (std::holds_alternative<iris::Instantiate_expression>(current_expression.data))
            {
                iris::Instantiate_expression const& parent_instantiate_expression = std::get<iris::Instantiate_expression>(current_expression.data);

                for (iris::Instantiate_member_value_pair const& member : parent_instantiate_expression.members)
                {
                    if (member.value.expression_index == expression_index)
                    {
                        std::optional<iris::Type_reference> const current_expression_type = get_type_to_instantiate(
                            module_name,
                            function_declaration,
                            scope,
                            statement,
                            current_expression,
                            expected_statement_type,
                            declaration_database
                        );
                        if (!current_expression_type.has_value())
                            return std::nullopt;

                        {
                            std::optional<iris::Type_reference> const underlying_expression_type = get_underlying_type(
                                declaration_database,
                                current_expression_type.value()
                            );
                            if (underlying_expression_type.has_value() && std::holds_alternative<iris::Type_instance>(underlying_expression_type->data))
                            {
                                iris::Type_instance const& type_instance = std::get<iris::Type_instance>(underlying_expression_type->data);
                                iris::Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, type_instance);
                                if (std::holds_alternative<iris::Struct_declaration>(storage.data))
                                {
                                    iris::Struct_declaration const& struct_declaration = std::get<iris::Struct_declaration>(storage.data);

                                    auto const location = std::find_if(
                                        struct_declaration.member_names.begin(),
                                        struct_declaration.member_names.end(),
                                        [&](std::pmr::string const& member_name) -> bool {
                                            return member_name == member.member_name;
                                        }
                                    );
                                    if (location != struct_declaration.member_names.end())
                                    {
                                        std::size_t const member_index = std::distance(struct_declaration.member_names.begin(), location);
                                        return struct_declaration.member_types[member_index];
                                    }
                                }
                                else if (std::holds_alternative<iris::Union_declaration>(storage.data))
                                {
                                    return get_declaration_member_type(Declaration{ .data = &std::get<iris::Union_declaration>(storage.data) }, member.member_name);
                                }
                                else if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
                                {
                                    return get_member_type(std::get<iris::Tagged_union_declaration>(storage.data), member.member_name);
                                }
                                return std::nullopt;
                            }
                        }

                        std::optional<Declaration> const& declaration = find_underlying_declaration(declaration_database, current_expression_type.value());
                        if (!declaration.has_value())
                            return std::nullopt;

                        std::optional<iris::Type_reference> const current_member_type = get_declaration_member_type(
                            declaration.value(),
                            member.member_name
                        );

                        return current_member_type;
                    }
                }
            }
            else if (std::holds_alternative<iris::Return_expression>(current_expression.data))
            {
                iris::Return_expression const& return_expression = std::get<iris::Return_expression>(current_expression.data);
                if (return_expression.expression.has_value() && return_expression.expression->expression_index == expression_index)
                {
                    if (function_declaration != nullptr && !function_declaration->type.output_parameter_types.empty())
                        return function_declaration->type.output_parameter_types[0];
                    else
                        return std::nullopt;
                }
            }
            else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(current_expression.data))
            {
                iris::Variable_declaration_with_type_expression const& declaration_expression = std::get<iris::Variable_declaration_with_type_expression>(current_expression.data);
                if (declaration_expression.right_hand_side.expression_index == expression_index)
                    return iris::get_variable_declaration_with_type_expression_type(statement, declaration_expression);
            }
        }

        return std::nullopt;
    }

    Type_info create_type_info(iris::Type_reference type, bool is_mutable)
    {
        return Type_info
        {
            .type = std::move(type),
            .is_mutable = is_mutable,
        };
    }

    std::optional<Type_info> create_type_info(std::optional<iris::Type_reference> type, bool is_mutable)
    {
        if (!type.has_value())
            return std::nullopt;

        return Type_info
        {
            .type = std::move(type.value()),
            .is_mutable = is_mutable,
        };
    }

    std::pmr::string get_type_module_name(
        std::string_view const declaration_module_name,
        std::string_view const declaration_name
    )
    {
        std::optional<iris::Custom_type_reference> const type_instance_reference = unmangle_type_instance_name(declaration_name);
        if (type_instance_reference.has_value())
            return type_instance_reference->module_reference.name;
        return std::pmr::string{declaration_module_name};
    }

    bool is_module_visible_from(
        iris::Declaration_database const& declaration_database,
        std::string_view const current_module_name,
        std::string_view const declaration_module_name
    )
    {
        if (declaration_module_name == current_module_name)
            return true;

        // The dependencies of a module are not registered while its own declarations are still
        // being added, so a missing entry means "cannot tell" rather than "not visible".
        auto const dependencies_location = declaration_database.dependencies.find(std::pmr::string{current_module_name});
        if (dependencies_location == declaration_database.dependencies.end())
            return true;

        iris::Module_dependencies const& dependencies = *dependencies_location->second;
        return find_import_module_with_module_name(dependencies, declaration_module_name) != nullptr;
    }

    std::optional<std::pmr::string> find_implicit_function_module(
        iris::Declaration_database const& declaration_database,
        Declaration const& receiver_declaration,
        std::string_view const member_name
    )
    {
        auto const declares_function = [&](std::string_view const module_name) -> bool
        {
            std::optional<Declaration> const declaration = find_underlying_declaration(
                declaration_database,
                module_name,
                member_name
            );
            return declaration.has_value() && std::holds_alternative<iris::Function_declaration const*>(declaration->data);
        };

        if (declares_function(receiver_declaration.module_name))
            return std::pmr::string{receiver_declaration.module_name};

        // A generic instance lives in the module that instantiated it, but its functions are
        // declared in the module the type constructor came from.
        std::pmr::string const origin_module_name = get_type_module_name(
            receiver_declaration.module_name,
            get_declaration_name(receiver_declaration)
        );
        if (origin_module_name != receiver_declaration.module_name && declares_function(origin_module_name))
            return origin_module_name;

        return std::nullopt;
    }

    std::optional<Type_info> get_implicit_function_type(
        iris::Declaration_database const& declaration_database,
        std::string_view const current_module_name,
        std::string_view const declaration_module_name,
        std::string_view const member_name
    )
    {
        std::optional<Declaration> const implicit_declaration = find_underlying_declaration(
            declaration_database,
            declaration_module_name,
            member_name
        );
        if (!implicit_declaration.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Function_declaration const*>(implicit_declaration->data))
        {
            // Method-call sugar is rewritten into a qualified call by the implicit function pass,
            // which can only name modules that are imported here. Accepting a module that is only
            // reachable transitively would push the failure into code generation.
            if (!is_module_visible_from(declaration_database, current_module_name, declaration_module_name))
                return std::nullopt;

            iris::Function_declaration const& implicit_function_declaration = *std::get<iris::Function_declaration const*>(implicit_declaration->data);
            return Type_info
            {
                .type = create_function_type_type_reference(implicit_function_declaration.type, implicit_function_declaration.input_parameter_names, implicit_function_declaration.output_parameter_names),
                .is_mutable = false,
            };
        }

        return std::nullopt;
    }

     std::optional<Type_info> get_instanced_function_type(
        iris::Declaration_database const& declaration_database,
        Instance_call_key const& key
    )
    {
        Function_constructor const* const function_constructor = get_function_constructor(declaration_database, key.module_name, key.function_constructor_name);
        if (function_constructor == nullptr)
            return std::nullopt;

        Function_expression const* function_expression = nullptr;
        std::size_t function_expression_count = 0;

        auto const process_expression = [&](Expression const& expression, [[maybe_unused]] Statement const& statement) -> bool {
            if (std::holds_alternative<Function_expression>(expression.data))
            {
                ++function_expression_count;
                function_expression = &std::get<Function_expression>(expression.data);
            }

            return false;
        };
        visit_expressions(function_constructor->statements, process_expression);

        if (function_expression_count != 1 || function_expression == nullptr)
            return std::nullopt;

        Function_type function_type = function_expression->declaration.type;
        if (!replace_parameter_types_by_instance_arguments(function_type, function_constructor->parameters, key.arguments))
            return std::nullopt;

        return Type_info
        {
            .type = create_function_type_type_reference(
                std::move(function_type),
                function_expression->declaration.input_parameter_names,
                function_expression->declaration.output_parameter_names
            ),
            .is_mutable = false,
        };
    }

    // Resolves a type reference to the lambda signature it denotes: either an anonymous
    // Lambda_type written inline, or a named lambda reached through a Custom_type_reference.
    // A block-bodied lambda produces its value through `return` statements, so an inferred
    // return type has to come from the first return that carries a value.
    std::optional<iris::Type_reference> get_block_body_return_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& body,
        iris::Declaration_database const& declaration_database
    )
    {
        if (body.expressions.empty())
            return std::nullopt;

        if (!std::holds_alternative<iris::Block_expression>(body.expressions[0].data))
            return std::nullopt;

        iris::Block_expression const& block = std::get<iris::Block_expression>(body.expressions[0].data);

        for (iris::Statement const& statement : block.statements)
        {
            for (iris::Expression const& expression : statement.expressions)
            {
                if (!std::holds_alternative<iris::Return_expression>(expression.data))
                    continue;

                iris::Return_expression const& data = std::get<iris::Return_expression>(expression.data);
                if (!data.expression.has_value())
                    continue;

                std::optional<iris::Type_reference> const return_type = get_expression_type(
                    module_name,
                    function_declaration,
                    scope,
                    statement,
                    statement.expressions[data.expression->expression_index],
                    std::nullopt,
                    declaration_database
                );
                if (return_type.has_value())
                    return return_type;
            }
        }

        return std::nullopt;
    }

    std::optional<iris::Lambda_type> resolve_lambda_type(
        iris::Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& type_reference
    )
    {
        if (!type_reference.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Lambda_type>(type_reference->data))
            return std::get<iris::Lambda_type>(type_reference->data);

        std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, type_reference.value());
        if (!declaration.has_value())
            return std::nullopt;

        if (!std::holds_alternative<iris::Lambda_declaration const*>(declaration->data))
            return std::nullopt;

        iris::Lambda_declaration const& lambda_declaration = *std::get<iris::Lambda_declaration const*>(declaration->data);

        return iris::Lambda_type
        {
            .input_parameter_types = lambda_declaration.input_parameter_types,
            .output_parameter_types = lambda_declaration.output_parameter_types,
        };
    }

    static std::optional<std::uint64_t> get_constant_integer_value(
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        if (!std::holds_alternative<iris::Constant_expression>(expression.data))
            return std::nullopt;

        iris::Constant_expression const& constant_expression = std::get<iris::Constant_expression>(expression.data);

        char* end = nullptr;
        std::uint64_t const value = std::strtoull(constant_expression.data.c_str(), &end, 0);
        if (end == constant_expression.data.c_str())
            return std::nullopt;

        return value;
    }

    // get_expression_type_info recurses once per nested expression, so its stack frame bounds how deep
    // an expression can be. Branches that need temporaries of their own call these helpers instead.
    static Type_info get_view_member_type_info()
    {
        return Type_info
        {
            .type = create_builtin_type_reference("soa_array_view"),
            .is_mutable = false,
        };
    }

    static Type_info get_sub_view_type_info(iris::Type_reference const& receiver_type)
    {
        // A view of an owned slice borrows from it.
        iris::Type_reference type = receiver_type;
        if (std::holds_alternative<iris::Array_slice_type>(type.data))
            std::get<iris::Array_slice_type>(type.data).is_owned = false;
        else if (std::holds_alternative<iris::Soa_array_view_type>(type.data))
            std::get<iris::Soa_array_view_type>(type.data).is_owned = false;

        return Type_info
        {
            .type = std::move(type),
            .is_mutable = false,
        };
    }

    // A view of a Constant_array or a Fixed_capacity_array is a slice of its elements, which can be
    // changed through the slice when the array can be changed.
    static std::optional<Type_info> get_array_view_type_info(
        iris::Type_reference const& array_type,
        bool const is_mutable
    )
    {
        std::optional<iris::Type_reference> element_type = std::nullopt;
        if (std::holds_alternative<iris::Constant_array_type>(array_type.data))
        {
            iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(array_type.data);
            if (!constant_array_type.value_type.empty())
                element_type = constant_array_type.value_type[0];
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data))
        {
            element_type = iris::get_fixed_capacity_array_value_type(array_type);
        }

        if (!element_type.has_value())
            return std::nullopt;

        return Type_info
        {
            .type = create_array_slice_type_reference({element_type.value()}, is_mutable),
            .is_mutable = false,
        };
    }

    // A range is typed as its elements, the type of its bounds.
    static std::optional<Type_info> get_range_expression_type_info(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Range_expression const& range,
        iris::Declaration_database const& declaration_database
    )
    {
        return get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[range.begin.expression_index], std::nullopt, declaration_database);
    }

    // v[i] reads or writes one lane.
    static std::optional<Type_info> get_simd_lane_type_info(
        iris::Type_reference const& simd_type,
        bool const is_mutable
    )
    {
        std::optional<iris::Type_reference> element_type = get_simd_element_type(simd_type);
        if (!element_type.has_value())
            return std::nullopt;

        return Type_info
        {
            .type = std::move(element_type.value()),
            .is_mutable = is_mutable,
        };
    }

    static std::optional<Type_info> get_builtin_function_type_info(
        std::pmr::string const& name
    )
    {
        return Type_info
        {
            .type = create_builtin_type_reference(name),
            .is_mutable = false,
        };
    }

    // `type` when its underlying type is a Simd or a Simd_mask.
    static std::optional<iris::Type_reference> get_simd_or_mask_type(
        std::optional<iris::Type_reference> const& type,
        iris::Declaration_database const& declaration_database
    )
    {
        if (!type.has_value())
            return std::nullopt;
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type.value());
        if (!underlying_type.has_value() || (!is_simd_type_reference(underlying_type.value()) && !is_simd_mask_type_reference(underlying_type.value())))
            return std::nullopt;
        return type;
    }

    // Lane-wise operations on Simd values, where one side may be a scalar that is broadcast, else the
    // scalar result. Each operand is typed at most once: typing it again would repeat the whole
    // subtree for every level of a nested expression.
    static std::optional<Type_info> get_binary_expression_type_info(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Binary_expression const& data,
        iris::Declaration_database const& declaration_database
    )
    {
        bool const is_lane_comparison =
            iris::is_equality_binary_operation(data.operation) ||
            iris::is_comparison_binary_operation(data.operation);

        bool const is_boolean_only =
            data.operation == iris::Binary_operation::Logical_and ||
            data.operation == iris::Binary_operation::Logical_or ||
            data.operation == iris::Binary_operation::Has;

        if (is_boolean_only)
        {
            return Type_info
            {
                .type = create_bool_type_reference(),
                .is_mutable = false,
            };
        }

        std::optional<iris::Type_reference> left_type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.left_hand_side.expression_index], std::nullopt, declaration_database);
        std::optional<iris::Type_reference> simd_type = get_simd_or_mask_type(left_type, declaration_database);
        if (!simd_type.has_value())
        {
            std::optional<iris::Type_reference> const right_type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.right_hand_side.expression_index], std::nullopt, declaration_database);
            simd_type = get_simd_or_mask_type(right_type, declaration_database);
        }

        if (simd_type.has_value())
        {
            std::optional<iris::Type_reference> const underlying_simd_type = get_underlying_type(declaration_database, simd_type.value());
            return Type_info
            {
                .type = (is_lane_comparison && is_simd_type_reference(underlying_simd_type.value())) ?
                    create_simd_mask_type_reference_for(underlying_simd_type.value()) :
                    simd_type.value(),
                .is_mutable = false,
            };
        }

        if (is_lane_comparison)
        {
            return Type_info
            {
                .type = create_bool_type_reference(),
                .is_mutable = false,
            };
        }

        if (!left_type.has_value())
            return std::nullopt;

        return Type_info
        {
            .type = std::move(left_type.value()),
            .is_mutable = false,
        };
    }

    static std::optional<Type_info> get_simd_builtin_call_type_info(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Call_expression const& data,
        Simd_builtin_call const& simd_builtin_call,
        iris::Declaration_database const& declaration_database
    )
    {
        std::expected<Simd_builtin_signature, std::pmr::string> const signature = get_simd_builtin_call_signature(module_name, scope, statement, data, simd_builtin_call, declaration_database);
        if (!signature.has_value() || signature->output_parameter_types.empty())
            return std::nullopt;

        return Type_info
        {
            .type = signature->output_parameter_types.front(),
            .is_mutable = false,
        };
    }

    // `!mask` negates every lane; `!` on anything else is a Bool.
    static std::optional<Type_info> get_not_expression_type_info(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Unary_expression const& data,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<iris::Type_reference> const operand_type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);
        std::optional<iris::Type_reference> const underlying_operand_type = operand_type.has_value() ? get_underlying_type(declaration_database, operand_type.value()) : std::nullopt;
        if (underlying_operand_type.has_value() && is_simd_mask_type_reference(underlying_operand_type.value()))
        {
            return Type_info
            {
                .type = operand_type.value(),
                .is_mutable = false,
            };
        }

        return Type_info
        {
            .type = create_bool_type_reference(),
            .is_mutable = false,
        };
    }

    bool is_tagged_union_type_name(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression_index const expression_index
    )
    {
        iris::Expression const& expression = statement.expressions[expression_index.expression_index];

        std::optional<Declaration> declaration = std::nullopt;
        if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            std::string_view const name = std::get<iris::Variable_expression>(expression.data).name;
            if (find_variable_from_scope(scope, name) == nullptr)
                declaration = find_underlying_declaration(declaration_database, module_name, name);
        }
        else if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
            iris::Expression const& module_alias = statement.expressions[access_expression.expression.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(module_alias.data))
            {
                std::string_view const alias_name = std::get<iris::Variable_expression>(module_alias.data).name;
                if (find_variable_from_scope(scope, alias_name) == nullptr)
                    declaration = find_underlying_declaration_using_import_alias(declaration_database, module_name, alias_name, access_expression.member_name);
            }
        }

        if (!declaration.has_value())
            return false;

        // `using Int_result = Result::<Int32>;` names an instance of a type constructor.
        return
            std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data) ||
            (std::holds_alternative<iris::Type_constructor const*>(declaration->data) && find_tagged_union_of_type_constructor(*std::get<iris::Type_constructor const*>(declaration->data)) != nullptr);
    }

    // `Shape.circle` is a value of the tag, and `shape.circle` is the member of the value `shape`.
    static std::optional<Type_info> get_tagged_union_member_type_info(
        iris::Tagged_union_declaration const& declaration,
        std::string_view const member_name,
        bool const is_type_name,
        bool const is_mutable
    )
    {
        if (is_type_name)
        {
            if (!find_member_index(declaration, member_name).has_value())
                return std::nullopt;

            return Type_info{ .type = declaration.tag_type, .is_mutable = false };
        }

        std::optional<iris::Type_reference> member_type = get_member_type(declaration, member_name);
        if (!member_type.has_value())
            return std::nullopt;

        return Type_info
        {
            .type = std::move(member_type.value()),
            .is_mutable = is_mutable && member_name != "tag",
        };
    }

    // `data`, `length` and `view` of an Array_slice or a String_view.
    static std::optional<Type_info> get_slice_member_type_info(
        iris::Type_reference const& slice_type,
        std::string_view const member_name
    )
    {
        if (member_name == "data")
        {
            if (iris::is_string_view_type_reference(slice_type))
                return Type_info{ .type = iris::create_c_char_pointer_type_reference(false), .is_mutable = false };

            iris::Array_slice_type const& array_slice_type = std::get<iris::Array_slice_type>(slice_type.data);
            return Type_info
            {
                .type = create_pointer_type_type_reference(array_slice_type.element_type, array_slice_type.is_mutable),
                .is_mutable = false,
            };
        }

        if (member_name == "length")
            return Type_info{ .type = iris::create_integer_type_type_reference(64, false), .is_mutable = false };

        if (member_name == "view")
            return get_view_member_type_info();

        return std::nullopt;
    }

    static std::optional<Type_info> get_access_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Access_expression const& data = std::get<iris::Access_expression>(expression.data);
        
        std::optional<Type_info> const type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);
        std::optional<iris::Type_reference> const type_reference = type_info.has_value() ? std::optional<iris::Type_reference>{resolve_array_alias(declaration_database, type_info->type)} : std::optional<iris::Type_reference>{std::nullopt};

        bool const is_import_alias_or_enum_name = !type_reference.has_value();
        if (is_import_alias_or_enum_name)
        {
            iris::Expression const& left_hand_side_expression = statement.expressions[data.expression.expression_index];
            
            if (std::holds_alternative<iris::Variable_expression>(left_hand_side_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_hand_side_expression.data);

                // Try import alias:
                {
                    std::optional<Declaration> const declaration_optional = find_declaration_using_import_alias(
                        declaration_database,
                        module_name,
                        variable_expression.name,
                        data.member_name
                    );

                    if (declaration_optional.has_value())
                    {
                        std::optional<Declaration> const underling_declaration_optional = get_underlying_declaration(declaration_database, declaration_optional.value());
                        if (underling_declaration_optional.has_value())
                        {
                            Declaration const& declaration = underling_declaration_optional.value();

                            if (std::holds_alternative<Function_declaration const*>(declaration.data))
                            {
                                Function_declaration const& function_declaration = *std::get<Function_declaration const*>(declaration.data);
                                return Type_info
                                {
                                    .type = create_function_type_type_reference(function_declaration.type, function_declaration.input_parameter_names, function_declaration.output_parameter_names),
                                    .is_mutable = false,
                                };
                            }
                            else if (std::holds_alternative<Global_variable_declaration const*>(declaration.data))
                            {
                                Global_variable_declaration const& global_variable_declaration = *std::get<Global_variable_declaration const*>(declaration.data);
                                if (global_variable_declaration.type.has_value())
                                {
                                    return Type_info
                                    {
                                        .type = global_variable_declaration.type.value(),
                                        .is_mutable = global_variable_declaration.global_type == Global_variable_type::Mutable,
                                    };    
                                }

                                std::optional<iris::Type_reference> value_type = get_expression_type(declaration.module_name, nullptr, scope, global_variable_declaration.initial_value, std::nullopt, declaration_database);
                                if (!value_type.has_value())
                                    return std::nullopt;

                                return Type_info
                                {
                                    .type = std::move(value_type.value()),
                                    .is_mutable = global_variable_declaration.global_type == Global_variable_type::Mutable,
                                };
                            }

                            std::optional<std::string_view> const accessed_module_name = find_module_name_using_import_alias(
                                get_module_dependencies(declaration_database, module_name),
                                variable_expression.name
                            );
                            assert(accessed_module_name.has_value());

                            return Type_info
                            {
                                .type = create_custom_type_reference(accessed_module_name.value(), data.member_name),
                                .is_mutable = false,
                            };
                        }
                    }
                }

                // Try enum
                {
                    std::optional<Declaration> const declaration_optional = find_underlying_declaration(
                        declaration_database,
                        module_name,
                        variable_expression.name
                    );

                    if (declaration_optional.has_value())
                    {
                        if (std::holds_alternative<Enum_declaration const*>(declaration_optional->data))
                        {
                            return Type_info
                            {
                                .type = create_custom_type_reference(module_name, variable_expression.name),
                                .is_mutable = false,
                            };
                        }

                        if (std::holds_alternative<Tagged_union_declaration const*>(declaration_optional->data))
                            return get_tagged_union_member_type_info(*std::get<Tagged_union_declaration const*>(declaration_optional->data), data.member_name, true, false);

                        // `Result.value`, or `Int_result.value` with an alias of an instance.
                        if (std::holds_alternative<Type_constructor const*>(declaration_optional->data))
                        {
                            Tagged_union_declaration const* const tagged_union = find_tagged_union_of_type_constructor(*std::get<Type_constructor const*>(declaration_optional->data));
                            if (tagged_union != nullptr)
                                return get_tagged_union_member_type_info(*tagged_union, data.member_name, true, false);
                        }
                    }
                }
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Array_slice_type>(type_reference.value().data) || iris::is_string_view_type_reference(type_reference.value()))
        {
            return get_slice_member_type_info(type_reference.value(), data.member_name);
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.value().data))
        {
            if (data.member_name == "length" || data.member_name == "capacity")
            {
                return Type_info
                {
                    .type = iris::create_integer_type_type_reference(64, false),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "view")
            {
                return get_view_member_type_info();
            }
            else if (std::optional<std::string_view> const method_name = get_fixed_capacity_array_method_builtin_name(data.member_name); method_name.has_value())
            {
                return Type_info
                {
                    .type = create_builtin_type_reference(std::pmr::string{method_name.value()}),
                    .is_mutable = false,
                };
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.value().data))
        {
            if (data.member_name == "view")
                return get_view_member_type_info();

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.value().data))
        {
            iris::Optional_type const& optional_type = std::get<iris::Optional_type>(type_reference.value().data);

            if (data.member_name == "value")
            {
                if (optional_type.value_type.empty())
                    return std::nullopt;

                return Type_info
                {
                    .type = optional_type.value_type.front(),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "has_value")
            {
                return Type_info
                {
                    .type = iris::create_bool_type_reference(),
                    .is_mutable = false,
                };
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Soa_array_type>(type_reference.value().data))
        {
            if (data.member_name == "data")
            {
                return Type_info
                {
                    .type = create_pointer_type_type_reference({}, type_info->is_mutable),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "length")
            {
                return Type_info
                {
                    .type = iris::create_integer_type_type_reference(64, false),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "view")
            {
                return get_view_member_type_info();
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Soa_array_view_type>(type_reference.value().data))
        {
            if (data.member_name == "data")
            {
                return Type_info
                {
                    .type = create_pointer_type_type_reference({}, type_info->is_mutable || std::get<iris::Soa_array_view_type>(type_reference.value().data).is_mutable),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "length" || data.member_name == "start_index" || data.member_name == "end_index")
            {
                return Type_info
                {
                    .type = iris::create_integer_type_type_reference(64, false),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "view")
            {
                return get_view_member_type_info();
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.value().data))
        {
            iris::Custom_type_reference const custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.value().data);

            std::optional<Type_reference> const underlying_type = get_underlying_type(
                declaration_database,
                type_reference.value()
            );
            if (underlying_type.has_value() && std::holds_alternative<iris::Type_instance>(underlying_type->data))
            {
                Type_instance const& type_instance = std::get<iris::Type_instance>(underlying_type->data);
                Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, type_instance);
                if (std::holds_alternative<iris::Struct_declaration>(storage.data))
                {
                    Struct_declaration const& struct_declaration = std::get<iris::Struct_declaration>(storage.data);

                    auto const location = std::find_if(
                        struct_declaration.member_names.begin(),
                        struct_declaration.member_names.end(),
                        [&](std::pmr::string const& member_name) -> bool {
                            return member_name == data.member_name;
                        }
                    );
                    if (location != struct_declaration.member_names.end())
                    {
                        std::size_t const member_index = std::distance(struct_declaration.member_names.begin(), location);
                        return Type_info
                        {
                            .type = struct_declaration.member_types[member_index],
                            .is_mutable = type_info->is_mutable,
                        };
                    }
                }
                else if (std::holds_alternative<iris::Union_declaration>(storage.data))
                {
                    std::optional<Type_reference> member_type = get_declaration_member_type(Declaration{ .data = &std::get<iris::Union_declaration>(storage.data) }, data.member_name);
                    if (member_type.has_value())
                        return create_type_info(std::move(member_type), type_info->is_mutable);
                }
                else if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
                {
                    bool const is_type_name = is_tagged_union_type_name(declaration_database, module_name, scope, statement, data.expression);
                    return get_tagged_union_member_type_info(std::get<iris::Tagged_union_declaration>(storage.data), data.member_name, is_type_name, type_info->is_mutable);
                }
            }
            
            std::optional<Declaration> const declaration = find_underlying_declaration(
                declaration_database,
                type_reference.value()
            );
            if (!declaration.has_value())
                return std::nullopt;

            if (std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
            {
                bool const is_type_name = is_tagged_union_type_name(declaration_database, module_name, scope, statement, data.expression);
                std::optional<Type_info> member_type_info = get_tagged_union_member_type_info(*std::get<Tagged_union_declaration const*>(declaration->data), data.member_name, is_type_name, type_info->is_mutable);
                if (member_type_info.has_value())
                    return member_type_info;
            }

            if (std::holds_alternative<Type_constructor const*>(declaration->data) && is_tagged_union_type_name(declaration_database, module_name, scope, statement, data.expression))
                return get_tagged_union_member_type_info(*find_tagged_union_of_type_constructor(*std::get<Type_constructor const*>(declaration->data)), data.member_name, true, false);

            std::optional<Type_reference> const member_type = get_declaration_member_type(
                declaration.value(),
                data.member_name
            );
            if (member_type.has_value())
            {
                return Type_info
                {
                    .type = member_type.value(),
                    .is_mutable = type_info->is_mutable,
                };
            }

            std::optional<Type_info> const implicit_function_type = get_implicit_function_type(
                declaration_database,
                module_name,
                declaration->module_name,
                data.member_name
            );
            if (implicit_function_type.has_value())
                return implicit_function_type;

            std::optional<iris::Custom_type_reference> const type_instance_name = unmangle_type_instance_name(custom_type_reference.name);
            if (type_instance_name.has_value())
            {
                iris::Type_reference const& implicit_custom_type_reference = create_custom_type_reference(type_instance_name->module_reference.name, data.member_name);
                std::optional<Declaration> const implicit_declaration = find_declaration(
                    declaration_database,
                    type_instance_name->module_reference.name,
                    data.member_name
                );
                if (implicit_declaration.has_value())
                {
                    return Type_info
                    {
                        .type = implicit_custom_type_reference,
                        .is_mutable = false,
                    };
                }
            }

            return std::nullopt;
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.value().data))
        {
            Type_instance const& type_instance = std::get<iris::Type_instance>(type_reference.value().data);
            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, type_instance);
            bool const is_struct = std::holds_alternative<iris::Struct_declaration>(storage.data);
            if (is_struct || std::holds_alternative<iris::Union_declaration>(storage.data))
            {
                Declaration const instance_declaration =
                    is_struct ?
                    Declaration{ .data = &std::get<iris::Struct_declaration>(storage.data) } :
                    Declaration{ .data = &std::get<iris::Union_declaration>(storage.data) };

                std::optional<Type_reference> member_type = get_declaration_member_type(instance_declaration, data.member_name);
                if (member_type.has_value())
                    return create_type_info(std::move(member_type), type_info->is_mutable);

                // If member is not found, then try to find function in the module
                iris::Type_reference const& custom_type_reference = create_custom_type_reference(type_instance.type_constructor.module_reference.name, data.member_name);
                std::optional<Declaration> const declaration = find_declaration(
                    declaration_database,
                    custom_type_reference
                );
                if (!declaration.has_value())
                    return std::nullopt;

                return Type_info
                {
                    .type = custom_type_reference,
                    .is_mutable = false,
                };
            }
            else if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
            {
                return get_tagged_union_member_type_info(std::get<iris::Tagged_union_declaration>(storage.data), data.member_name, false, type_info->is_mutable);
            }
        }

        return std::nullopt; // TODO@instances
    }

    static std::optional<Type_info> get_access_array_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        iris::Access_array_expression const& data = std::get<iris::Access_array_expression>(expression.data);

        iris::Expression const& left_hand_side_expression = statement.expressions[data.expression.expression_index];
        if (std::holds_alternative<iris::Dereference_and_access_expression>(left_hand_side_expression.data))
        {
            iris::Dereference_and_access_expression const& dereference_and_access_expression = std::get<iris::Dereference_and_access_expression>(left_hand_side_expression.data);

            std::optional<Type_info> soa_type_info = get_expression_type_info(
                module_name,
                nullptr,
                scope,
                statement,
                statement.expressions[dereference_and_access_expression.expression.expression_index],
                std::nullopt,
                declaration_database
            );
            if (soa_type_info.has_value())
                soa_type_info->type = resolve_array_alias(declaration_database, soa_type_info->type);

            if (
                soa_type_info.has_value() &&
                (
                    std::holds_alternative<iris::Soa_array_type>(soa_type_info->type.data) ||
                    std::holds_alternative<iris::Soa_array_view_type>(soa_type_info->type.data)
                )
            )
            {
                std::optional<iris::Type_reference> const element_type = iris::get_element_or_pointee_type(soa_type_info->type);
                if (!element_type.has_value())
                    return std::nullopt;

                // A type instance has no declaration in the database: it is created on demand.
                std::optional<iris::Type_reference> const underlying_element_type = get_underlying_type(declaration_database, element_type.value());
                std::optional<Declaration_instance_storage> instance_storage;
                std::optional<Declaration> declaration;
                if (underlying_element_type.has_value() && std::holds_alternative<iris::Type_instance>(underlying_element_type->data))
                {
                    iris::Type_instance const& type_instance = std::get<iris::Type_instance>(underlying_element_type->data);
                    instance_storage = instantiate_type_instance(declaration_database, type_instance);
                    if (std::holds_alternative<iris::Struct_declaration>(instance_storage->data))
                        declaration = Declaration{ .data = &std::get<iris::Struct_declaration>(instance_storage->data), .module_name = type_instance.type_constructor.module_reference.name };
                }
                else
                {
                    declaration = find_underlying_declaration(declaration_database, element_type.value());
                }
                if (!declaration.has_value())
                    return std::nullopt;

                std::optional<iris::Type_reference> const member_type = get_declaration_member_type(
                    declaration.value(),
                    dereference_and_access_expression.member_name
                );
                if (!member_type.has_value())
                    return std::nullopt;

                bool const is_member_mutable =
                    std::holds_alternative<iris::Soa_array_view_type>(soa_type_info->type.data) ?
                    std::get<iris::Soa_array_view_type>(soa_type_info->type.data).is_mutable :
                    soa_type_info->is_mutable;

                return Type_info
                {
                    .type = member_type.value(),
                    .is_mutable = is_member_mutable,
                };
            }
        }

        std::optional<Type_info> const lhs_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);;
        std::optional<iris::Type_reference> const lhs_type_reference = lhs_type_info.has_value() ? std::optional<iris::Type_reference>{resolve_array_alias(declaration_database, lhs_type_info->type)} : std::optional<iris::Type_reference>{std::nullopt};
        if (!lhs_type_reference.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Array_slice_type>(lhs_type_reference->data))
        {
            iris::Array_slice_type const& array_type = std::get<iris::Array_slice_type>(lhs_type_reference->data);
            if (array_type.element_type.empty())
                return std::nullopt;

            return Type_info
            {
                .type = array_type.element_type[0],
                .is_mutable = array_type.is_mutable,
            };
        }
        else if (iris::is_string_view_type_reference(lhs_type_reference.value()))
        {
            return Type_info
            {
                .type = iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_char),
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Constant_array_type>(lhs_type_reference->data))
        {
            iris::Constant_array_type const& array_type = std::get<iris::Constant_array_type>(lhs_type_reference->data);
            if (array_type.value_type.empty())
                return std::nullopt;

            return Type_info
            {
                .type = array_type.value_type[0],
                .is_mutable = lhs_type_info->is_mutable,
            };
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(lhs_type_reference->data))
        {
            iris::Fixed_capacity_array_type const& array_type = std::get<iris::Fixed_capacity_array_type>(lhs_type_reference->data);
            if (array_type.value_type.empty())
                return std::nullopt;

            return Type_info
            {
                .type = array_type.value_type[0],
                .is_mutable = lhs_type_info->is_mutable,
            };
        }
        else if (std::holds_alternative<iris::Simd_type>(lhs_type_reference->data))
        {
            return get_simd_lane_type_info(lhs_type_reference.value(), lhs_type_info->is_mutable);
        }
        else if (std::holds_alternative<iris::Soa_array_type>(lhs_type_reference->data))
        {
            iris::Soa_array_type const& array_type = std::get<iris::Soa_array_type>(lhs_type_reference->data);
            if (array_type.value_type.empty())
                return std::nullopt;

            return Type_info
            {
                .type = array_type.value_type[0],
                .is_mutable = lhs_type_info->is_mutable,
            };
        }
        else if (std::holds_alternative<iris::Soa_array_view_type>(lhs_type_reference->data))
        {
            iris::Soa_array_view_type const& array_type = std::get<iris::Soa_array_view_type>(lhs_type_reference->data);
            if (array_type.value_type.empty())
                return std::nullopt;

            return Type_info
            {
                .type = array_type.value_type[0],
                .is_mutable = array_type.is_mutable,
            };
        }
        else if (std::holds_alternative<iris::Pointer_type>(lhs_type_reference->data))
        {
            iris::Pointer_type const& pointer_type = std::get<iris::Pointer_type>(lhs_type_reference->data);
            if (pointer_type.element_type.empty())
                return std::nullopt;
            
            return Type_info
            {
                .type = pointer_type.element_type[0],
                .is_mutable = pointer_type.is_mutable,
            };
        }

        return std::nullopt;
    }

    static std::optional<Type_info> get_call_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Call_expression const& data = std::get<iris::Call_expression>(expression.data);

        std::optional<Simd_builtin_call> const simd_builtin_call = find_simd_builtin_call(statement, data);
        if (simd_builtin_call.has_value())
            return get_simd_builtin_call_type_info(module_name, scope, statement, data, simd_builtin_call.value(), declaration_database);

        std::optional<iris::Type_reference> const type_reference = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);

        if (type_reference.has_value() && std::holds_alternative<iris::Builtin_type_reference>(type_reference.value().data))
        {
            iris::Builtin_type_reference const& builtin_type_reference = std::get<iris::Builtin_type_reference>(type_reference.value().data);
            
            if (builtin_type_reference.value == "check")
            {
                return std::nullopt;
            }
            else if (builtin_type_reference.value == "fixed_capacity_array_push" || builtin_type_reference.value == "fixed_capacity_array_clear")
            {
                return std::nullopt;
            }
            else if (builtin_type_reference.value == "fixed_capacity_array_pop")
            {
                // The receiver is `a` in `a.pop()`, or the pointer `p` in `p->pop()`.
                iris::Expression const& callable_expression = statement.expressions[data.expression.expression_index];
                std::optional<iris::Expression_index> receiver_index = std::nullopt;
                if (std::holds_alternative<iris::Access_expression>(callable_expression.data))
                    receiver_index = std::get<iris::Access_expression>(callable_expression.data).expression;
                else if (std::holds_alternative<iris::Dereference_and_access_expression>(callable_expression.data))
                    receiver_index = std::get<iris::Dereference_and_access_expression>(callable_expression.data).expression;
                if (!receiver_index.has_value())
                    return std::nullopt;

                std::optional<iris::Type_reference> receiver_type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[receiver_index->expression_index], std::nullopt, declaration_database);
                if (!receiver_type.has_value())
                    return std::nullopt;

                if (is_pointer(receiver_type.value()))
                    receiver_type = remove_pointer(receiver_type.value());
                if (!receiver_type.has_value())
                    return std::nullopt;

                std::optional<iris::Type_reference> value_type = iris::get_fixed_capacity_array_value_type(receiver_type.value());
                if (!value_type.has_value())
                    return std::nullopt;

                return Type_info
                {
                    .type = std::move(value_type.value()),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_array_slice_from_pointer")
            {
                std::pmr::vector<iris::Type_reference> element_type;
                bool is_mutable = false;

                if (data.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.arguments[0].expression_index], std::nullopt, declaration_database);
                    if (first_argument_type_info.has_value() && std::holds_alternative<Pointer_type>(first_argument_type_info->type.data))
                    {
                        Pointer_type const& pointer_type = std::get<Pointer_type>(first_argument_type_info->type.data);

                        if (!pointer_type.element_type.empty())
                            element_type.push_back(pointer_type.element_type[0]);

                        is_mutable = pointer_type.is_mutable;
                    }
                }

                return Type_info
                {
                    .type = create_array_slice_type_reference(element_type, is_mutable),
                    .is_mutable = false,
                };
            }
            else if (
                builtin_type_reference.value == "create_string_view_from_c_string" ||
                builtin_type_reference.value == "create_string_view_from_pointer" ||
                builtin_type_reference.value == "create_string_view_from_array"
            )
            {
                return Type_info
                {
                    .type = create_string_view_type_reference(),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_c_string_from_array" || builtin_type_reference.value == "create_c_string_from_suffix")
            {
                return Type_info
                {
                    .type = create_c_string_type_reference(),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_c_string_from_pointer")
            {
                return Type_info
                {
                    .type = create_optional_type_reference({ create_c_string_type_reference() }),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_stack_array_uninitialized")
            {
                // This will generate a validation error as there is no element type.
                return Type_info
                {
                    .type = create_array_slice_type_reference({}, true),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_optional")
            {
                // create_optional(value) deduces Optional::<type_of(value)>.
                // create_optional() without a type argument produces a validation error.
                std::pmr::vector<iris::Type_reference> value_type;

                if (data.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.arguments[0].expression_index], std::nullopt, declaration_database);

                    if (first_argument_type_info.has_value())
                        value_type.push_back(first_argument_type_info->type);
                }

                return Type_info
                {
                    .type = create_optional_type_reference(std::move(value_type)),
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "offset_pointer")
            {
                if (data.arguments.size() == 0)
                    return std::nullopt;
                
                std::optional<Type_info> const first_argument_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.arguments[0].expression_index], std::nullopt, declaration_database);
                return first_argument_type_info;
            }
            else if (builtin_type_reference.value == "reinterpret_as" || builtin_type_reference.value == "reinterpret_slice")
            {
                // This will generate a validation error as there is no element type.
                return Type_info
                {
                    .type = {},
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "create_soa_array_view_from_pointer")
            {
                // This will generate a validation error as there is no element type.
                return Type_info
                {
                    .type = {},
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "calculate_soa_array_size_bytes")
            {
                // This will generate a validation error as there is no element type.
                return Type_info
                {
                    .type = {},
                    .is_mutable = false,
                };
            }
            else if (builtin_type_reference.value == "soa_array_view")
            {
                iris::Expression const& callable_expression = statement.expressions[data.expression.expression_index];

                std::optional<Type_info> receiver_type_info = std::nullopt;
                if (std::holds_alternative<iris::Access_expression>(callable_expression.data))
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callable_expression.data);
                    receiver_type_info = get_expression_type_info(
                        module_name,
                        nullptr,
                        scope,
                        statement,
                        statement.expressions[access_expression.expression.expression_index],
                        std::nullopt,
                        declaration_database
                    );
                }
                else if (std::holds_alternative<iris::Dereference_and_access_expression>(callable_expression.data))
                {
                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(callable_expression.data);
                    receiver_type_info = get_expression_type_info(
                        module_name,
                        nullptr,
                        scope,
                        statement,
                        statement.expressions[access_expression.expression.expression_index],
                        std::nullopt,
                        declaration_database
                    );
                }

                if (!receiver_type_info.has_value())
                    return std::nullopt;

                // `p->view(start, end)` views the array that p points at, which can be changed
                // through a *mutable pointer.
                if (std::holds_alternative<iris::Dereference_and_access_expression>(callable_expression.data) && std::holds_alternative<iris::Pointer_type>(receiver_type_info->type.data))
                {
                    iris::Pointer_type const& pointer_type = std::get<iris::Pointer_type>(receiver_type_info->type.data);
                    if (pointer_type.element_type.empty())
                        return std::nullopt;

                    receiver_type_info = Type_info
                    {
                        .type = pointer_type.element_type[0],
                        .is_mutable = pointer_type.is_mutable,
                    };
                }

                std::optional<iris::Type_reference> const underlying_receiver_type = get_underlying_type(
                    declaration_database,
                    receiver_type_info->type
                );
                if (!underlying_receiver_type.has_value())
                    return std::nullopt;

                if (std::holds_alternative<iris::Constant_array_type>(underlying_receiver_type->data) || std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_receiver_type->data))
                    return get_array_view_type_info(underlying_receiver_type.value(), receiver_type_info->is_mutable);

                // A view of a view or of a slice has the receiver's own type.
                if (std::holds_alternative<iris::Soa_array_view_type>(underlying_receiver_type->data) || std::holds_alternative<iris::Array_slice_type>(underlying_receiver_type->data) || iris::is_string_view_type_reference(underlying_receiver_type.value()))
                    return get_sub_view_type_info(underlying_receiver_type.value());

                if (!std::holds_alternative<iris::Soa_array_type>(underlying_receiver_type->data))
                    return std::nullopt;

                iris::Soa_array_type const& soa_array_type = std::get<iris::Soa_array_type>(underlying_receiver_type->data);
                if (soa_array_type.value_type.empty())
                    return std::nullopt;

                iris::Type_reference const soa_array_view_type =
                {
                    .data = iris::Soa_array_view_type
                    {
                        .value_type = {soa_array_type.value_type[0]},
                        .is_mutable = receiver_type_info->is_mutable,
                    }
                };

                return Type_info
                {
                    .type = soa_array_view_type,
                    .is_mutable = false,
                };
            }
        }
        else if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, type_reference); lambda_type.has_value())
        {
            // Calling a lambda-typed value yields the lambda's output type.
            if (lambda_type->output_parameter_types.empty())
                return std::nullopt;

            return Type_info
            {
                .type = lambda_type->output_parameter_types[0],
                .is_mutable = false,
            };
        }
        else if (!type_reference.has_value() || !std::holds_alternative<iris::Function_pointer_type>(type_reference.value().data))
        {
            std::optional<Deduced_instance_call> const deduced_instance_call = deduce_instance_call_arguments(
                declaration_database,
                module_name,
                scope,
                statement,
                data,
                {}
            );
            if (deduced_instance_call.has_value())
            {
                Instance_call_key const key = {
                    .module_name = deduced_instance_call->custom_type_reference.module_reference.name,
                    .function_constructor_name = deduced_instance_call->custom_type_reference.name,
                    .arguments = deduced_instance_call->arguments
                };

                Function_expression const call_instance = create_instance_call_expression_value(
                    deduced_instance_call->function_constructor,
                    deduced_instance_call->arguments,
                    key
                );

                if (!call_instance.declaration.type.output_parameter_types.empty())
                {
                    return Type_info
                    {
                        .type = call_instance.declaration.type.output_parameter_types[0],
                        .is_mutable = false,
                    };
                }
            }

            return std::nullopt;
        }

        iris::Function_pointer_type const& function_pointer_type = std::get<iris::Function_pointer_type>(type_reference.value().data);

        if (function_pointer_type.type.output_parameter_types.empty())
            return std::nullopt;

        return Type_info
        {
            .type = function_pointer_type.type.output_parameter_types[0],
            .is_mutable = false,
        };
    }

    // The type that two values meet as when either of them may be null: an Optional of the pointer or
    // C_string they share. Returns nothing when neither may be null, or when they share no pointer.
    std::optional<iris::Type_reference> find_common_nullable_pointer_type(
        iris::Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    )
    {
        if (!first.has_value() || !second.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> const first_type = get_underlying_type(declaration_database, first.value());
        std::optional<iris::Type_reference> const second_type = get_underlying_type(declaration_database, second.value());
        if (!first_type.has_value() || !second_type.has_value())
            return std::nullopt;

        bool const is_first_null = is_null_pointer_type(first_type.value());
        bool const is_second_null = is_null_pointer_type(second_type.value());
        bool const is_first_optional = is_optional_represented_as_pointer(first_type.value());
        bool const is_second_optional = is_optional_represented_as_pointer(second_type.value());
        if (!is_first_null && !is_second_null && !is_first_optional && !is_second_optional)
            return std::nullopt;

        auto const is_pointer_value = [](iris::Type_reference const& type) -> bool
        {
            return is_pointer(type) || is_c_string_type_reference(type);
        };

        // The pointer without its Optional, spelled as written (which may be an alias).
        iris::Type_reference const first_value = is_first_optional ? get_optional_value_type(first_type.value()).value() : first.value();
        iris::Type_reference const second_value = is_second_optional ? get_optional_value_type(second_type.value()).value() : second.value();

        std::optional<iris::Type_reference> const first_underlying_value = get_underlying_type(declaration_database, first_value);
        std::optional<iris::Type_reference> const second_underlying_value = get_underlying_type(declaration_database, second_value);
        if (!first_underlying_value.has_value() || !second_underlying_value.has_value())
            return std::nullopt;

        auto const create_optional = [](iris::Type_reference const& value_type) -> iris::Type_reference
        {
            return create_optional_type_reference(std::pmr::vector<iris::Type_reference>{ value_type });
        };

        if (is_first_null)
        {
            if (!is_pointer_value(second_underlying_value.value()))
                return std::nullopt;
            return create_optional(second_value);
        }

        if (is_second_null)
        {
            if (!is_pointer_value(first_underlying_value.value()))
                return std::nullopt;
            return create_optional(first_value);
        }

        if (!is_pointer_value(first_underlying_value.value()) || !is_pointer_value(second_underlying_value.value()))
            return std::nullopt;

        if (first_underlying_value.value() == second_underlying_value.value())
            return create_optional(first_value);

        // A C_string and a pointer to characters meet as a read-only *C_char.
        if (is_c_string(first_underlying_value.value()) && is_c_string(second_underlying_value.value()))
            return create_optional(create_c_char_pointer_type_reference(false));

        if (!is_pointer(first_underlying_value.value()) || !is_pointer(second_underlying_value.value()))
            return std::nullopt;

        // Two pointers to the same type, one of which may be mutable, meet as the non-mutable one.
        iris::Type_reference common = first_underlying_value.value();
        std::get<iris::Pointer_type>(common.data).is_mutable = false;
        std::get<iris::Pointer_type>(common.data).is_owned = false;
        if (std::get<iris::Pointer_type>(common.data).element_type != std::get<iris::Pointer_type>(second_underlying_value->data).element_type)
            return std::nullopt;

        return create_optional(common);
    }

    // The type two values meet as, in the arms of a ternary condition or the elements of an
    // initializer list. Types are compared through their aliases, so an alias and its underlying
    // type meet as the first one, as Analysis reports for a ternary. Two pointers to the same type,
    // one of which may be mutable, meet as the non-mutable pointer; a pointer and null meet as an
    // Optional of the pointer.
    std::optional<Type_reference> common_value_type(
        Declaration_database const& declaration_database,
        Type_reference const& then_type,
        Type_reference const& else_type
    )
    {
        if (then_type == else_type)
            return then_type;

        std::optional<Type_reference> const then_underlying_type = get_underlying_type(declaration_database, then_type);
        std::optional<Type_reference> const else_underlying_type = get_underlying_type(declaration_database, else_type);
        if (!then_underlying_type.has_value() || !else_underlying_type.has_value())
            return std::nullopt;

        if (then_underlying_type.value() == else_underlying_type.value())
            return then_type;

        if (std::optional<Type_reference> const nullable_type = find_common_nullable_pointer_type(declaration_database, then_type, else_type))
            return nullable_type;

        // A C_string and a pointer to characters meet as a read-only *C_char.
        {
            bool const is_then_c_string = is_c_string_type_reference(then_underlying_type.value());
            bool const is_else_c_string = is_c_string_type_reference(else_underlying_type.value());
            Type_reference const& other_type = is_then_c_string ? else_underlying_type.value() : then_underlying_type.value();
            if ((is_then_c_string || is_else_c_string) && is_c_string(other_type))
                return create_c_char_pointer_type_reference(false);
        }

        if (std::holds_alternative<Pointer_type>(then_underlying_type->data) && std::holds_alternative<Pointer_type>(else_underlying_type->data))
        {
            Pointer_type const& then_pointer = std::get<Pointer_type>(then_underlying_type->data);
            Pointer_type const& else_pointer = std::get<Pointer_type>(else_underlying_type->data);
            if (then_pointer.element_type == else_pointer.element_type)
            {
                // The underlying type, since then_type may be an alias whose data is not a Pointer_type.
                Type_reference common = then_underlying_type.value();
                std::get<Pointer_type>(common.data).is_mutable = false;
                std::get<Pointer_type>(common.data).is_owned = false;
                return common;
            }
        }

        return std::nullopt;
    }

    iris::Type_reference resolve_array_alias(
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        if (!std::holds_alternative<iris::Custom_type_reference>(type.data))
            return type;

        std::optional<iris::Type_reference> underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value() || std::holds_alternative<iris::Custom_type_reference>(underlying_type->data) || std::holds_alternative<iris::Type_instance>(underlying_type->data))
            return type;

        return std::move(underlying_type.value());
    }

    std::optional<iris::Type_reference> get_array_literal_element_type(
        iris::Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& array_type
    )
    {
        if (!array_type.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, array_type.value());
        if (!underlying_type.has_value())
            return std::nullopt;

        std::pmr::vector<iris::Type_reference> const* element_type = nullptr;
        if (std::holds_alternative<iris::Constant_array_type>(underlying_type->data))
            element_type = &std::get<iris::Constant_array_type>(underlying_type->data).value_type;
        else if (std::holds_alternative<iris::Array_slice_type>(underlying_type->data))
            element_type = &std::get<iris::Array_slice_type>(underlying_type->data).element_type;
        else if (std::holds_alternative<iris::Soa_array_type>(underlying_type->data))
            element_type = &std::get<iris::Soa_array_type>(underlying_type->data).value_type;

        if (element_type == nullptr || element_type->empty())
            return std::nullopt;

        return element_type->front();
    }

    static std::optional<Type_info> get_constant_array_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Constant_array_expression const& data = std::get<iris::Constant_array_expression>(expression.data);
        if (data.array_data.empty())
        {
            if (expected_expression_type.has_value())
            {
                return Type_info
                {
                    .type = expected_expression_type.value(),
                    .is_mutable = false,
                };
            }

            // For empty array and no expected type, we assume it's an empty array of Int32:
            return Type_info
            {
                .type = create_constant_array_type_reference({create_integer_type_type_reference(32, true)}, data.array_data.size()),
                .is_mutable = false,
            };
        }

        // Each element expects the element type of the list's own expected type, as in code
        // generation, so that an element such as `{ ... }` knows what it instantiates.
        std::optional<iris::Type_reference> const expected_array_type =
            expected_expression_type.has_value() ?
            expected_expression_type :
            get_type_to_instantiate(module_name, function_declaration, scope, statement, expression, std::nullopt, declaration_database);
        std::optional<iris::Type_reference> const expected_element_type = get_array_literal_element_type(declaration_database, expected_array_type);

        std::optional<iris::Type_reference> element_type = get_expression_type(module_name, function_declaration, scope, data.array_data[0], expected_element_type, declaration_database);
        if (!element_type.has_value())
            return std::nullopt;

        // A list with a pointer that may be null is a list of Optional pointers.
        {
            std::optional<iris::Type_reference> common_type = element_type;
            for (std::size_t index = 1; index < data.array_data.size(); ++index)
            {
                std::optional<iris::Type_reference> const element_value_type = get_expression_type(module_name, function_declaration, scope, data.array_data[index], expected_element_type, declaration_database);
                if (element_value_type == common_type)
                    continue;

                std::optional<iris::Type_reference> nullable_type = find_common_nullable_pointer_type(declaration_database, common_type, element_value_type);
                if (nullable_type.has_value())
                    common_type = std::move(nullable_type);
            }

            // A list of pointers is also a list of Optional pointers when that is what is expected.
            std::optional<iris::Type_reference> const underlying_expected_type = expected_element_type.has_value() ? get_underlying_type(declaration_database, expected_element_type.value()) : std::nullopt;
            if (underlying_expected_type.has_value() && is_optional_represented_as_pointer(underlying_expected_type.value()))
            {
                std::optional<iris::Type_reference> const type_with_expected = find_common_nullable_pointer_type(declaration_database, expected_element_type, common_type);
                if (type_with_expected.has_value() && type_with_expected.value() == underlying_expected_type.value())
                    common_type = expected_element_type;
            }

            element_type = std::move(common_type);
        }

        // A list that mixes C_strings and pointers to characters is a list of *C_char, because
        // some of its elements may not be terminated.
        if (iris::is_c_string(element_type.value()))
        {
            bool has_c_string = false;
            bool has_c_char_pointer = false;
            for (iris::Statement const& element : data.array_data)
            {
                std::optional<iris::Type_reference> const element_value_type = get_expression_type(module_name, function_declaration, scope, element, expected_element_type, declaration_database);
                std::optional<iris::Type_reference> const underlying_element_type = element_value_type.has_value() ? get_underlying_type(declaration_database, element_value_type.value()) : std::nullopt;
                if (!underlying_element_type.has_value() || !iris::is_c_string(underlying_element_type.value()))
                    continue;

                if (iris::is_c_string_type_reference(underlying_element_type.value()))
                    has_c_string = true;
                else
                    has_c_char_pointer = true;
            }

            if (has_c_string && has_c_char_pointer)
                element_type = iris::create_c_char_pointer_type_reference(false);
        }

        // A C_string has the bits of a *C_char, so a list of them can be a list of *C_char.
        if (expected_element_type.has_value() && iris::is_c_string_type_reference(element_type.value()))
        {
            std::optional<iris::Type_reference> const underlying_expected_element_type = get_underlying_type(declaration_database, expected_element_type.value());
            if (underlying_expected_element_type.has_value() && iris::is_c_string(underlying_expected_element_type.value()) && !iris::is_c_string_type_reference(underlying_expected_element_type.value()))
            {
                Pointer_type const& pointer_type = std::get<Pointer_type>(underlying_expected_element_type->data);
                if (!pointer_type.is_mutable)
                    element_type = expected_element_type.value();
            }
        }

        // A Soa_array has no conversion from a Constant_array: the literal builds it directly.
        std::optional<iris::Type_reference> const underlying_array_type = expected_array_type.has_value() ? get_underlying_type(declaration_database, expected_array_type.value()) : std::nullopt;
        if (underlying_array_type.has_value() && std::holds_alternative<iris::Soa_array_type>(underlying_array_type->data) && expected_element_type.has_value())
        {
            std::optional<iris::Type_reference> const underlying_expected_element_type = get_underlying_type(declaration_database, expected_element_type.value());

            bool const has_expected_elements = std::all_of(
                data.array_data.begin(),
                data.array_data.end(),
                [&](iris::Statement const& element) -> bool
                {
                    std::optional<iris::Type_reference> const type = get_expression_type(module_name, function_declaration, scope, element, expected_element_type, declaration_database);
                    return type.has_value() && get_underlying_type(declaration_database, type.value()) == underlying_expected_element_type;
                }
            );

            if (has_expected_elements && std::get<iris::Soa_array_type>(underlying_array_type->data).size == data.array_data.size())
            {
                return Type_info
                {
                    .type = expected_array_type.value(),
                    .is_mutable = false,
                };
            }
        }

        return Type_info
        {
            .type = create_constant_array_type_reference({element_type.value()}, data.array_data.size()),
            .is_mutable = false,
        };
    }

    // Validation rejects '->' and '*' on an Optional::<*T>. Typing them as if the Optional were its
    // pointer keeps that the only error, instead of one for each use of the result.
    static std::optional<iris::Type_reference> get_dereferenced_pointer_type(
        iris::Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> type
    )
    {
        if (!type.has_value() || is_pointer(type.value()))
            return type;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type.value());
        if (underlying_type.has_value() && is_optional_represented_as_pointer(underlying_type.value()))
            return iris::get_optional_value_type(underlying_type.value());

        return type;
    }

    static std::optional<Type_info> get_dereference_and_access_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Dereference_and_access_expression const& data = std::get<iris::Dereference_and_access_expression>(expression.data);

        std::optional<Type_reference> const left_side_type = get_dereferenced_pointer_type(
            declaration_database,
            get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database)
        );
        if (!left_side_type.has_value() || !is_non_void_pointer(left_side_type.value()) || !is_pointer(left_side_type.value()))
            return std::nullopt;

        iris::Pointer_type const& pointer_type = std::get<iris::Pointer_type>(left_side_type->data);

        std::optional<Type_reference> left_side_value_type = remove_pointer(left_side_type.value());
        if (!left_side_value_type.has_value())
            return std::nullopt;

        left_side_value_type = resolve_array_alias(declaration_database, left_side_value_type.value());

        // `p->length`, `p->capacity` and `p->push(...)` on a *Fixed_capacity_array. The methods
        // can mutate only through a *mutable pointer, which validation checks.
        if (std::holds_alternative<iris::Fixed_capacity_array_type>(left_side_value_type->data))
        {
            if (data.member_name == "length" || data.member_name == "capacity")
            {
                return Type_info
                {
                    .type = iris::create_integer_type_type_reference(64, false),
                    .is_mutable = false,
                };
            }
            else if (data.member_name == "view")
            {
                return get_view_member_type_info();
            }
            else if (std::optional<std::string_view> const method_name = get_fixed_capacity_array_method_builtin_name(data.member_name); method_name.has_value())
            {
                return Type_info
                {
                    .type = create_builtin_type_reference(std::pmr::string{method_name.value()}),
                    .is_mutable = false,
                };
            }

            return std::nullopt;
        }

        // `p->length`, `p->data` and `p->view(start, end)` on a *Array_slice or a *String_view.
        if (std::holds_alternative<iris::Array_slice_type>(left_side_value_type->data) || iris::is_string_view_type_reference(left_side_value_type.value()))
            return get_slice_member_type_info(left_side_value_type.value(), data.member_name);

        // `p->view(start, end)` on a *Constant_array.
        if (std::holds_alternative<iris::Constant_array_type>(left_side_value_type->data))
        {
            if (data.member_name == "view")
                return get_view_member_type_info();

            return std::nullopt;
        }

        std::optional<Type_reference> const underlying_type =
            std::holds_alternative<iris::Custom_type_reference>(left_side_value_type->data) ?
            get_underlying_type(declaration_database, left_side_value_type.value()) :
            left_side_value_type;

        if (underlying_type.has_value() && std::holds_alternative<iris::Type_instance>(underlying_type->data))
        {
            Type_instance const& type_instance = std::get<iris::Type_instance>(underlying_type->data);
            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, type_instance);
            if (std::holds_alternative<iris::Struct_declaration>(storage.data))
            {
                Struct_declaration const& struct_declaration = std::get<iris::Struct_declaration>(storage.data);
                auto const location = std::find_if(
                    struct_declaration.member_names.begin(),
                    struct_declaration.member_names.end(),
                    [&](std::pmr::string const& member_name) -> bool {
                        return member_name == data.member_name;
                    }
                );
                if (location != struct_declaration.member_names.end())
                {
                    std::size_t const member_index = std::distance(struct_declaration.member_names.begin(), location);
                    return Type_info
                    {
                        .type = struct_declaration.member_types[member_index],
                        .is_mutable = pointer_type.is_mutable,
                    };
                }
            }
            else if (std::holds_alternative<iris::Union_declaration>(storage.data))
            {
                std::optional<Type_reference> member_type = get_declaration_member_type(Declaration{ .data = &std::get<iris::Union_declaration>(storage.data) }, data.member_name);
                if (member_type.has_value())
                    return create_type_info(std::move(member_type), pointer_type.is_mutable);
            }
            else if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
            {
                return get_tagged_union_member_type_info(std::get<iris::Tagged_union_declaration>(storage.data), data.member_name, false, pointer_type.is_mutable);
            }
        }

        std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, left_side_value_type.value());
        if (!declaration.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> member_type = get_declaration_member_type(
            declaration.value(),
            data.member_name
        );
        if (!member_type.has_value())
        {
            std::optional<Type_info> const implicit_function_type = get_implicit_function_type(
                declaration_database,
                module_name,
                declaration->module_name,
                data.member_name
            );
            return implicit_function_type;
        }

        bool const is_tag = std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data) && data.member_name == "tag";

        return Type_info
        {
            .type = std::move(member_type.value()),
            .is_mutable = pointer_type.is_mutable && !is_tag,
        };
    }

    static std::optional<Type_info> get_instance_call_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Instance_call_expression const& data = std::get<iris::Instance_call_expression>(expression.data);

        // Simd builtins are typed by the call around them, see find_simd_builtin_call.
        {
            iris::Expression const& left_hand_side = statement.expressions[data.left_hand_side.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(left_hand_side.data) && is_simd_builtin_function_name(std::get<iris::Variable_expression>(left_hand_side.data).name))
                return get_builtin_function_type_info(std::get<iris::Variable_expression>(left_hand_side.data).name);
        }

        // Check builtin functions:
        {
            iris::Expression const& left_hand_side = statement.expressions[data.left_hand_side.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(left_hand_side.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_hand_side.data);
                
                if (variable_expression.name == "create_stack_array_uninitialized")
                {
                    std::pmr::vector<iris::Type_reference> element_type;
                    if (data.arguments.size() > 0)
                    {
                        iris::Statement const argument = data.arguments[0];
                        if (!argument.expressions.empty() && std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                        {
                            iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument.expressions[0].data);
                            element_type.push_back(type_expression.type);
                        }
                    }

                    iris::Function_type function_type
                    {
                        .input_parameter_types = {create_integer_type_type_reference(64, false)},
                        .output_parameter_types = {create_array_slice_type_reference(element_type, true)},
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {"length"}, {"stack_array"}),
                        .is_mutable = false,
                    };
                }
                else if (variable_expression.name == "create_optional")
                {
                    std::pmr::vector<iris::Type_reference> value_type;
                    if (data.arguments.size() > 0)
                    {
                        iris::Statement const argument = data.arguments[0];
                        if (!argument.expressions.empty() && std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                        {
                            iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument.expressions[0].data);
                            value_type.push_back(type_expression.type);
                        }
                    }

                    iris::Function_type function_type
                    {
                        .input_parameter_types = {},
                        .output_parameter_types = {create_optional_type_reference(value_type)},
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {}, {"optional"}),
                        .is_mutable = false,
                    };
                }
                else if (variable_expression.name == "reinterpret_as")
                {
                    std::pmr::vector<iris::Type_reference> element_type;
                    if (data.arguments.size() > 0)
                    {
                        iris::Statement const argument = data.arguments[0];
                        if (!argument.expressions.empty())
                        {
                            if (std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                            {
                                iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument.expressions[0].data);
                                element_type.push_back(type_expression.type);
                            }
                            else if (std::holds_alternative<iris::Reflection_expression>(argument.expressions[0].data))
                            {
                                std::optional<iris::Type_reference> type = get_expression_type(module_name, nullptr, scope, argument, argument.expressions[0], std::nullopt, declaration_database);
                                if (type.has_value())
                                    element_type.push_back(type.value());
                            }
                        }
                    }

                    iris::Function_type function_type
                    {
                        .input_parameter_types = { create_fundamental_type_type_reference(Fundamental_type::Any_type) },
                        .output_parameter_types = { element_type },
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {"value"}, {"result"}),
                        .is_mutable = false,
                    };
                }
                else if (variable_expression.name == "reinterpret_slice")
                {
                    // reinterpret_slice::<U>(source) and reinterpret_slice::<mutable U>(source) produce
                    // an Array_slice::<U>, mutable when the type argument is.
                    std::pmr::vector<iris::Type_reference> element_type;
                    if (data.arguments.size() > 0)
                    {
                        iris::Statement const argument = data.arguments[0];
                        if (!argument.expressions.empty())
                        {
                            if (std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                            {
                                iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument.expressions[0].data);
                                element_type.push_back(type_expression.type);
                            }
                            else if (std::holds_alternative<iris::Reflection_expression>(argument.expressions[0].data))
                            {
                                std::optional<iris::Type_reference> type = get_expression_type(module_name, nullptr, scope, argument, argument.expressions[0], std::nullopt, declaration_database);
                                if (type.has_value())
                                    element_type.push_back(type.value());
                            }
                        }
                    }

                    bool const is_mutable = !data.arguments_mutability.empty() ? data.arguments_mutability.front() : false;

                    iris::Function_type function_type
                    {
                        .input_parameter_types = { create_fundamental_type_type_reference(Fundamental_type::Any_type) },
                        .output_parameter_types = { create_array_slice_type_reference(std::move(element_type), is_mutable) },
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {"source"}, {"result"}),
                        .is_mutable = false,
                    };
                }
                else if (variable_expression.name == "create_soa_array_view_from_pointer")
                {
                    std::pmr::vector<iris::Type_reference> element_type;
                    if (data.arguments.size() > 0)
                    {
                        iris::Statement const argument = data.arguments[0];
                        if (!argument.expressions.empty() && std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                        {
                            iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument.expressions[0].data);
                            element_type.push_back(type_expression.type);
                        }
                    }

                    bool const is_mutable = !data.arguments_mutability.empty() ? data.arguments_mutability.front() : false;

                    iris::Type_reference const output_type
                    {
                        .data = iris::Soa_array_view_type
                        {
                            .value_type = element_type,
                            .is_mutable = is_mutable,
                        }
                    };

                    iris::Function_type function_type
                    {
                        .input_parameter_types = {
                            create_pointer_type_type_reference({}, false),
                            create_integer_type_type_reference(64, false)
                        },
                        .output_parameter_types = {output_type},
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {"data", "length"}, {"result"}),
                        .is_mutable = false,
                    };
                }
                else if (variable_expression.name == "calculate_soa_array_size_bytes")
                {
                    iris::Function_type function_type
                    {
                        .input_parameter_types = { create_integer_type_type_reference(64, false) },
                        .output_parameter_types = { create_integer_type_type_reference(64, false) },
                        .is_variadic = false,
                    };

                    return Type_info
                    {
                        .type = create_function_type_type_reference(std::move(function_type), {"capacity"}, {"result"}),
                        .is_mutable = false,
                    };
                }
            }
        }

        std::optional<Custom_type_reference> custom_type_reference = get_function_constructor_type_reference(
            declaration_database,
            module_name,
            statement.expressions[data.left_hand_side.expression_index],
            statement
        );
        if (!custom_type_reference.has_value())
            return std::nullopt;

        std::optional<std::pmr::vector<iris::Statement>> arguments = resolve_instance_call_arguments(declaration_database, data.arguments);
        if (!arguments.has_value())
            return std::nullopt;

        Instance_call_key const key = {
            .module_name = custom_type_reference->module_reference.name,
            .function_constructor_name = custom_type_reference->name,
            .arguments = std::move(arguments.value())
        };

        return get_instanced_function_type(declaration_database, key);
    }

    static std::optional<Type_info> get_lambda_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(expression.data);

        // The expected type supplies whatever the literal left out.
        std::optional<iris::Lambda_type> const expected_lambda_type = resolve_lambda_type(declaration_database, expected_expression_type);

        std::pmr::vector<iris::Type_reference> input_parameter_types;
        input_parameter_types.reserve(lambda_expression.parameter_names.size());

        for (std::size_t index = 0; index < lambda_expression.parameter_names.size(); ++index)
        {
            // An explicitly written parameter type always wins over the expected one.
            if (index < lambda_expression.parameter_types.size() && lambda_expression.parameter_types[index].has_value())
            {
                input_parameter_types.push_back(lambda_expression.parameter_types[index].value());
                continue;
            }

            if (expected_lambda_type.has_value() && index < expected_lambda_type->input_parameter_types.size())
            {
                input_parameter_types.push_back(expected_lambda_type->input_parameter_types[index]);
                continue;
            }

            // Nothing to infer this parameter from.
            return std::nullopt;
        }

        std::pmr::vector<iris::Type_reference> output_parameter_types;

        if (lambda_expression.return_type.has_value())
        {
            output_parameter_types.push_back(lambda_expression.return_type.value());
        }
        else if (expected_lambda_type.has_value())
        {
            output_parameter_types = expected_lambda_type->output_parameter_types;
        }
        else
        {
            // Infer the return type from the body, with the resolved parameters in scope.
            Scope body_scope = scope;
            for (std::size_t index = 0; index < lambda_expression.parameter_names.size(); ++index)
            {
                body_scope.variables.push_back(
                    create_variable(
                        lambda_expression.parameter_names[index],
                        input_parameter_types[index],
                        false,
                        false,
                        std::optional<iris::Source_position>{std::nullopt}
                    )
                );
            }

            std::optional<iris::Type_reference> body_type = get_expression_type(
                module_name,
                function_declaration,
                body_scope,
                lambda_expression.body,
                std::nullopt,
                declaration_database
            );

            // A block body has no value of its own; its type comes from its returns.
            if (!body_type.has_value())
            {
                body_type = get_block_body_return_type(
                    module_name,
                    function_declaration,
                    body_scope,
                    lambda_expression.body,
                    declaration_database
                );
            }

            if (body_type.has_value())
                output_parameter_types.push_back(body_type.value());
        }

        return Type_info
        {
            .type = create_lambda_type_type_reference(std::move(input_parameter_types), std::move(output_parameter_types)),
            .is_mutable = false,
        };
    }

    static std::optional<Type_info> get_instantiate_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<iris::Type_reference> const type_to_instantiate =
            expected_expression_type.has_value() ?
            expected_expression_type.value() :            
            get_type_to_instantiate(
                module_name,
                function_declaration,
                scope,
                statement,
                expression,
                std::nullopt,
                declaration_database
            );

        if (!type_to_instantiate.has_value())
            return std::nullopt;

        iris::Type_reference const array_type = resolve_array_alias(declaration_database, type_to_instantiate.value());

        // A String_view has the layout of an Array_slice, so `{}` gives an empty view.
        if (std::holds_alternative<iris::Array_slice_type>(array_type.data) || iris::is_string_view_type_reference(array_type))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        if (std::holds_alternative<iris::Optional_type>(array_type.data) ||
            std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data) ||
            std::holds_alternative<iris::Simd_type>(array_type.data) ||
            std::holds_alternative<iris::Simd_mask_type>(array_type.data))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        if (std::holds_alternative<iris::Soa_array_type>(array_type.data))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        if (std::holds_alternative<iris::Soa_array_view_type>(array_type.data))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        if (is_primitive_type(array_type) || is_constant_array_type_reference(array_type))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        std::optional<Declaration> const declaration = find_underlying_declaration(
            declaration_database,
            type_to_instantiate.value()
        );
        if (!declaration.has_value())
            return std::nullopt;

        if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data) || std::holds_alternative<iris::Union_declaration const*>(declaration->data) || std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data) || std::holds_alternative<iris::Type_constructor const*>(declaration->data) || std::holds_alternative<iris::Enum_declaration const*>(declaration->data))
        {
            return Type_info
            {
                .type = type_to_instantiate.value(),
                .is_mutable = false,
            };
        }

        return std::nullopt;
    }

    static std::optional<Type_info> get_reflection_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Reflection_expression const& data = std::get<iris::Reflection_expression>(expression.data);

        if (data.name == "size_of" || data.name == "alignment_of" || data.name == "simd_lane_count")
        {
            return Type_info
            {
                .type = iris::create_integer_type_type_reference(64, false),
                .is_mutable = false,
            };   
        }
        else if (data.name == "member_count" || data.name == "member_offset" || data.name == "member_type" || data.name == "enum_count")
        {
            return Type_info
            {
                .type = iris::create_integer_type_type_reference(64, false),
                .is_mutable = false,
            };
        }
        else if (data.name == "enum_value")
        {
            return Type_info
            {
                .type = iris::create_integer_type_type_reference(32, true),
                .is_mutable = false,
            };
        }
        else if (data.name == "member_access")
        {
            if (data.type_arguments.size() != 1 || data.arguments.size() != 2)
                return std::nullopt;

            std::optional<std::uint64_t> const member_index = get_constant_integer_value(statement, statement.expressions[data.arguments[1].expression_index]);
            if (!member_index.has_value())
                return std::nullopt;

            std::optional<iris::Type_reference> member_type = get_reflection_member_type(declaration_database, data.type_arguments[0], member_index.value());
            if (!member_type.has_value())
                return std::nullopt;

            std::optional<Type_info> const value_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.arguments[0].expression_index], std::nullopt, declaration_database);
            bool const is_mutable = [&]() -> bool
            {
                if (!value_type_info.has_value())
                    return false;

                if (std::holds_alternative<iris::Pointer_type>(value_type_info->type.data))
                    return std::get<iris::Pointer_type>(value_type_info->type.data).is_mutable;

                return value_type_info->is_mutable;
            }();

            return Type_info
            {
                .type = std::move(member_type.value()),
                .is_mutable = is_mutable,
            };
        }
        else if (data.name == "member_name" || data.name == "type_name" || data.name == "enum_name")
        {
            return Type_info
            {
                .type = create_c_string_type_reference(),
                .is_mutable = false,
            };
        }
        else if (data.name == "get_type_kind")
        {
            return Type_info
            {
                .type = create_custom_type_reference("iris.builtin", "Type_kind"),
                .is_mutable = false,
            };
        }
        else if (data.name == "type_of")
        {
            if (data.arguments.empty())
                return std::nullopt;
            
            return get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.arguments[0].expression_index], std::nullopt, declaration_database);
        }

        return std::nullopt;
    }

    static std::optional<Type_info> get_unary_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Unary_expression const& data = std::get<iris::Unary_expression>(expression.data);

        switch (data.operation)
        {
            case iris::Unary_operation::Not:
                return get_not_expression_type_info(module_name, scope, statement, data, declaration_database);
            case iris::Unary_operation::Bitwise_not:
            case iris::Unary_operation::Minus:
            case iris::Unary_operation::Pre_increment:
            case iris::Unary_operation::Post_increment:
            case iris::Unary_operation::Pre_decrement:
            case iris::Unary_operation::Post_decrement:
            case iris::Unary_operation::Move:
            {
                std::optional<iris::Type_reference> type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);
                if (!type.has_value())
                    return std::nullopt;

                return Type_info
                {
                    .type = std::move(type.value()),
                    .is_mutable = false,
                };
            }
            case iris::Unary_operation::Indirection:
            {
                std::optional<iris::Type_reference> const expression_type = get_dereferenced_pointer_type(
                    declaration_database,
                    get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database)
                );
                if (!expression_type.has_value())
                    return std::nullopt;

                if (is_pointer(expression_type.value()))
                {
                    Pointer_type const& pointer_type = std::get<Pointer_type>(expression_type.value().data);
                    if (pointer_type.element_type.empty())
                        return std::nullopt;

                    return Type_info
                    {
                        .type = pointer_type.element_type[0],
                        .is_mutable = pointer_type.is_mutable,
                    };
                }
                else
                {
                    return std::nullopt;
                }
            }
            case iris::Unary_operation::Address_of:
            {
                std::optional<Type_info> const expression_type_info = get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);
                if (!expression_type_info.has_value())
                {
                    return Type_info
                    {
                        .type = create_pointer_type_type_reference({}, true),
                        .is_mutable = false,
                    };
                }

                return Type_info
                {
                    .type = create_pointer_type_type_reference({expression_type_info->type}, expression_type_info->is_mutable),
                    .is_mutable = false,
                };
            }
        }

        return std::nullopt;
    }

    static std::optional<Type_info> get_variable_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        Variable_expression const& data = std::get<iris::Variable_expression>(expression.data);

        // Try variable:
        {
            auto const location = std::find_if(
                scope.variables.begin(),
                scope.variables.end(),
                [&](Variable const& variable) -> bool {
                    return variable.name == data.name;
                }
            );
            if (location != scope.variables.end())
            {
                return Type_info
                {
                    .type = location->type,
                    .is_mutable = location->is_mutable,
                };
            }
        }

        // Try declarations:
        {
            std::optional<Declaration> const declaration_optional = find_declaration(
                declaration_database,
                module_name,
                data.name
            );
            if (declaration_optional.has_value())
            {
                if (std::holds_alternative<Global_variable_declaration const*>(declaration_optional->data))
                {
                    Global_variable_declaration const& global_variable_declaration = *std::get<Global_variable_declaration const*>(declaration_optional->data);
                    if (global_variable_declaration.type.has_value())
                    {
                        return Type_info
                        {
                            .type = global_variable_declaration.type.value(),
                            .is_mutable = global_variable_declaration.global_type == Global_variable_type::Mutable,
                        };
                    }

                    std::optional<iris::Type_reference> type = get_expression_type(module_name, nullptr, scope, global_variable_declaration.initial_value, std::nullopt, declaration_database);
                    if (!type.has_value())
                        return std::nullopt;
                
                    return Type_info
                    {
                        .type = std::move(type.value()),
                        .is_mutable = global_variable_declaration.global_type == Global_variable_type::Mutable,
                    };
                }
                else if (std::holds_alternative<Function_declaration const*>(declaration_optional->data))
                {
                    Function_declaration const& function_declaration = *std::get<Function_declaration const*>(declaration_optional->data);
                    
                    return Type_info
                    {
                        .type = create_function_type_type_reference(
                            function_declaration.type,
                            function_declaration.input_parameter_names,
                            function_declaration.output_parameter_names
                        ),
                        .is_mutable = false,
                    };
                }
            }
        }

        // Try builtins:
        {
            if (is_builtin_function_name(data.name))
            {
                return Type_info
                {
                    .type = create_builtin_type_reference(data.name),
                    .is_mutable = false,
                };
            }

            if (data.name == "Type_kind")
            {
                std::optional<Declaration> const declaration_optional = find_underlying_declaration(
                    declaration_database,
                    "iris.builtin",
                    "Type_kind"
                );

                if (declaration_optional.has_value())
                {
                    if (std::holds_alternative<Enum_declaration const*>(declaration_optional->data))
                    {
                        return Type_info
                        {
                            .type = create_custom_type_reference("iris.builtin", "Type_kind"),
                            .is_mutable = false,
                        };
                    }
                }
            }
        }

        return std::nullopt;
    }

    std::optional<Type_info> get_expression_type_info(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        if (std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(scope, statement, expression))
        {
            std::optional<iris::Type_reference> sink_type = get_pipeline_sink_type(module_name, function_declaration, scope, statement, sink_call.value(), declaration_database);
            return create_type_info(std::move(sink_type), false);
        }

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            return get_access_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Access_array_expression>(expression.data))
        {
            return get_access_array_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Binary_expression>(expression.data))
        {
            return get_binary_expression_type_info(module_name, scope, statement, std::get<iris::Binary_expression>(expression.data), declaration_database);
        }
        else if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            return get_call_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Cast_expression>(expression.data))
        {
            Cast_expression const& data = std::get<iris::Cast_expression>(expression.data);
            return Type_info
            {
                .type = data.destination_type,
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Constant_expression>(expression.data))
        {
            Constant_expression const& data = std::get<iris::Constant_expression>(expression.data);
            return Type_info
            {
                .type = data.type,
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            return get_constant_array_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Defer_expression>(expression.data))
        {
            Defer_expression const& data = std::get<iris::Defer_expression>(expression.data);
            std::optional<Type_reference> type = get_expression_type(module_name, nullptr, scope, statement, statement.expressions[data.expression_to_defer.expression_index], std::nullopt, declaration_database);
            if (!type.has_value())
                return std::nullopt;

            return Type_info
            {
                .type = std::move(type.value()),
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            return get_dereference_and_access_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Instance_call_expression>(expression.data))
        {
            return get_instance_call_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            return get_lambda_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            return get_instantiate_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Null_pointer_expression>(expression.data))
        {
            return Type_info
            {
                .type = create_null_pointer_type_type_reference(),
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
        {
            Parenthesis_expression const& data = std::get<iris::Parenthesis_expression>(expression.data);
            return get_expression_type_info(module_name, nullptr, scope, statement, statement.expressions[data.expression.expression_index], std::nullopt, declaration_database);
        }
        else if (std::holds_alternative<iris::Range_expression>(expression.data))
        {
            return get_range_expression_type_info(module_name, scope, statement, std::get<iris::Range_expression>(expression.data), declaration_database);
        }
        else if (std::holds_alternative<iris::Statement_block_expression>(expression.data))
        {
            Statement_block_expression const& data = std::get<iris::Statement_block_expression>(expression.data);
            if (data.result.expressions.empty())
                return std::nullopt;

            Scope block_scope = scope;
            add_statement_block_variables_to_scope(module_name, function_declaration, block_scope, data.statements, declaration_database);
            return get_expression_type_info(module_name, function_declaration, block_scope, data.result, data.result.expressions[0], expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Reflection_expression>(expression.data))
        {
            return get_reflection_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
        {
            Ternary_condition_expression const& data = std::get<iris::Ternary_condition_expression>(expression.data);
            std::optional<iris::Type_reference> type = get_expression_type(module_name, nullptr, scope, data.then_statement, std::nullopt, declaration_database);
            if (!type.has_value())
                return std::nullopt;

            // When one branch is a C_string and the other a pointer to characters, the result may
            // not be terminated, so it is a *C_char.
            std::optional<iris::Type_reference> const else_type = get_expression_type(module_name, nullptr, scope, data.else_statement, std::nullopt, declaration_database);
            if (else_type.has_value())
            {
                std::optional<iris::Type_reference> const then_underlying_type = get_underlying_type(declaration_database, type.value());
                std::optional<iris::Type_reference> const else_underlying_type = get_underlying_type(declaration_database, else_type.value());
                if (then_underlying_type.has_value() && else_underlying_type.has_value())
                {
                    bool const is_then_c_string = iris::is_c_string_type_reference(then_underlying_type.value());
                    bool const is_else_c_string = iris::is_c_string_type_reference(else_underlying_type.value());
                    if (is_then_c_string != is_else_c_string && iris::is_c_string(is_then_c_string ? else_underlying_type.value() : then_underlying_type.value()))
                        type = iris::create_c_char_pointer_type_reference(false);
                }

                // When one branch may be null, so may the result.
                if (type.value() != else_type.value())
                {
                    std::optional<iris::Type_reference> nullable_type = find_common_nullable_pointer_type(declaration_database, type, else_type);
                    if (nullable_type.has_value())
                        type = std::move(nullable_type);
                }
            }

            return Type_info
            {
                .type = std::move(type.value()),
                .is_mutable = false,
            };
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            return get_unary_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            return get_variable_expression_type_info(module_name, function_declaration, scope, statement, expression, expected_expression_type, declaration_database);
        }
        else
        {
            return std::nullopt;
        }
    }

    std::optional<iris::Type_reference> get_expression_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expected_expression_type,
        iris::Declaration_database const& declaration_database
    )
    {
        std::optional<Type_info> type_info = get_expression_type_info(
            module_name,
            function_declaration,
            scope,
            statement,
            expression,
            expected_expression_type,
            declaration_database
        );
        if (!type_info.has_value())
            return std::nullopt;

        return type_info->type;
    }

    std::optional<Custom_type_reference> get_function_constructor_type_reference_using_scope(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        std::optional<iris::Type_reference> const expression_type = get_expression_type(
            module_name,
            nullptr,
            scope,
            statement,
            expression,
            std::nullopt,
            declaration_database
        );
        if (expression_type.has_value() && std::holds_alternative<iris::Custom_type_reference>(expression_type.value().data))
        {
            return std::get<iris::Custom_type_reference>(expression_type.value().data);
        }

        // A variable hides the function constructor or the import alias that has its name.
        iris::Expression const* named_expression = &expression;
        if (std::holds_alternative<iris::Access_expression>(expression.data))
            named_expression = &statement.expressions[std::get<iris::Access_expression>(expression.data).expression.expression_index];
        if (std::holds_alternative<iris::Variable_expression>(named_expression->data) && find_variable_from_scope(scope, std::get<iris::Variable_expression>(named_expression->data).name) != nullptr)
            return std::nullopt;

        return get_function_constructor_type_reference(
            declaration_database,
            module_name,
            expression,
            statement
        );
    }

    std::optional<iris::Type_reference> get_instance_call_implicit_first_argument(
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& left_hand_side,
        iris::Declaration_database const& declaration_database
    )
    {
        if (std::holds_alternative<iris::Access_expression>(left_hand_side.data))
        {
            Access_expression const& data = std::get<iris::Access_expression>(left_hand_side.data);
            std::optional<iris::Type_reference> const type_reference = get_expression_type(
                module_name,
                nullptr,
                scope,
                statement,
                statement.expressions[data.expression.expression_index],
                std::nullopt,
                declaration_database
            );
            if (!type_reference.has_value())
                return std::nullopt;
            
            Type_reference pointer_type = create_pointer_type_type_reference({type_reference.value()}, true);
            return pointer_type;
        }

        return std::nullopt;
    }

    void deduce_type(
        iris::Function_constructor const& function_constructor,
        iris::Type_reference const& parameter_type,
        iris::Type_reference const& argument_type,
        std::pmr::vector<std::optional<Type_reference>>& deduced_parameters
    )
    {
        if (std::holds_alternative<Parameter_type>(parameter_type.data))
        {
            Parameter_type const& value = std::get<Parameter_type>(parameter_type.data);

            auto const is_parameter = [&](iris::Function_constructor_parameter const& parameter) -> bool {
                return parameter.name == value.name;
            };

            auto const location = std::find_if(function_constructor.parameters.begin(), function_constructor.parameters.end(), is_parameter);
            if (location == function_constructor.parameters.end())
                return;
            
            std::size_t const parameter_index = std::distance(function_constructor.parameters.begin(), location);
            deduced_parameters[parameter_index] = argument_type;
        }
        else if (std::holds_alternative<Pointer_type>(parameter_type.data) && std::holds_alternative<Pointer_type>(argument_type.data))
        {
            Pointer_type const& parameter_pointer_type = std::get<Pointer_type>(parameter_type.data);
            Pointer_type const& argument_pointer_type = std::get<Pointer_type>(argument_type.data);
            if (!parameter_pointer_type.element_type.empty() && !argument_pointer_type.element_type.empty())
            {
                deduce_type(
                    function_constructor,
                    parameter_pointer_type.element_type[0],
                    argument_pointer_type.element_type[0],
                    deduced_parameters
                );
            }
        }
        else if (std::holds_alternative<Array_slice_type>(parameter_type.data))
        {
            // A slice parameter deduces its element type from a slice, from a Constant_array (which
            // converts to a slice of the whole array) and from a String_view (a slice of C_char).
            Array_slice_type const& parameter_slice_type = std::get<Array_slice_type>(parameter_type.data);
            if (parameter_slice_type.element_type.empty())
                return;

            std::optional<Type_reference> argument_element_type;
            if (std::holds_alternative<Array_slice_type>(argument_type.data))
            {
                Array_slice_type const& argument_slice_type = std::get<Array_slice_type>(argument_type.data);
                if (!argument_slice_type.element_type.empty())
                    argument_element_type = argument_slice_type.element_type[0];
            }
            else if (std::holds_alternative<Constant_array_type>(argument_type.data))
            {
                Constant_array_type const& argument_array_type = std::get<Constant_array_type>(argument_type.data);
                if (!argument_array_type.value_type.empty())
                    argument_element_type = argument_array_type.value_type[0];
            }
            else if (is_string_view_type_reference(argument_type))
            {
                argument_element_type = create_fundamental_type_type_reference(Fundamental_type::C_char);
            }

            if (argument_element_type.has_value())
            {
                deduce_type(
                    function_constructor,
                    parameter_slice_type.element_type[0],
                    argument_element_type.value(),
                    deduced_parameters
                );
            }
        }
        else if (std::holds_alternative<Type_instance>(parameter_type.data) && std::holds_alternative<Type_instance>(argument_type.data))
        {
            Type_instance const& parameter_type_instance = std::get<Type_instance>(parameter_type.data);
            Type_instance const& argument_type_instance = std::get<Type_instance>(argument_type.data);

            if (parameter_type_instance.type_constructor.module_reference.name == argument_type_instance.type_constructor.module_reference.name)
            {
                for (std::size_t index = 0; index < parameter_type_instance.arguments.size(); ++index)
                {
                    Statement const& parameter_statement = parameter_type_instance.arguments[index];
                    Statement const& argument_statement = argument_type_instance.arguments[index];

                    if (parameter_statement.expressions.size() == argument_statement.expressions.size())
                    {
                        Expression const& parameter_expression = parameter_statement.expressions[0];
                        Expression const& argument_expression = argument_statement.expressions[0];

                        if (std::holds_alternative<Type_expression>(parameter_expression.data) && std::holds_alternative<Type_expression>(argument_expression.data))
                        {
                            Type_expression const& parameter_type_expression = std::get<Type_expression>(parameter_expression.data);
                            Type_expression const& argument_type_expression = std::get<Type_expression>(argument_expression.data);

                            deduce_type(
                                function_constructor,
                                parameter_type_expression.type,
                                argument_type_expression.type,
                                deduced_parameters
                            );
                        }
                    }
                }
            }
        }
        else if (parameter_type == argument_type)
        {

        }
    }

    std::optional<Deduced_instance_call> deduce_instance_call_arguments(
        iris::Declaration_database const& declaration_database,
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Call_expression const& call_expression,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        iris::Expression const& left_hand_side = statement.expressions[call_expression.expression.expression_index];

        std::optional<Custom_type_reference> const custom_type_reference = get_function_constructor_type_reference_using_scope(
            declaration_database,
            module_name,
            scope,
            statement,
            left_hand_side
        );
        if (!custom_type_reference.has_value())
            return std::nullopt;

        Function_constructor const* function_constructor = get_function_constructor(
            declaration_database,
            *custom_type_reference
        );
        if (function_constructor == nullptr)
            return std::nullopt;

        std::optional<iris::Type_reference> const implicit_first_argument_type = get_instance_call_implicit_first_argument(
            module_name,
            scope,
            statement,
            left_hand_side,
            declaration_database
        );

        std::pmr::vector<Type_reference> argument_types{ temporaries_allocator };
        argument_types.resize(call_expression.arguments.size() + (implicit_first_argument_type.has_value() ? 1 : 0));

        if (implicit_first_argument_type.has_value())
            argument_types[0] = implicit_first_argument_type.value();

        for (std::size_t argument_index = 0; argument_index < call_expression.arguments.size(); ++argument_index)
        {
            iris::Expression const& argument_expression = statement.expressions[call_expression.arguments[argument_index].expression_index];

            std::optional<iris::Type_reference> argument_type = get_expression_type(
                module_name,
                nullptr,
                scope,
                statement,
                argument_expression,
                std::nullopt,
                declaration_database
            );
            if (!argument_type.has_value())
                return std::nullopt;

            std::size_t const output_argument_index = implicit_first_argument_type.has_value() ? argument_index + 1 : argument_index;
            argument_types[output_argument_index] = argument_type.value();
        }

        std::pmr::vector<Function_expression const*> const function_expressions = get_all_possible_function_expressions(
            *function_constructor,
            argument_types.size(),
            temporaries_allocator
        );

        std::pmr::vector<std::optional<Type_reference>> deduced_parameters;

        auto const has_value = [](std::optional<Type_reference> const& type) -> bool {
            return type.has_value();
        };

        for (Function_expression const* function_expression : function_expressions)
        {
            deduced_parameters.clear();
            deduced_parameters.resize(function_constructor->parameters.size());

            if (std::holds_alternative<iris::Instance_call_expression>(left_hand_side.data))
            {
                iris::Instance_call_expression const& instance_call_expression = std::get<iris::Instance_call_expression>(left_hand_side.data);
                std::optional<std::pmr::vector<iris::Statement>> const arguments = resolve_instance_call_arguments(declaration_database, instance_call_expression.arguments);
                if (!arguments.has_value())
                    return std::nullopt;

                for (std::size_t index = 0; index < arguments->size(); ++index)
                {
                    iris::Statement const& argument_statement = arguments.value()[index];
                    if (argument_statement.expressions.size() == 1)
                    {
                        iris::Expression const& argument_expression = argument_statement.expressions[0];
                        if (std::holds_alternative<iris::Type_expression>(argument_expression.data))
                        {
                            iris::Type_expression const& type_expression = std::get<iris::Type_expression>(argument_expression.data);
                            deduced_parameters[index] = type_expression.type;
                        }
                    }
                }
            }

            for (std::size_t index = 0; index < function_expression->declaration.type.input_parameter_types.size(); ++index)
            {
                Type_reference const& parameter_type = function_expression->declaration.type.input_parameter_types[index];
                Type_reference const& argument_type = argument_types[index];
                
                deduce_type(
                    *function_constructor,
                    parameter_type,
                    argument_type,
                    deduced_parameters
                );

                if (std::all_of(deduced_parameters.begin(), deduced_parameters.end(), has_value))
                {
                    std::pmr::vector<Statement> const deduced_parameter_statements = create_statements_from_type_references(
                        deduced_parameters,
                        temporaries_allocator
                    );

                    return Deduced_instance_call
                    {
                        .custom_type_reference = std::move(custom_type_reference.value()),
                        .function_constructor = *function_constructor,
                        .arguments = std::move(deduced_parameter_statements),
                    };
                }
            }
        }

        return std::nullopt;
    }

    std::pmr::vector<Function_expression const*> get_all_possible_function_expressions(
        Function_constructor const& function_constructor,
        std::size_t const argument_count,
        std::pmr::polymorphic_allocator<> const& allocator
    )
    {
        std::pmr::vector<Function_expression const*> output{ allocator };
        output.reserve(1);

        auto const process_expression = [&](Expression const& expression, Statement const& statement) -> bool {

            if (std::holds_alternative<Function_expression>(expression.data))
            {
                Function_expression const& function_expression = std::get<Function_expression>(expression.data);
                if (function_expression.declaration.type.input_parameter_types.size() == argument_count)
                    output.push_back(&function_expression);
            }

            return false;
        };

        visit_expressions(function_constructor.statements, process_expression);

        return output;
    }

    std::pmr::vector<Statement> create_statements_from_type_references(
        std::span<std::optional<Type_reference> const> const type_references,
        std::pmr::polymorphic_allocator<> const& allocator
    )
    {
        std::pmr::vector<Statement> statements{allocator};
        statements.reserve(type_references.size());

        for (std::optional<Type_reference> const& type_reference : type_references)
        {
            if (type_reference.has_value())
            {
                std::pmr::vector<Expression> expressions;
                expressions.push_back(
                    Expression
                    {
                        .data = Type_expression{ .type = type_reference.value() },
                        .source_range = std::nullopt
                    }
                );

                statements.push_back(
                    Statement
                    {
                        .expressions = std::move(expressions)
                    }
                );
            }
        }

        return statements;
    }

    std::optional<iris::Type_reference> get_declaration_member_type(
        Declaration const& declaration,
        std::string_view const member_name
    )
    {
        if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
        {
            iris::Enum_declaration const& enum_declaration = *std::get<iris::Enum_declaration const*>(declaration.data);

            return iris::create_custom_type_reference(declaration.module_name, enum_declaration.name);
        }
        else if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
        {
            iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration.data);

            auto const location = std::find_if(
                struct_declaration.member_names.begin(),
                struct_declaration.member_names.end(),
                [&](std::pmr::string const& current_member_name) -> bool
                {
                    return current_member_name == member_name;
                }
            );
            if (location == struct_declaration.member_names.end())
                return std::nullopt;

            std::size_t const member_index = std::distance(struct_declaration.member_names.begin(), location);
            return struct_declaration.member_types[member_index];
        }
        else if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
        {
            iris::Union_declaration const& union_declaration = *std::get<iris::Union_declaration const*>(declaration.data);
            
            auto const location = std::find_if(
                union_declaration.member_names.begin(),
                union_declaration.member_names.end(),
                [&](std::pmr::string const& current_member_name) -> bool
                {
                    return current_member_name == member_name;
                }
            );
            if (location == union_declaration.member_names.end())
                return std::nullopt;

            std::size_t const member_index = std::distance(union_declaration.member_names.begin(), location);
            return union_declaration.member_types[member_index];
        }
        else if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
        {
            return get_member_type(*std::get<iris::Tagged_union_declaration const*>(declaration.data), member_name);
        }
        else
        {
            return std::nullopt;
        }
    }

    std::pmr::vector<Declaration_member_info> get_declaration_member_infos(
        Declaration const& declaration,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<Declaration_member_info> members{output_allocator};

        if (std::holds_alternative<Enum_declaration const*>(declaration.data))
        {
            Enum_declaration const& enum_declaration = *std::get<Enum_declaration const*>(declaration.data);

            members.reserve(enum_declaration.values.size());

            for (std::size_t member_index = 0; member_index < enum_declaration.values.size(); ++member_index)
            {
                iris::Enum_value const& enum_value = enum_declaration.values[member_index];
                Declaration_member_info member_info =
                {
                    .member_name = enum_value.name,
                    .member_type = create_custom_type_reference(declaration.module_name, enum_declaration.name),
                    .member_source_position =
                        enum_value.source_location.has_value() ?
                        std::optional<Source_position>{Source_position{enum_value.source_location->line, enum_value.source_location->column}} :
                        std::optional<Source_position>{std::nullopt},
                };

                members.push_back(std::move(member_info));
            }
        }
        else if (std::holds_alternative<Struct_declaration const*>(declaration.data))
        {
            Struct_declaration const& struct_declaration = *std::get<Struct_declaration const*>(declaration.data);

            members.reserve(struct_declaration.member_types.size());

            for (std::size_t member_index = 0; member_index < struct_declaration.member_types.size(); ++member_index)
            {
                Declaration_member_info member_info =
                {
                    .member_name = struct_declaration.member_names[member_index],
                    .member_type = struct_declaration.member_types[member_index],
                    .member_source_position = 
                        struct_declaration.member_source_positions.has_value() ?
                        std::optional<Source_position>{struct_declaration.member_source_positions.value()[member_index]} : 
                        std::optional<Source_position>{std::nullopt},
                };

                members.push_back(std::move(member_info));
            }
        }
        else if (std::holds_alternative<Union_declaration const*>(declaration.data))
        {
            Union_declaration const& union_declaration = *std::get<Union_declaration const*>(declaration.data);

            members.reserve(union_declaration.member_types.size());

            for (std::size_t member_index = 0; member_index < union_declaration.member_types.size(); ++member_index)
            {
                Declaration_member_info member_info =
                {
                    .member_name = union_declaration.member_names[member_index],
                    .member_type = union_declaration.member_types[member_index],
                    .member_source_position =
                        union_declaration.member_source_positions.has_value() ?
                        std::optional<Source_position>{union_declaration.member_source_positions.value()[member_index]} :
                        std::optional<Source_position>{std::nullopt},
                };

                members.push_back(std::move(member_info));
            }
        }
        else if (std::holds_alternative<Tagged_union_declaration const*>(declaration.data))
        {
            Tagged_union_declaration const& tagged_union = *std::get<Tagged_union_declaration const*>(declaration.data);

            for (std::size_t member_index = 0; member_index < tagged_union.member_types.size(); ++member_index)
            {
                if (!tagged_union.member_types[member_index].has_value())
                    continue;

                members.push_back(
                    Declaration_member_info
                    {
                        .member_name = tagged_union.member_names[member_index],
                        .member_type = tagged_union.member_types[member_index].value(),
                        .member_source_position =
                            tagged_union.member_source_positions.has_value() ?
                            std::optional<Source_position>{tagged_union.member_source_positions.value()[member_index]} :
                            std::optional<Source_position>{std::nullopt},
                    }
                );
            }
        }

        return members;
    }

    std::optional<Scope> calculate_scope(
        iris::Module const& core_module,
        iris::Function_declaration const& function_declaration,
        iris::Function_definition const& function_definition,
        iris::Declaration_database const& declaration_database,
        iris::Source_position const& source_position
    )
    {
        std::optional<Scope> output = std::nullopt;
        std::optional<Scope> last_scope = std::nullopt;

         auto const process_statement = [&](iris::Statement const& statement, iris::compiler::Scope const& scope) -> void {

            if (output.has_value())
                return;
            
            if (statement.expressions.empty())
            {
                last_scope = scope;
                return;
            }

            iris::Expression const& first_expression = statement.expressions[0];
            if (first_expression.source_range.has_value())
            {
                if (range_contains_position(first_expression.source_range.value(), source_position) && !is_add_scope_expression(first_expression))
                {
                    output = scope;
                }
                else if (first_expression.source_range->end.line == source_position.line)
                {
                    output = scope;

                    if (std::holds_alternative<iris::Variable_declaration_expression>(first_expression.data))
                    {
                        iris::Variable_declaration_expression const& variable = std::get<iris::Variable_declaration_expression>(first_expression.data);
                        std::optional<iris::Type_reference> const type_reference = get_expression_type(core_module.name, nullptr, scope, statement, statement.expressions[variable.right_hand_side.expression_index], std::nullopt, declaration_database);
                        if (type_reference.has_value())
                            output->variables.push_back(
                                create_variable(variable.name, type_reference.value(), variable.is_mutable, false, first_expression.source_range)
                            );
                    }
                    else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(first_expression.data))
                    {
                        iris::Variable_declaration_with_type_expression const& variable = std::get<iris::Variable_declaration_with_type_expression>(first_expression.data);

                        std::optional<iris::Type_reference> const variable_type = iris::get_variable_declaration_with_type_expression_type(statement, variable);
                        if (variable_type.has_value())
                        {
                            output->variables.push_back(
                                create_variable(variable.name, std::move(variable_type.value()), variable.is_mutable, false, first_expression.source_range)
                            );
                        }
                    }
                }
            }
        };

        iris::compiler::Scope scope = {};
        iris::compiler::add_parameters_to_scope(
            scope,
            function_declaration.input_parameter_names,
            function_declaration.type.input_parameter_types,
            function_declaration.input_parameter_source_positions
        );
        iris::compiler::add_module_pipelines_to_scope(scope, core_module);

        iris::compiler::visit_statements_using_scope(
            core_module.name,
            &function_declaration,
            scope,
            function_definition.statements,
            declaration_database,
            process_statement
        );

        if (output.has_value())
            return output.value();

        if (last_scope.has_value())
            return last_scope.value();

        return scope;
    }

    Variable const* find_variable_from_scope(
        Scope const& scope,
        std::string_view const name
    )
    {
        auto const location = std::find_if(
            scope.variables.begin(),
            scope.variables.end(),
            [&](Variable const& variable) -> bool { return variable.name == name; }
        );
        if (location == scope.variables.end())
            return nullptr;

        return &(*location);
    }

    std::shared_ptr<iris::Tagged_union_declaration const> find_switched_tagged_union(
        iris::Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& value_type
    )
    {
        if (!value_type.has_value())
            return nullptr;

        if (is_non_void_pointer(value_type.value()))
            return iris::find_tagged_union(declaration_database, remove_pointer(value_type.value()).value());

        return iris::find_tagged_union(declaration_database, value_type.value());
    }

    iris::Type_reference get_switch_case_type(
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& value_type
    )
    {
        std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union = find_switched_tagged_union(declaration_database, value_type);
        if (tagged_union == nullptr)
            return value_type;

        iris::Type_reference const type = is_non_void_pointer(value_type) ? remove_pointer(value_type).value() : value_type;
        return std::holds_alternative<iris::Type_instance>(type.data) ? tagged_union->tag_type : type;
    }

    std::optional<std::string_view> get_switch_case_member_name(
        iris::Statement const& statement,
        iris::Switch_case_expression_pair const& switch_case
    )
    {
        if (!switch_case.case_value.has_value())
            return std::nullopt;

        iris::Expression const& expression = statement.expressions[switch_case.case_value->expression_index];
        if (!std::holds_alternative<iris::Access_expression>(expression.data))
            return std::nullopt;

        return std::get<iris::Access_expression>(expression.data).member_name;
    }

    // Whether the expression names something that still holds its value afterwards, such as a variable or a
    // member. Using it as a value copies it. The result of a call, a literal and `move x` are not places.
    bool is_place(iris::Statement const& statement, std::size_t const expression_index)
    {
        if (expression_index >= statement.expressions.size())
            return false;

        iris::Expression const& expression = statement.expressions[expression_index];

        if (std::holds_alternative<iris::Variable_expression>(expression.data) || std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
            return true;

        if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
            return is_place(statement, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

        if (std::holds_alternative<iris::Cast_expression>(expression.data))
            return is_place(statement, std::get<iris::Cast_expression>(expression.data).source.expression_index);

        if (std::holds_alternative<iris::Access_expression>(expression.data))
            return is_place(statement, std::get<iris::Access_expression>(expression.data).expression.expression_index);

        // The elements of a view are not in the view itself.
        if (std::holds_alternative<iris::Access_array_expression>(expression.data))
            return true;

        return std::holds_alternative<iris::Unary_expression>(expression.data) && std::get<iris::Unary_expression>(expression.data).operation == iris::Unary_operation::Indirection;
    }

    std::optional<iris::Type_reference> get_borrowed_type(
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        if (!is_owned_type(declaration_database, type))
            return type;

        std::optional<iris::Type_reference> output = get_underlying_type(declaration_database, type);
        if (!output.has_value())
            return std::nullopt;

        auto const borrow = [](auto& value) -> void
        {
            value.is_owned = false;
            value.is_mutable = true;
        };

        if (std::holds_alternative<iris::Pointer_type>(output->data))
        {
            borrow(std::get<iris::Pointer_type>(output->data));
            return output;
        }

        if (std::holds_alternative<iris::Array_slice_type>(output->data))
        {
            borrow(std::get<iris::Array_slice_type>(output->data));
            return output;
        }

        if (std::holds_alternative<iris::Soa_array_view_type>(output->data))
        {
            borrow(std::get<iris::Soa_array_view_type>(output->data));
            return output;
        }

        if (std::holds_alternative<iris::Optional_type>(output->data) && !std::get<iris::Optional_type>(output->data).value_type.empty())
        {
            iris::Type_reference& value_type = std::get<iris::Optional_type>(output->data).value_type[0];
            std::optional<iris::Type_reference> borrowed_value_type = get_borrowed_type(declaration_database, value_type);
            if (!borrowed_value_type.has_value())
                return std::nullopt;

            value_type = std::move(borrowed_value_type.value());
            return output;
        }

        return std::nullopt;
    }

    std::optional<iris::Type_reference> get_switch_case_binding_type(
        iris::Declaration_database const& declaration_database,
        iris::Statement const& statement,
        iris::Switch_expression const& switch_expression,
        iris::Switch_case_expression_pair const& switch_case,
        std::optional<iris::Type_reference> const& value_type
    )
    {
        std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union = find_switched_tagged_union(declaration_database, value_type);
        std::optional<std::string_view> const member_name = get_switch_case_member_name(statement, switch_case);
        if (tagged_union == nullptr || !member_name.has_value() || member_name.value() == "tag")
            return std::nullopt;

        std::optional<iris::Type_reference> member_type = iris::get_member_type(*tagged_union, member_name.value());
        if (!member_type.has_value())
            return std::nullopt;

        if (!is_non_void_pointer(value_type.value()))
        {
            // Without a borrowed type, the case is reported.
            bool const is_borrowed = is_place(statement, switch_expression.value.expression_index);
            return is_borrowed ? get_borrowed_type(declaration_database, member_type.value()).value_or(member_type.value()) : member_type;
        }

        return create_pointer_type_type_reference({ std::move(member_type.value()) }, std::get<iris::Pointer_type>(value_type->data).is_mutable);
    }

    void add_switch_case_binding_to_scope(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        iris::Statement const& statement,
        iris::Switch_expression const& switch_expression,
        iris::Switch_case_expression_pair const& switch_case,
        iris::Declaration_database const& declaration_database
    )
    {
        if (!switch_case.binding_name.has_value())
            return;

        std::optional<iris::Type_reference> const value_type = get_expression_type(
            module_name,
            function_declaration,
            scope,
            statement,
            statement.expressions[switch_expression.value.expression_index],
            std::nullopt,
            declaration_database
        );
        std::optional<iris::Type_reference> binding_type = get_switch_case_binding_type(declaration_database, statement, switch_expression, switch_case, value_type);
        if (binding_type.has_value())
            scope.variables.push_back(create_variable(switch_case.binding_name.value(), std::move(binding_type.value()), false, false, switch_case.binding_source_position));
    }

    Enum_switch_cases find_enum_switch_cases(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Declaration const& enum_declaration,
        Statement const& statement,
        Switch_expression const& switch_expression,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        Enum_declaration const& declaration = *std::get<Enum_declaration const*>(enum_declaration.data);
        std::optional<std::pmr::vector<std::int32_t>> const numbers = evaluate_enum_values(declaration_database, enum_declaration.module_name, declaration, output_allocator);

        // Without the numbers, the position of the value in the enum takes their place.
        auto const get_case_number = [&](Expression_index const case_value) -> std::optional<std::int64_t>
        {
            if (numbers.has_value())
                return evaluate_integer_expression(declaration_database, module_name, statement, case_value);

            if (!is_enum_member_expression(declaration_database, module_name, statement, case_value))
                return std::nullopt;

            std::string_view const name = std::get<Access_expression>(statement.expressions[case_value.expression_index].data).member_name;
            auto const location = std::find_if(declaration.values.begin(), declaration.values.end(), [&](Enum_value const& value) -> bool { return value.name == name; });
            return location != declaration.values.end() ? std::optional<std::int64_t>{ std::distance(declaration.values.begin(), location) } : std::nullopt;
        };

        Enum_switch_cases output{ .missing_values{output_allocator}, .duplicate_cases{output_allocator} };

        std::pmr::unordered_map<std::int64_t, std::size_t> cases{output_allocator};
        for (std::size_t case_index = 0; case_index < switch_expression.cases.size(); ++case_index)
        {
            std::optional<Expression_index> const& case_value = switch_expression.cases[case_index].case_value;
            std::optional<std::int64_t> const number = case_value.has_value() ? get_case_number(case_value.value()) : std::nullopt;
            if (!number.has_value())
                continue;

            auto const [location, was_added] = cases.emplace(number.value(), case_index);
            if (!was_added)
                output.duplicate_cases.push_back({ .case_index = case_index, .first_case_index = location->second });
        }

        std::pmr::unordered_set<std::int64_t> missing_numbers{output_allocator};
        for (std::size_t index = 0; index < declaration.values.size(); ++index)
        {
            std::int64_t const number = numbers.has_value() ? numbers.value()[index] : static_cast<std::int64_t>(index);
            if (!cases.contains(number) && missing_numbers.insert(number).second)
                output.missing_values.push_back(declaration.values[index].name);
        }

        return output;
    }
}
