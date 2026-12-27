module iris.compiler.all_passes;

import std;

import iris.compiler.compile_time_pass;
import iris.compiler.implicit_function_pass;
import iris.compiler.instantiate_pass;
import iris.compiler.lambda_pass;
import iris.compiler.pipeline_pass;
import iris.core;
import iris.core.types;

namespace iris::compiler
{
    // `move x` only matters to validation, and generates the same code as `x`.
    template <typename Value_t>
    static void remove_moves(Value_t& value)
    {
        auto const remove_move = [](iris::Expression const& expression, iris::Statement const& statement) -> bool
        {
            if (std::holds_alternative<iris::Unary_expression>(expression.data))
            {
                iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
                if (unary_expression.operation == iris::Unary_operation::Move)
                {
                    // `value` is not const, and neither is anything in it.
                    auto data = statement.expressions[unary_expression.expression.expression_index].data;
                    const_cast<iris::Expression&>(expression).data = std::move(data);
                }
            }
            return false;
        };
        visit_expressions(value, remove_move);
    }

    void run_all_passes_on_module(
        iris::Module& core_module,
        All_passes_parameters const& parameters
    )
    {
        remove_moves(core_module.definitions);

        // Pipelines expand into ordinary loops first, so that every later pass sees plain code.
        run_pipeline_pass_on_module(core_module, parameters.declaration_database);

        Compile_time_parameters const compile_time_parameters
        {
            .dependencies = parameters.dependencies,
            .output_allocator = parameters.output_allocator,
            .temporaries_allocator = parameters.temporaries_allocator,
            .llvm_context = parameters.llvm_context,
            .llvm_data_layout = parameters.llvm_data_layout,
            .simd_target_info = parameters.simd_target_info,
            .declaration_database = parameters.declaration_database,
            .clang_context = parameters.clang_context,
            .is_test_mode = parameters.is_test_mode,
        };
        run_compile_time_pass_on_module(core_module, compile_time_parameters);

        run_instantiate_pass_on_module(core_module, parameters);
        run_implicit_function_pass_on_module(core_module, parameters.declaration_database, parameters.is_test_mode);
        run_lambda_pass_on_module(core_module, parameters.declaration_database, parameters.lambda_database, parameters.is_test_mode);
    }

    void run_all_passes_on_function(
        std::string_view const module_name,
        iris::Function_declaration& function_declaration,
        iris::Function_definition& function_definition,
        All_passes_parameters const& parameters
    )
    {
        remove_moves(function_definition);

        // Pipelines expand into ordinary loops first, so that every later pass sees plain code.
        run_pipeline_pass_on_function(module_name, function_declaration, function_definition, parameters.declaration_database);

        Compile_time_parameters const compile_time_parameters
        {
            .dependencies = parameters.dependencies,
            .output_allocator = parameters.output_allocator,
            .temporaries_allocator = parameters.temporaries_allocator,
            .llvm_context = parameters.llvm_context,
            .llvm_data_layout = parameters.llvm_data_layout,
            .simd_target_info = parameters.simd_target_info,
            .declaration_database = parameters.declaration_database,
            .clang_context = parameters.clang_context,
            .is_test_mode = parameters.is_test_mode,
        };
        run_compile_time_pass_on_function(module_name, function_declaration, function_definition, compile_time_parameters);
        
        run_instantiate_pass_on_function(module_name, function_declaration, function_definition, parameters);
        run_implicit_function_pass_on_function(module_name, parameters.dependencies, parameters.declaration_database, function_declaration, function_definition);
    }
}
