export module iris.compiler.validation;

import std;

import iris.compiler.analysis;
import iris.compiler.diagnostic;
import iris.core;
import iris.core.declarations;

namespace iris::compiler
{
    // The memory safety level that applies at a point in code: 'unchecked' inside an 'unsafe'
    // block, otherwise the module's @memory_safety attribute, otherwise its artifact's default,
    // otherwise 'checked'.
    export Memory_safety_level get_effective_memory_safety_level(
        iris::Module const& core_module,
        Scope const& scope,
        Declaration_database const& declaration_database
    );

    // Reports a memory safety rule violation: an error when the effective level is 'checked', a
    // warning when it is 'warn', and nothing when it is 'unchecked'.
    export std::optional<iris::compiler::Diagnostic> create_memory_safety_diagnostic(
        iris::Module const& core_module,
        Scope const& scope,
        Declaration_database const& declaration_database,
        std::optional<iris::Source_range> const& source_range,
        std::string_view message
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_module(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // Validates the body of every function constructor that the module instantiates, directly or through
    // another instance. The diagnostics are in the file that declares the function constructor.
    // Expects a module without errors.
    export std::pmr::vector<iris::compiler::Diagnostic> validate_instantiated_functions(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // Validates the module and, when it has no errors, the function constructors that it instantiates.
    // It only reads its arguments, so several modules can be validated at the same time.
    export std::pmr::vector<iris::compiler::Diagnostic> validate_module_and_instances(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_imports(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_type_references(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_type_reference(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_simd_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_custom_type_reference(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_integer_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_declarations(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_alias_type_declaration(
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_enum_declaration(
        iris::Module const& core_module,
        iris::Enum_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_global_variable_declaration(
        iris::Module const& core_module,
        iris::Global_variable_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_struct_declaration(
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_tagged_union_declaration(
        iris::Module const& core_module,
        iris::Tagged_union_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_union_declaration(
        iris::Module const& core_module,
        iris::Union_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_function(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        iris::Function_definition const* const definition,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator,
        bool const is_function_constructor_instance = false
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_function_contracts(
        iris::Module const& core_module,
        Function_declaration const& function_declaration,
        iris::compiler::Scope const& scope,
        std::span<iris::Function_condition const> const function_conditions,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_statements(
        iris::Module const& core_module,
        Function_declaration const* const function_declaration,
        Scope const& scope,
        std::span<iris::Statement const> const statements,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // The type an expression is expected to produce from where it sits in the statement:
    // the declared type of the variable it initializes, the enclosing function's output type
    // when it is returned, or the callee's parameter type when it is an argument.
    export std::optional<iris::Type_reference> get_expected_expression_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Declaration_database const& declaration_database,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        std::size_t const expression_index
    );

    // Like visit_statements_using_scope, but it also walks the body of every lambda literal it meets,
    // with the lambda's parameters added to the scope (typed from the lambda's resolved signature).
    // Lambdas whose signature cannot be resolved are not entered.
    export void visit_statements_using_scope_including_lambda_bodies(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        std::span<iris::Statement const> const statements,
        Declaration_database const& declaration_database,
        std::function<void(iris::Statement const&, Scope const&)> const& callback
    );

    export std::pmr::vector<iris::compiler::Diagnostic> validate_statement(
        iris::Module const& core_module,
        Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const& expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export struct Validate_expression_parameters
    {
        iris::Module const& core_module;
        iris::Function_declaration const* function_declaration;
        Scope const& scope;
        iris::Statement const& statement;
        std::optional<iris::Type_reference> const& expected_statement_type;
        std::span<std::optional<Type_info> const> expression_types;
        std::size_t expression_index;
        Declaration_database const& declaration_database;
        std::pmr::polymorphic_allocator<> const& temporaries_allocator;
    };

    export std::pmr::vector<iris::compiler::Diagnostic> validate_expression(
        Validate_expression_parameters const& parameters
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_access_expression(
        Validate_expression_parameters const& parameters,
        iris::Access_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_assert_expression(
        Validate_expression_parameters const& parameters,
        iris::Assert_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_binary_operation(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const left_hand_side_index,
        iris::Expression_index const right_hand_side_index,
        iris::Binary_operation const operation,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_assignment_expression(
        Validate_expression_parameters const& parameters,
        iris::Assignment_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_binary_expression(
        Validate_expression_parameters const& parameters,
        iris::Binary_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_block_expression(
        Validate_expression_parameters const& parameters,
        iris::Block_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_break_expression(
        Validate_expression_parameters const& parameters,
        iris::Break_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_call_expression(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_cast_expression(
        Validate_expression_parameters const& parameters,
        iris::Cast_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_constant_expression(
        Validate_expression_parameters const& parameters,
        iris::Constant_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_continue_expression(
        Validate_expression_parameters const& parameters,
        iris::Continue_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_for_each_expression(
        Validate_expression_parameters const& parameters,
        iris::For_each_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_range_expression(
        Validate_expression_parameters const& parameters,
        iris::Range_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_for_loop_expression(
        Validate_expression_parameters const& parameters,
        iris::For_loop_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_expression(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_if_expression(
        Validate_expression_parameters const& parameters,
        iris::If_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_instantiate_expression(
        Validate_expression_parameters const& parameters,
        iris::Instantiate_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_reflection_expression(
        Validate_expression_parameters const& parameters,
        iris::Reflection_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_return_expression(
        Validate_expression_parameters const& parameters,
        iris::Return_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_switch_expression(
        Validate_expression_parameters const& parameters,
        iris::Switch_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_ternary_condition_expression(
        Validate_expression_parameters const& parameters,
        iris::Ternary_condition_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_unary_expression(
        Validate_expression_parameters const& parameters,
        iris::Unary_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_declaration_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_declaration_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_declaration_with_type_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_declaration_with_type_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_while_loop_expression(
        Validate_expression_parameters const& parameters,
        iris::While_loop_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<std::optional<Type_info>> calculate_expression_type_infos_of_statement(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<std::optional<iris::Type_reference>> calculate_expression_types_of_statement(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::optional<iris::Type_reference> get_expression_type_from_type_info(
        std::span<std::optional<Type_info> const> const type_infos,
        std::uint64_t const expression_index
    );

    std::optional<iris::Type_reference> get_expression_type_from_type_info(
        std::span<std::optional<Type_info> const> const type_infos,
        iris::Expression_index const expression_index
    );

    std::optional<iris::Type_reference> get_expression_type_from_type_info_from_call_arguments(
        std::span<std::optional<Type_info> const> const type_infos,
        std::uint64_t const expression_index,
        bool const is_implicit_first_argument
    );

    bool is_computable_at_compile_time(
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expression_type,
        Validate_expression_parameters const& parameters
    );

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    );

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        iris::Expression_index const& expression_index,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    );

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expression_type,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    );

    Global_variable_declaration const* get_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    );

    bool is_constant_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    );

    bool is_mutable_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    );

    bool is_macro_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    );

    std::optional<iris::Source_range> get_statement_source_range(
        iris::Statement const& statement
    );

    std::optional<iris::Source_range> create_source_range_from_source_location(
        std::optional<iris::Source_location> const& source_location,
        std::uint32_t const count
    );

    std::optional<iris::Source_range> create_source_range_from_source_location(
        std::optional<iris::Source_range_location> const& source_location,
        std::uint32_t const count
    );

    std::optional<iris::Source_range> create_source_range_from_source_position(
        std::optional<iris::Source_position> const& source_position,
        std::uint32_t const count
    );

    export struct Implicit_argument
    {
        Expression_index expression;
        bool take_address_of;
    };

    // The names of the variables in `scope` that the lambda reads.
    export std::pmr::vector<std::pmr::string> get_lambda_captures(
        iris::Lambda_expression const& lambda_expression,
        Scope const& scope
    );

    export std::optional<Implicit_argument> get_implicit_first_call_argument(
        iris::Statement const& statement,
        iris::Call_expression const& expression,
        Scope const& scope,
        Declaration_database const& declaration_database
    );

    std::pmr::vector<Expression_index> get_call_aguments(
        iris::Call_expression const& expression,
        std::optional<Implicit_argument> const& implicit_first_argument,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );
}
