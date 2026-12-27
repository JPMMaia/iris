module;

#include <cassert>

module iris.compiler.lifetime_analysis;

import std;

import iris.compiler.analysis;
import iris.compiler.diagnostic;
import iris.compiler.validation;
import iris.core;
import iris.core.declarations;
import iris.core.lifetimes;
import iris.core.types;

namespace iris::compiler
{
    namespace
    {
        std::optional<iris::Source_range> get_source_range(iris::Function_declaration const& declaration)
        {
            if (!declaration.source_location.has_value())
                return std::nullopt;

            return declaration.source_location->range;
        }

        // A set of origins, identified by its index in Lifetime_checker::m_nodes.
        using Node = std::uint32_t;

        // The set that never holds anything: the value has no pointer.
        constexpr Node g_empty_node = 0;
        // The set that only holds Origin_kind::Other.
        constexpr Node g_other_node = 1;

        enum class Origin_kind : std::uint32_t
        {
            // The storage of a variable of this function.
            Local,
            // What a parameter, or a variable that a lambda captured, points into.
            Parameter,
            // What the pointers stored there point into: '*p' in a clause. May outlive Parameter.
            Parameter_contents,
            // Memory that a call returned, whose variable keeps track of what is stored in it. The memory
            // itself is never reported.
            Memory,
            // Globals, string literals and the results of C functions: never reported.
            Other
        };

        struct Origin
        {
            Origin_kind kind = Origin_kind::Other;
            // Index in Lifetime_checker::m_variables.
            std::uint32_t variable = 0;
            // Set on a Parameter or Parameter_contents when a call returned memory that belongs to it, as an
            // allocator does. Storing in that memory changes nothing that the parameter's owner can see.
            bool is_allocated = false;

            friend auto operator<=>(Origin const&, Origin const&) = default;
        };

        struct Variable_information
        {
            std::string name;
            // Part of messages: "local variable 'x'".
            std::string description;
            // How many blocks enclose the declaration.
            std::uint32_t depth = 0;
            // {Local(this)}, or {Parameter(this)} for a variable that a lambda captured.
            Node address = g_empty_node;
            // What the pointers stored in the variable point to. Empty when its type holds none.
            Node contents = g_empty_node;
            // The inputs that a mutable pipeline element writes to.
            std::vector<Node> written_through;
        };

        enum class Constraint_kind
        {
            // destination contains source.
            Copy,
            // destination contains what is stored where source points.
            Load,
            // Like Load, for memory that a call returned and that belongs to what is stored there.
            Load_allocated,
            // What is stored where destination points contains source.
            Store
        };

        struct Constraint
        {
            Constraint_kind kind;
            Node destination;
            Node source;
        };

        enum class Sink_kind
        {
            Return,
            Store_in_variable,
            Store_in_global,
            Store_through_pointer
        };

        // A place where a pointer may start to outlive what it points to.
        struct Sink
        {
            Sink_kind kind = Sink_kind::Return;
            Node value = g_empty_node;
            // Store_in_variable: index in Lifetime_checker::m_variables.
            std::uint32_t variable = 0;
            // Store_through_pointer: where the store writes.
            Node pointer = g_empty_node;
            std::optional<iris::Source_range> source_range;
        };

        struct Pipeline_variables
        {
            std::vector<std::uint32_t> parameters;
            // Every parameter and binding.
            std::vector<std::uint32_t> all;
            // What the elements that come out of the pipeline point to.
            Node output = g_empty_node;
        };

        // Memoizes what was computed for each expression of a statement.
        struct Statement_context
        {
            explicit Statement_context(iris::Statement const& statement)
                : statement{statement},
                values(statement.expressions.size()),
                addresses(statement.expressions.size()),
                types(statement.expressions.size())
            {
            }

            iris::Expression const& get_expression(std::size_t const index) const
            {
                return statement.expressions[index];
            }

            iris::Statement const& statement;
            std::vector<std::optional<Node>> values;
            std::vector<std::optional<Node>> addresses;
            std::vector<std::optional<std::optional<iris::Type_reference>>> types;
        };

        // An argument of a call, including the receiver of a method call.
        struct Argument
        {
            std::size_t index = 0;
            bool take_address_of = false;
        };

        // Finds where every pointer in a function body may point, then reports the ones that outlive it.
        //
        // The body is walked once. Each variable and expression that holds a pointer gets a set of
        // origins, and the walk records how the sets relate. solve() then grows the sets until nothing
        // changes, so the order of the statements does not matter (which is what a loop needs).
        class Lifetime_checker
        {
        public:
            Lifetime_checker(
                iris::Module const& core_module,
                Declaration_database const& declaration_database,
                Pointer_type_cache& pointer_types,
                std::pmr::vector<Diagnostic>& diagnostics,
                std::pmr::polymorphic_allocator<> const& temporaries_allocator
            ) :
                m_core_module{core_module},
                m_declaration_database{declaration_database},
                m_pointer_types{pointer_types},
                m_diagnostics{diagnostics},
                m_temporaries_allocator{temporaries_allocator}
            {
                m_nodes.resize(2);
                m_nodes[g_other_node].push_back(Origin{});
            }

            void check_function(
                iris::Function_declaration const& declaration,
                iris::Function_definition const& definition
            )
            {
                m_function_declaration = &declaration;

                if (!declaration.type.output_parameter_types.empty() && m_pointer_types.holds_pointer(declaration.type.output_parameter_types[0]))
                {
                    m_return_type = declaration.type.output_parameter_types[0];
                    // Null when the clause is missing, which is reported on the declaration.
                    m_return_dependency = find_result_dependency(declaration);
                }

                Scope scope{ .variables{m_temporaries_allocator} };
                add_parameters_to_scope(scope, declaration.input_parameter_names, declaration.type.input_parameter_types, declaration.input_parameter_source_positions);
                add_parameter_variables(scope);
                add_module_pipelines_to_scope(scope, m_core_module);

                walk_statements(definition.statements, scope);
                solve();
                report();
            }

        private:
            // The body of a lambda runs later, so it is checked as a function of its own. What it
            // captured was copied to an environment that lives outside of it, like a parameter does.
            void check_lambda_body(
                iris::Lambda_expression const& expression,
                iris::Lambda_type const& type,
                Scope const& enclosing_scope
            )
            {
                if (expression.body.expressions.empty())
                    return;

                Scope scope = enclosing_scope;

                for (Variable const& variable : scope.variables)
                {
                    std::uint32_t const index = add_variable(variable.name, std::format("captured variable '{}'", std::string_view{variable.name}), false);
                    m_variables[index].address = create_node(Origin{ Origin_kind::Parameter, index });
                    m_variables[index].contents = m_variables[index].address;
                    m_scope_variables.push_back(index);
                }

                add_parameters_to_scope(scope, expression.parameter_names, type.input_parameter_types, std::nullopt);
                add_parameter_variables(scope);

                if (!type.output_parameter_types.empty() && m_pointer_types.holds_pointer(type.output_parameter_types[0]))
                    m_return_type = type.output_parameter_types[0];

                iris::Statement const& body = expression.body;
                if (std::holds_alternative<iris::Block_expression>(body.expressions[0].data))
                {
                    walk_statements({ &body, 1 }, scope);
                }
                else
                {
                    Statement_context context{body};
                    process_effects(context, scope);
                    if (m_return_type.has_value())
                        add_return_sink(context, scope, 0, body.expressions[0].source_range);
                }

                solve();
                report();
            }

            // ---- Nodes and constraints ----

            Node create_node()
            {
                m_nodes.emplace_back();
                return static_cast<Node>(m_nodes.size() - 1);
            }

            Node create_node(Origin const origin)
            {
                Node const node = create_node();
                m_nodes[node].push_back(origin);
                return node;
            }

            void add_copy(Node const destination, Node const source)
            {
                if (destination != g_empty_node && source != g_empty_node && source != destination)
                    m_constraints.push_back({ Constraint_kind::Copy, destination, source });
            }

            Node load(Node const pointer, Constraint_kind const kind = Constraint_kind::Load)
            {
                if (pointer == g_empty_node || pointer == g_other_node)
                    return pointer;

                Node const node = create_node();
                m_constraints.push_back({ kind, node, pointer });
                return node;
            }

            // Memory that a call returned. What the body stores in it is found again when it is returned.
            Node add_returned_memory(Node const value)
            {
                std::uint32_t const memory = add_temporary("the result of a call");
                return combine(value, create_node(Origin{ Origin_kind::Memory, memory }));
            }

            Node combine(Node const first, Node const second)
            {
                if (first == g_empty_node || first == second)
                    return second;
                if (second == g_empty_node)
                    return first;

                Node const node = create_node();
                add_copy(node, first);
                add_copy(node, second);
                return node;
            }

            // A result that depends on no argument points to memory that the function does not know. One that
            // does depend on an argument points only where the argument leads.
            static Node value_or_other(Node const value)
            {
                return value != g_empty_node ? value : g_other_node;
            }

            // Both insert functions return whether the set grew.
            static bool insert(std::vector<Origin>& origins, Origin const origin)
            {
                auto const location = std::lower_bound(origins.begin(), origins.end(), origin);
                if (location != origins.end() && *location == origin)
                    return false;

                origins.insert(location, origin);
                return true;
            }

            bool insert_all(Node const destination, Node const source, bool const is_allocated = false)
            {
                // A variable whose type holds no pointer has the empty set as its contents.
                if (destination == source || destination == g_empty_node || destination == g_other_node)
                    return false;

                bool changed = false;
                for (Origin origin : m_nodes[source])
                {
                    if (is_allocated && (origin.kind == Origin_kind::Parameter || origin.kind == Origin_kind::Parameter_contents))
                        origin.is_allocated = true;
                    changed |= insert(m_nodes[destination], origin);
                }
                return changed;
            }

            void solve()
            {
                bool changed = !m_sinks.empty();
                while (changed)
                {
                    changed = false;

                    for (Constraint const& constraint : m_constraints)
                    {
                        if (constraint.kind == Constraint_kind::Copy)
                        {
                            changed |= insert_all(constraint.destination, constraint.source);
                            continue;
                        }

                        // The contents of a variable may be the very set that is read here, so read it by index.
                        Node const pointer = constraint.kind == Constraint_kind::Store ? constraint.destination : constraint.source;
                        bool const is_allocated = constraint.kind == Constraint_kind::Load_allocated;
                        for (std::size_t index = 0; index < m_nodes[pointer].size(); ++index)
                        {
                            Origin const origin = m_nodes[pointer][index];
                            bool const has_contents = origin.kind == Origin_kind::Local || origin.kind == Origin_kind::Memory;

                            if (constraint.kind == Constraint_kind::Store)
                            {
                                if (has_contents)
                                    changed |= insert_all(m_variables[origin.variable].contents, constraint.source);
                            }
                            else if (has_contents)
                            {
                                changed |= insert_all(constraint.destination, m_variables[origin.variable].contents, is_allocated);
                            }
                            else
                            {
                                Origin contents = origin;
                                if (origin.kind == Origin_kind::Parameter)
                                    contents.kind = Origin_kind::Parameter_contents;
                                if (contents.kind == Origin_kind::Parameter_contents)
                                    contents.is_allocated = origin.is_allocated || is_allocated;
                                changed |= insert(m_nodes[constraint.destination], contents);
                            }
                        }
                    }
                }
            }

            // ---- Variables ----

            std::uint32_t add_variable(std::string_view const name, std::string description, bool const holds_pointer)
            {
                std::uint32_t const index = static_cast<std::uint32_t>(m_variables.size());
                Node const address = create_node(Origin{ Origin_kind::Local, index });
                Node const contents = holds_pointer ? create_node() : g_empty_node;
                m_variables.push_back({ .name = std::string{name}, .description = std::move(description), .depth = m_depth, .address = address, .contents = contents });
                return index;
            }

            // Storage without a name, such as the environment of a lambda.
            std::uint32_t add_temporary(std::string description)
            {
                return add_variable("", std::move(description), true);
            }

            Node store_in_temporary(Node const value, std::string description)
            {
                std::uint32_t const temporary = add_temporary(std::move(description));
                add_copy(m_variables[temporary].contents, value);
                return m_variables[temporary].address;
            }

            // Gives an index to the parameters that were just added to the scope.
            void add_parameter_variables(Scope const& scope)
            {
                for (std::size_t index = m_scope_variables.size(); index < scope.variables.size(); ++index)
                {
                    Variable const& scope_variable = scope.variables[index];
                    std::uint32_t const variable = add_variable(
                        scope_variable.name,
                        std::format("parameter '{}'", std::string_view{scope_variable.name}),
                        m_pointer_types.holds_pointer(scope_variable.type)
                    );
                    if (m_variables[variable].contents != g_empty_node)
                        insert(m_nodes[m_variables[variable].contents], Origin{ Origin_kind::Parameter, variable });
                    m_scope_variables.push_back(variable);
                }
            }

            // Gives an index to the variables that were just added to the scope.
            void add_local_variables(Scope const& scope)
            {
                for (std::size_t index = m_scope_variables.size(); index < scope.variables.size(); ++index)
                {
                    Variable const& variable = scope.variables[index];
                    m_scope_variables.push_back(
                        add_variable(
                            variable.name,
                            std::format("local variable '{}'", std::string_view{variable.name}),
                            m_pointer_types.holds_pointer(variable.type)
                        )
                    );
                }
            }

            void leave_scope(Scope& scope, std::size_t const variable_count, std::size_t const pipeline_count)
            {
                scope.variables.erase(scope.variables.begin() + variable_count, scope.variables.end());
                scope.pipelines.erase(scope.pipelines.begin() + pipeline_count, scope.pipelines.end());
                m_scope_variables.resize(variable_count);
            }

            std::optional<std::uint32_t> find_variable(Scope const& scope, std::string_view const name) const
            {
                Variable const* const variable = find_variable_from_scope(scope, name);
                if (variable == nullptr)
                    return std::nullopt;

                std::size_t const index = static_cast<std::size_t>(variable - scope.variables.data());
                assert(index < m_scope_variables.size());
                return m_scope_variables[index];
            }

            // ---- Types ----

            std::optional<iris::Type_reference> const& get_type(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                std::optional<std::optional<iris::Type_reference>>& type = context.types[index];
                if (!type.has_value())
                {
                    type.emplace(
                        get_expression_type(
                            m_core_module.name,
                            m_function_declaration,
                            scope,
                            context.statement,
                            context.get_expression(index),
                            std::nullopt,
                            m_declaration_database
                        )
                    );
                }
                return type.value();
            }

            bool holds_pointer(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                std::optional<iris::Type_reference> const& type = get_type(context, scope, index);
                // An unknown type is not a reason to miss an error.
                return !type.has_value() || m_pointer_types.holds_pointer(type.value());
            }

            std::optional<iris::Type_reference> get_underlying(std::optional<iris::Type_reference> const& type) const
            {
                return type.has_value() ? get_underlying_type(m_declaration_database, type.value()) : std::nullopt;
            }

            // Whether the elements are stored in the value itself.
            bool is_array(std::optional<iris::Type_reference> const& type) const
            {
                std::optional<iris::Type_reference> const underlying_type = get_underlying(type);
                return underlying_type.has_value() &&
                    (is_constant_array_type_reference(underlying_type.value()) || is_fixed_capacity_array_type_reference(underlying_type.value()) || is_soa_array_type_reference(underlying_type.value()));
            }

            // Whether the elements are stored where the value points.
            bool is_view(std::optional<iris::Type_reference> const& type) const
            {
                std::optional<iris::Type_reference> const underlying_type = get_underlying(type);
                if (!underlying_type.has_value())
                    return false;

                if (is_optional_type_reference(underlying_type.value()))
                    return is_view(get_optional_value_type(underlying_type.value()));

                return std::holds_alternative<iris::Array_slice_type>(underlying_type->data) ||
                    std::holds_alternative<iris::Soa_array_view_type>(underlying_type->data) ||
                    is_string_view_type_reference(underlying_type.value()) ||
                    is_c_string_type_reference(underlying_type.value());
            }

            std::optional<iris::Type_reference> get_member_type(std::optional<iris::Type_reference> const& type, std::string_view const member_name) const
            {
                std::optional<iris::Type_reference> underlying_type = get_underlying(type);
                if (underlying_type.has_value() && is_optional_type_reference(underlying_type.value()))
                    underlying_type = get_underlying(get_optional_value_type(underlying_type.value()));
                if (!underlying_type.has_value())
                    return std::nullopt;

                auto const find_member = [&](auto const& declaration) -> std::optional<iris::Type_reference>
                {
                    auto const location = std::find(declaration.member_names.begin(), declaration.member_names.end(), member_name);
                    if (location == declaration.member_names.end())
                        return std::nullopt;

                    return declaration.member_types[static_cast<std::size_t>(std::distance(declaration.member_names.begin(), location))];
                };

                if (std::holds_alternative<iris::Type_instance>(underlying_type->data))
                {
                    Declaration_instance_storage const storage = instantiate_type_instance(m_declaration_database, std::get<iris::Type_instance>(underlying_type->data));
                    if (std::holds_alternative<iris::Struct_declaration>(storage.data))
                        return find_member(std::get<iris::Struct_declaration>(storage.data));
                    if (std::holds_alternative<iris::Union_declaration>(storage.data))
                        return find_member(std::get<iris::Union_declaration>(storage.data));
                    return std::nullopt;
                }

                std::optional<Declaration> const declaration = find_underlying_declaration(m_declaration_database, underlying_type.value());
                if (!declaration.has_value())
                    return std::nullopt;
                if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
                    return find_member(*std::get<iris::Struct_declaration const*>(declaration->data));
                if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
                    return find_member(*std::get<iris::Union_declaration const*>(declaration->data));
                return std::nullopt;
            }

            // ---- Values: where the pointers in an expression may point ----

            Node get_value(Statement_context& context, Scope& scope, std::size_t const index)
            {
                if (index >= context.values.size())
                    return g_empty_node;

                if (!context.values[index].has_value())
                    context.values[index] = compute_value(context, scope, index);

                return context.values[index].value();
            }

            static bool may_be_array(iris::Expression const& expression)
            {
                return std::holds_alternative<iris::Variable_expression>(expression.data) ||
                    std::holds_alternative<iris::Access_expression>(expression.data) ||
                    std::holds_alternative<iris::Access_array_expression>(expression.data) ||
                    std::holds_alternative<iris::Dereference_and_access_expression>(expression.data) ||
                    std::holds_alternative<iris::Unary_expression>(expression.data) ||
                    std::holds_alternative<iris::Call_expression>(expression.data);
            }

            // Like get_value, for a value that is assigned to something of type `destination_type`.
            // Assigning an array to a slice takes the address of the array.
            Node get_converted_value(
                Statement_context& context,
                Scope& scope,
                std::size_t const index,
                std::optional<iris::Type_reference> const& destination_type
            )
            {
                if (index >= context.values.size())
                    return g_empty_node;

                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return get_converted_value(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index, destination_type);

                if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
                {
                    iris::Ternary_condition_expression const& ternary = std::get<iris::Ternary_condition_expression>(expression.data);
                    Node const then_value = get_statement_value(ternary.then_statement, scope, destination_type);
                    Node const else_value = get_statement_value(ternary.else_statement, scope, destination_type);
                    return combine(then_value, else_value);
                }

                if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
                {
                    std::optional<iris::Type_reference> const element_type = get_array_literal_element_type(m_declaration_database, destination_type);

                    Node value = g_empty_node;
                    for (iris::Statement const& element : std::get<iris::Constant_array_expression>(expression.data).array_data)
                        value = combine(value, get_statement_value(element, scope, element_type));

                    return is_view(destination_type) ? store_in_temporary(value, "a temporary array") : value;
                }

                if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
                    return get_instantiate_value(context, scope, index, destination_type);

                if (is_view(destination_type) && may_be_array(expression) && is_array(get_type(context, scope, index)))
                    return get_address(context, scope, index);

                return get_value(context, scope, index);
            }

            // The value of a statement that is an operand: an arm of a ternary or an array element.
            Node get_statement_value(
                iris::Statement const& statement,
                Scope& scope,
                std::optional<iris::Type_reference> const& destination_type
            )
            {
                if (statement.expressions.empty())
                    return g_empty_node;

                Statement_context context{statement};
                process_effects(context, scope);
                return get_converted_value(context, scope, 0, destination_type);
            }

            // Members without a value have a default, which cannot point to a local variable.
            Node get_instantiate_value(
                Statement_context& context,
                Scope& scope,
                std::size_t const index,
                std::optional<iris::Type_reference> const& destination_type
            )
            {
                iris::Instantiate_expression const& expression = std::get<iris::Instantiate_expression>(context.get_expression(index).data);
                if (expression.members.empty())
                    return g_empty_node;

                std::optional<iris::Type_reference> const type =
                    destination_type.has_value() ?
                    destination_type :
                    get_type_to_instantiate(m_core_module.name, m_function_declaration, scope, context.statement, context.get_expression(index), std::nullopt, m_declaration_database);

                Node value = g_empty_node;
                for (iris::Instantiate_member_value_pair const& member : expression.members)
                {
                    std::optional<iris::Type_reference> const member_type = get_member_type(type, member.member_name);
                    if (member_type.has_value() && !m_pointer_types.holds_pointer(member_type.value()))
                        continue;

                    value = combine(value, get_converted_value(context, scope, member.value.expression_index, member_type));
                }
                return value;
            }

            Node compute_value(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = find_variable(scope, std::get<iris::Variable_expression>(expression.data).name);
                    return variable.has_value() ? m_variables[variable.value()].contents : g_other_node;
                }

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return get_value(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Compile_time_expression>(expression.data))
                    return get_value(context, scope, std::get<iris::Compile_time_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Constant_expression>(expression.data) || std::holds_alternative<iris::Reflection_expression>(expression.data))
                    return g_other_node;

                if (std::holds_alternative<iris::Constant_array_expression>(expression.data) ||
                    std::holds_alternative<iris::Instantiate_expression>(expression.data) ||
                    std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
                {
                    return get_converted_value(context, scope, index, std::nullopt);
                }

                if (std::holds_alternative<iris::Lambda_expression>(expression.data))
                    return get_lambda_value(context, scope, index);

                if (std::holds_alternative<iris::Call_expression>(expression.data))
                    return get_call_value(context, scope, index);

                if (std::holds_alternative<iris::Unary_expression>(expression.data))
                {
                    iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);

                    if (unary_expression.operation == iris::Unary_operation::Address_of)
                        return get_address(context, scope, unary_expression.expression.expression_index);

                    if (unary_expression.operation == iris::Unary_operation::Indirection && holds_pointer(context, scope, index))
                        return load(get_value(context, scope, unary_expression.expression.expression_index));

                    return g_empty_node;
                }

                if (std::holds_alternative<iris::Cast_expression>(expression.data))
                {
                    iris::Cast_expression const& cast_expression = std::get<iris::Cast_expression>(expression.data);
                    if (!m_pointer_types.holds_pointer(cast_expression.destination_type))
                        return g_empty_node;

                    return combine(g_other_node, get_converted_value(context, scope, cast_expression.source.expression_index, cast_expression.destination_type));
                }

                if (std::holds_alternative<iris::Access_expression>(expression.data))
                {
                    std::size_t const base = std::get<iris::Access_expression>(expression.data).expression.expression_index;
                    if (is_module_alias(context, scope, base))
                        return g_other_node;

                    if (!holds_pointer(context, scope, index))
                        return g_empty_node;

                    Node const value = get_value(context, scope, base);

                    // The members of a structure of arrays are arrays, and reading one gives a view of it.
                    std::optional<iris::Type_reference> const base_type = get_underlying(get_type(context, scope, base));
                    if (base_type.has_value() && is_soa_array_type_reference(base_type.value()))
                        return combine(value, get_address(context, scope, base));
                    if (base_type.has_value() && is_soa_array_view_type_reference(base_type.value()))
                        return combine(value, load(value));

                    return value;
                }

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    if (!holds_pointer(context, scope, index))
                        return g_empty_node;

                    std::size_t const base = std::get<iris::Access_array_expression>(expression.data).expression.expression_index;
                    Node const value = get_value(context, scope, base);
                    return is_array(get_type(context, scope, base)) ? value : load(value);
                }

                if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                {
                    if (!holds_pointer(context, scope, index))
                        return g_empty_node;

                    return load(get_value(context, scope, std::get<iris::Dereference_and_access_expression>(expression.data).expression.expression_index));
                }

                if (std::holds_alternative<iris::Binary_expression>(expression.data))
                {
                    if (!holds_pointer(context, scope, index))
                        return g_empty_node;

                    iris::Binary_expression const& binary_expression = std::get<iris::Binary_expression>(expression.data);
                    Node const left = get_value(context, scope, binary_expression.left_hand_side.expression_index);
                    Node const right = get_value(context, scope, binary_expression.right_hand_side.expression_index);
                    return combine(left, right);
                }

                return g_empty_node;
            }

            // ---- Addresses: what `&expression` points to ----

            Node get_address(Statement_context& context, Scope& scope, std::size_t const index)
            {
                if (index >= context.addresses.size())
                    return g_empty_node;

                if (!context.addresses[index].has_value())
                    context.addresses[index] = compute_address(context, scope, index);

                return context.addresses[index].value();
            }

            Node compute_address(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = find_variable(scope, std::get<iris::Variable_expression>(expression.data).name);
                    return variable.has_value() ? m_variables[variable.value()].address : g_other_node;
                }

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return get_address(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_expression>(expression.data))
                    return get_address(context, scope, std::get<iris::Access_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    std::size_t const base = std::get<iris::Access_array_expression>(expression.data).expression.expression_index;
                    return is_array(get_type(context, scope, base)) ? get_address(context, scope, base) : get_value(context, scope, base);
                }

                if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                    return get_value(context, scope, std::get<iris::Dereference_and_access_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Unary_expression>(expression.data))
                {
                    iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
                    if (unary_expression.operation == iris::Unary_operation::Indirection)
                        return get_value(context, scope, unary_expression.expression.expression_index);
                }

                if (std::holds_alternative<iris::Constant_expression>(expression.data))
                    return g_other_node;

                return store_in_temporary(get_value(context, scope, index), "a temporary value");
            }

            // Whether `alias` in `alias.name` is an imported module or an enum, rather than a value.
            static bool is_module_alias(Statement_context const& context, Scope const& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);
                return std::holds_alternative<iris::Variable_expression>(expression.data) &&
                    find_variable_from_scope(scope, std::get<iris::Variable_expression>(expression.data).name) == nullptr;
            }

            // ---- Lambdas ----

            Node get_lambda_value(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Lambda_expression const& expression = std::get<iris::Lambda_expression>(context.get_expression(index).data);

                std::optional<iris::Type_reference> const expected_type = get_expected_expression_type(
                    m_core_module.name,
                    m_function_declaration,
                    scope,
                    m_declaration_database,
                    context.statement,
                    std::nullopt,
                    index
                );
                std::optional<Type_info> const type = get_expression_type_info(
                    m_core_module.name,
                    m_function_declaration,
                    scope,
                    context.statement,
                    context.get_expression(index),
                    expected_type,
                    m_declaration_database
                );
                std::optional<iris::Lambda_type> const lambda_type = type.has_value() ? resolve_lambda_type(m_declaration_database, type->type) : std::nullopt;

                if (lambda_type.has_value() && lambda_type->input_parameter_types.size() == expression.parameter_names.size())
                {
                    Lifetime_checker body_checker{ m_core_module, m_declaration_database, m_pointer_types, m_diagnostics, m_temporaries_allocator };
                    body_checker.check_lambda_body(expression, lambda_type.value(), scope);
                }

                std::pmr::vector<std::pmr::string> const captures = get_lambda_captures(expression, scope);
                if (captures.empty())
                    return g_other_node;

                std::uint32_t const environment = add_temporary(std::format("'{}', which a lambda captured", std::string_view{captures[0]}));
                for (std::pmr::string const& capture : captures)
                {
                    std::optional<std::uint32_t> const variable = find_variable(scope, capture);
                    if (variable.has_value())
                        add_copy(m_variables[environment].contents, m_variables[variable.value()].contents);
                }
                m_lambda_environments.emplace(&expression, environment);

                return combine(m_variables[environment].address, m_variables[environment].contents);
            }

            // ---- Calls ----

            // The name of the builtin function that is called, or nothing.
            std::optional<std::string> find_builtin_name(Statement_context& context, Scope const& scope, std::size_t const callee_index)
            {
                iris::Expression const& callee = context.get_expression(callee_index);

                std::size_t name_index = callee_index;
                if (std::holds_alternative<iris::Instance_call_expression>(callee.data))
                    name_index = std::get<iris::Instance_call_expression>(callee.data).left_hand_side.expression_index;

                iris::Expression const& name_expression = context.get_expression(name_index);
                if (std::holds_alternative<iris::Variable_expression>(name_expression.data))
                {
                    std::pmr::string const& name = std::get<iris::Variable_expression>(name_expression.data).name;
                    if (find_variable_from_scope(scope, name) != nullptr || find_declaration(m_declaration_database, m_core_module.name, name).has_value())
                        return std::nullopt;

                    return std::string{name};
                }

                // The methods of arrays and slices.
                if (std::holds_alternative<iris::Access_expression>(callee.data) || std::holds_alternative<iris::Dereference_and_access_expression>(callee.data))
                {
                    std::optional<iris::Type_reference> const& type = get_type(context, scope, callee_index);
                    if (type.has_value() && std::holds_alternative<iris::Builtin_type_reference>(type->data))
                        return std::string{std::get<iris::Builtin_type_reference>(type->data).value};
                }

                return std::nullopt;
            }

            // What `receiver.name(...)` or `receiver->name(...)` calls, when `name` is not a member.
            std::optional<Declaration> find_method(Statement_context& context, Scope const& scope, std::size_t const receiver_index, bool const is_through_pointer, std::string_view const name)
            {
                std::optional<iris::Type_reference> receiver_type = get_type(context, scope, receiver_index);
                if (receiver_type.has_value() && is_through_pointer)
                    receiver_type = remove_pointer(receiver_type.value());
                if (!receiver_type.has_value() || get_member_type(receiver_type, name).has_value())
                    return std::nullopt;

                std::optional<Declaration> const receiver = find_underlying_declaration(m_declaration_database, receiver_type.value());
                std::optional<std::pmr::string> module_name = receiver.has_value() ? find_implicit_function_module(m_declaration_database, receiver.value(), name) : std::nullopt;
                if (!module_name.has_value())
                {
                    // The functions of a generic type are function constructors of its module.
                    std::optional<std::string_view> const type_module_name = iris::get_type_module_name(receiver_type.value());
                    if (!type_module_name.has_value())
                        return std::nullopt;
                    module_name = std::pmr::string{type_module_name.value()};
                }

                return find_underlying_declaration(m_declaration_database, module_name.value(), name);
            }

            // Null when the callee is a function pointer or a lambda.
            iris::Function_declaration const* find_callee_declaration(
                Statement_context& context,
                Scope const& scope,
                iris::Call_expression const& call_expression,
                std::size_t const argument_count
            )
            {
                std::size_t callee_index = call_expression.expression.expression_index;
                if (std::holds_alternative<iris::Instance_call_expression>(context.get_expression(callee_index).data))
                    callee_index = std::get<iris::Instance_call_expression>(context.get_expression(callee_index).data).left_hand_side.expression_index;

                iris::Expression const& callee = context.get_expression(callee_index);
                std::optional<Declaration> declaration = std::nullopt;

                if (std::holds_alternative<iris::Variable_expression>(callee.data))
                {
                    std::pmr::string const& name = std::get<iris::Variable_expression>(callee.data).name;
                    if (find_variable_from_scope(scope, name) != nullptr)
                        return nullptr;

                    declaration = find_underlying_declaration(m_declaration_database, m_core_module.name, name);
                }
                else if (std::holds_alternative<iris::Access_expression>(callee.data))
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callee.data);
                    std::size_t const base = access_expression.expression.expression_index;

                    if (is_module_alias(context, scope, base))
                    {
                        declaration = find_underlying_declaration_using_import_alias(
                            m_declaration_database,
                            m_core_module.name,
                            std::get<iris::Variable_expression>(context.get_expression(base).data).name,
                            access_expression.member_name
                        );
                    }
                    else
                    {
                        declaration = find_method(context, scope, base, false, access_expression.member_name);
                    }
                }
                else if (std::holds_alternative<iris::Dereference_and_access_expression>(callee.data))
                {
                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(callee.data);
                    declaration = find_method(context, scope, access_expression.expression.expression_index, true, access_expression.member_name);
                }

                if (!declaration.has_value())
                    return nullptr;

                if (std::holds_alternative<iris::Function_declaration const*>(declaration->data))
                    return std::get<iris::Function_declaration const*>(declaration->data);

                if (!std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                    return nullptr;

                // Every instance has the clauses of the function that its constructor returns.
                iris::Function_declaration const* output = nullptr;
                auto const find_function = [&](iris::Expression const& expression, iris::Statement const&) -> bool
                {
                    if (!std::holds_alternative<iris::Function_expression>(expression.data))
                        return false;

                    iris::Function_declaration const& candidate = std::get<iris::Function_expression>(expression.data).declaration;
                    if (candidate.input_parameter_names.size() != argument_count)
                        return false;

                    output = &candidate;
                    return true;
                };
                visit_expressions(std::get<iris::Function_constructor const*>(declaration->data)->statements, find_function);
                return output;
            }

            std::vector<Argument> get_arguments(Statement_context const& context, Scope const& scope, iris::Call_expression const& call_expression) const
            {
                std::vector<Argument> arguments;
                arguments.reserve(call_expression.arguments.size() + 1);

                std::optional<Implicit_argument> const receiver = get_implicit_first_call_argument(context.statement, call_expression, scope, m_declaration_database);
                if (receiver.has_value())
                    arguments.push_back({ static_cast<std::size_t>(receiver->expression.expression_index), receiver->take_address_of });

                for (iris::Expression_index const argument : call_expression.arguments)
                    arguments.push_back({ static_cast<std::size_t>(argument.expression_index) });

                return arguments;
            }

            Node get_argument_value(Statement_context& context, Scope& scope, Argument const& argument, std::optional<iris::Type_reference> const& parameter_type)
            {
                return argument.take_address_of ?
                    get_address(context, scope, argument.index) :
                    get_converted_value(context, scope, argument.index, parameter_type);
            }

            Node get_call_value(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

                if (std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(scope, context.statement, expression); sink_call.has_value())
                    return get_pipeline_sink_value(context, scope, index, sink_call.value());

                // The pipeline call is evaluated by the sink or the loop that consumes it.
                if (get_pipeline_from_call_expression(scope, context.statement, expression) != nullptr)
                    return g_empty_node;

                std::size_t const callee_index = call_expression.expression.expression_index;
                if (std::optional<std::string> const builtin_name = find_builtin_name(context, scope, callee_index); builtin_name.has_value())
                    return get_builtin_call_value(context, scope, index, builtin_name.value());

                if (!holds_pointer(context, scope, index))
                    return g_empty_node;

                std::vector<Argument> const arguments = get_arguments(context, scope, call_expression);
                iris::Function_declaration const* const declaration = find_callee_declaration(context, scope, call_expression, arguments.size());

                if (declaration == nullptr)
                    return get_indirect_call_value(context, scope, callee_index, arguments);

                // Without a clause the result depends on the only pointer input. When there are more, the
                // clause is missing, and the result may point into any of them.
                iris::Function_dependency const* const dependency = find_result_dependency(*declaration);

                // A C function without a dependency is trusted.
                if (dependency == nullptr && declaration->lifetime_checking == iris::Lifetime_checking::Trusted)
                    return add_returned_memory(g_other_node);

                bool returns_new_memory = false;
                Node value = g_empty_node;
                for (std::size_t argument_index = 0; argument_index < arguments.size() && argument_index < declaration->input_parameter_names.size(); ++argument_index)
                {
                    std::string_view const parameter_name = declaration->input_parameter_names[argument_index];
                    if (dependency != nullptr && !is_dependency_input(*dependency, parameter_name, true))
                        continue;

                    // The parameter of a function constructor may be a generic type, so also look at the argument.
                    Argument const& argument = arguments[argument_index];
                    iris::Type_reference const& parameter_type = declaration->type.input_parameter_types[argument_index];
                    if (m_pointer_types.holds_pointer(parameter_type) || argument.take_address_of || holds_pointer(context, scope, argument.index))
                    {
                        Node const argument_value = get_argument_value(context, scope, argument, parameter_type);
                        bool const is_indirection = dependency != nullptr && !is_dependency_input(*dependency, parameter_name, false);
                        value = combine(value, is_indirection ? load(argument_value, Constraint_kind::Load_allocated) : argument_value);
                        returns_new_memory |= is_indirection;
                    }
                }

                // A result that points into an argument is not new: what is stored there is stored in the argument.
                return returns_new_memory || value == g_empty_node ? add_returned_memory(value_or_other(value)) : value;
            }

            // Stores the arguments that a function may store where another argument points, as its
            // 'where *out depends_on a' clauses say.
            void process_call_stores(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

                std::vector<Argument> const arguments = get_arguments(context, scope, call_expression);
                iris::Function_declaration const* const declaration = find_callee_declaration(context, scope, call_expression, arguments.size());
                if (declaration == nullptr)
                    return;

                // Nothing can be stored where `null` points.
                auto const is_null = [&](Argument const& argument) -> bool
                {
                    if (argument.index >= context.statement.expressions.size() || !std::holds_alternative<iris::Constant_expression>(context.get_expression(argument.index).data))
                        return false;

                    std::optional<iris::Type_reference> const& type = get_type(context, scope, argument.index);
                    return type.has_value() && is_null_pointer_type(type.value());
                };

                auto const get_parameter_value = [&](std::string_view const parameter_name) -> Node
                {
                    auto const location = std::find(declaration->input_parameter_names.begin(), declaration->input_parameter_names.end(), parameter_name);
                    std::size_t const argument_index = static_cast<std::size_t>(std::distance(declaration->input_parameter_names.begin(), location));
                    if (location == declaration->input_parameter_names.end() || argument_index >= arguments.size() || is_null(arguments[argument_index]))
                        return g_empty_node;

                    return get_argument_value(context, scope, arguments[argument_index], declaration->type.input_parameter_types[argument_index]);
                };

                for (iris::Function_dependency const& dependency : declaration->dependencies)
                {
                    if (!dependency.is_output_indirection)
                        continue;

                    Node value = g_empty_node;
                    for (iris::Function_dependency_input const& input : dependency.inputs)
                    {
                        Node const input_value = get_parameter_value(input.parameter_name);
                        value = combine(value, input.is_indirection ? load(input_value) : input_value);
                    }

                    Node const pointer = get_parameter_value(dependency.output_parameter_name);
                    if (pointer != g_empty_node)
                        store_through_pointer(pointer, value, scope, expression.source_range);
                }
            }

            // The result of a function pointer or a lambda may point into any argument, and into what the
            // lambda captured.
            Node get_indirect_call_value(Statement_context& context, Scope& scope, std::size_t const callee_index, std::span<Argument const> const arguments)
            {
                Node value = g_empty_node;

                std::optional<iris::Type_reference> const callee_type = get_type(context, scope, callee_index);
                if (callee_type.has_value() && resolve_lambda_type(m_declaration_database, callee_type).has_value())
                    value = combine(value, get_value(context, scope, callee_index));

                std::optional<iris::Function_type> const function_type = get_function_type_to_call(m_core_module.name, scope, context.statement, context.get_expression(callee_index), m_declaration_database);
                for (std::size_t argument_index = 0; argument_index < arguments.size(); ++argument_index)
                {
                    std::optional<iris::Type_reference> parameter_type = std::nullopt;
                    if (function_type.has_value() && argument_index < function_type->input_parameter_types.size())
                        parameter_type = function_type->input_parameter_types[argument_index];

                    if (!parameter_type.has_value() || m_pointer_types.holds_pointer(parameter_type.value()))
                        value = combine(value, get_argument_value(context, scope, arguments[argument_index], parameter_type));
                }
                return value == g_empty_node ? add_returned_memory(g_other_node) : value;
            }

            Node get_builtin_call_value(Statement_context& context, Scope& scope, std::size_t const index, std::string_view const name)
            {
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(context.get_expression(index).data);
                iris::Expression const& callee = context.get_expression(call_expression.expression.expression_index);

                if (name == "create_stack_array_uninitialized")
                    return m_variables[add_temporary("a stack array")].address;

                if (std::holds_alternative<iris::Access_expression>(callee.data))
                    return get_builtin_method_value(context, scope, index, name, std::get<iris::Access_expression>(callee.data).expression.expression_index, false);

                if (std::holds_alternative<iris::Dereference_and_access_expression>(callee.data))
                    return get_builtin_method_value(context, scope, index, name, std::get<iris::Dereference_and_access_expression>(callee.data).expression.expression_index, true);

                if (!holds_pointer(context, scope, index))
                    return g_empty_node;

                // The other builtins return what they were given as another type.
                Node value = g_empty_node;
                for (iris::Expression_index const argument_index : call_expression.arguments)
                {
                    std::size_t const argument = argument_index.expression_index;
                    bool const takes_address = name != "create_optional" && may_be_array(context.get_expression(argument)) && is_array(get_type(context, scope, argument));
                    value = combine(value, takes_address ? get_address(context, scope, argument) : get_value(context, scope, argument));
                }
                return value_or_other(value);
            }

            // `array.view(...)`, `array.push(...)` and the like, where the array may be behind a pointer.
            Node get_builtin_method_value(
                Statement_context& context,
                Scope& scope,
                std::size_t const index,
                std::string_view const name,
                std::size_t const receiver,
                bool const is_through_pointer
            )
            {
                std::optional<iris::Type_reference> receiver_type = get_type(context, scope, receiver);
                if (is_through_pointer && receiver_type.has_value())
                    receiver_type = remove_pointer(receiver_type.value());

                if (name == "fixed_capacity_array_push")
                {
                    iris::Call_expression const& call_expression = std::get<iris::Call_expression>(context.get_expression(index).data);
                    std::optional<iris::Type_reference> const array_type = get_underlying(receiver_type);
                    std::optional<iris::Type_reference> const element_type = array_type.has_value() ? get_fixed_capacity_array_value_type(array_type.value()) : std::nullopt;
                    if (!element_type.has_value() || call_expression.arguments.empty() || !m_pointer_types.holds_pointer(element_type.value()))
                        return g_empty_node;

                    std::size_t const argument = call_expression.arguments[0].expression_index;
                    Node const value = get_converted_value(context, scope, argument, element_type);
                    if (is_through_pointer)
                        store_through_pointer(get_value(context, scope, receiver), value, scope, context.get_expression(argument).source_range);
                    else
                        store_in_place(context, scope, receiver, value, context.get_expression(argument).source_range);
                    return g_empty_node;
                }

                if (!holds_pointer(context, scope, index))
                    return g_empty_node;

                if (is_array(receiver_type) && name != "fixed_capacity_array_pop")
                    return is_through_pointer ? get_value(context, scope, receiver) : get_address(context, scope, receiver);

                Node const value = get_value(context, scope, receiver);
                return is_through_pointer ? load(value) : value;
            }

            // ---- Pipelines ----

            // Evaluates the stages of a pipeline where it is declared. Its parameters get their contents
            // from the inputs of every place that consumes it.
            void declare_pipeline(iris::Pipeline_expression const& pipeline, Scope& scope)
            {
                std::size_t const variable_count = scope.variables.size();
                std::size_t const pipeline_count = scope.pipelines.size();

                Pipeline_variables variables;

                add_pipeline_parameters_to_scope(scope, pipeline);
                add_local_variables(scope);
                variables.parameters.assign(m_scope_variables.begin() + variable_count, m_scope_variables.end());
                if (!variables.parameters.empty())
                    variables.output = m_variables[variables.parameters[0]].contents;

                for (iris::Pipeline_stage const& stage : pipeline.stages)
                {
                    Node const value = get_statement_value(stage.expression, scope, std::nullopt);

                    std::size_t const previous_count = m_scope_variables.size();
                    add_pipeline_stage_binding_to_scope(m_core_module.name, m_function_declaration, scope, stage, m_declaration_database);
                    add_local_variables(scope);

                    if (stage.kind == iris::Pipeline_stage_kind::Map && previous_count < m_scope_variables.size())
                    {
                        variables.output = m_variables[m_scope_variables.back()].contents;
                        add_copy(variables.output, value);
                    }
                }

                variables.all.assign(m_scope_variables.begin() + variable_count, m_scope_variables.end());
                leave_scope(scope, variable_count, pipeline_count);

                m_pipelines.insert_or_assign(&pipeline, std::move(variables));
            }

            Pipeline_variables get_pipeline_variables(iris::Pipeline_expression const& pipeline, Scope& scope)
            {
                auto const location = m_pipelines.find(&pipeline);
                if (location != m_pipelines.end())
                    return location->second;

                // A pipeline of the module, or one that was declared in the function that encloses this
                // lambda. The names that its stages read are in scope, or belong to the module.
                declare_pipeline(pipeline, scope);
                return m_pipelines.at(&pipeline);
            }

            // Connects the inputs of a pipeline call to its parameters.
            Pipeline_variables consume_pipeline(
                Statement_context& context,
                Scope& scope,
                iris::Pipeline_expression const& pipeline,
                std::span<iris::Expression_index const> const inputs
            )
            {
                Pipeline_variables variables = get_pipeline_variables(pipeline, scope);

                for (std::size_t index = 0; index < inputs.size() && index < variables.parameters.size(); ++index)
                {
                    std::uint32_t const parameter = variables.parameters[index];
                    if (m_variables[parameter].contents == g_empty_node)
                        continue;

                    std::size_t const input = inputs[index].expression_index;
                    bool const is_array_input = is_array(get_type(context, scope, input));
                    Node const value = get_value(context, scope, input);

                    add_copy(m_variables[parameter].contents, is_array_input ? value : load(value));
                    if (is_pipeline_parameter_mutable(pipeline, index))
                        m_variables[parameter].written_through.push_back(is_array_input ? get_address(context, scope, input) : value);
                }

                return variables;
            }

            Node get_pipeline_sink_value(Statement_context& context, Scope& scope, std::size_t const index, Pipeline_sink_call const& sink_call)
            {
                Node const elements = consume_pipeline(context, scope, *sink_call.pipeline, sink_call.input_arguments).output;

                Node value = elements;
                for (iris::Expression_index const argument_index : sink_call.call_expression->arguments)
                {
                    std::size_t const argument = argument_index.expression_index;
                    iris::Expression const& expression = context.get_expression(argument);
                    bool const is_array_argument = may_be_array(expression) && is_array(get_type(context, scope, argument));
                    Node argument_value = is_array_argument ? get_address(context, scope, argument) : get_value(context, scope, argument);

                    // The lambda is inlined in the loop, so only what it captured matters, not where the
                    // captured values are stored.
                    if (std::holds_alternative<iris::Lambda_expression>(expression.data))
                    {
                        auto const environment = m_lambda_environments.find(&std::get<iris::Lambda_expression>(expression.data));
                        argument_value = environment != m_lambda_environments.end() ? m_variables[environment->second].contents : g_empty_node;
                    }

                    value = combine(value, argument_value);

                    // These write the elements to their argument.
                    if (sink_call.sink_name == "into" || sink_call.sink_name == "in_place")
                        store_through_pointer(argument_value, elements, scope, expression.source_range);
                }

                if (value == g_empty_node || !holds_pointer(context, scope, index))
                    return g_empty_node;

                return value;
            }

            // ---- Stores and returns ----

            void add_sink(Sink sink, Scope const& scope)
            {
                // Nothing is reported in an unsafe block, but its stores are still tracked.
                if (scope.is_unsafe || sink.value == g_empty_node || sink.value == g_other_node)
                    return;

                m_sinks.push_back(std::move(sink));
            }

            void add_return_sink(Statement_context& context, Scope& scope, std::size_t const index, std::optional<iris::Source_range> const& source_range)
            {
                Node const value = get_converted_value(context, scope, index, m_return_type);
                add_sink({ .kind = Sink_kind::Return, .value = value, .source_range = source_range }, scope);
            }

            void store_through_pointer(Node const pointer, Node const value, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                if (value != g_empty_node && pointer != g_empty_node)
                    m_constraints.push_back({ Constraint_kind::Store, pointer, value });

                add_sink({ .kind = Sink_kind::Store_through_pointer, .value = value, .pointer = pointer, .source_range = source_range }, scope);
            }

            void store_in_variable(std::uint32_t const variable, Node const value, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                // What a lambda captured is a copy, and its contents are the parameter itself.
                if (m_variables[variable].contents != m_variables[variable].address)
                    add_copy(m_variables[variable].contents, value);

                std::vector<Node> const written_through = m_variables[variable].written_through;
                for (Node const pointer : written_through)
                    store_through_pointer(pointer, value, scope, source_range);

                add_sink({ .kind = Sink_kind::Store_in_variable, .value = value, .variable = variable, .source_range = source_range }, scope);
            }

            // `place = value`, where place is a variable, a member, an element, or behind a pointer.
            void store_in_place(Statement_context& context, Scope& scope, std::size_t const index, Node const value, std::optional<iris::Source_range> const& source_range)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                {
                    store_in_place(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index, value, source_range);
                    return;
                }

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = find_variable(scope, std::get<iris::Variable_expression>(expression.data).name);
                    if (variable.has_value())
                        store_in_variable(variable.value(), value, scope, source_range);
                    else
                        add_sink({ .kind = Sink_kind::Store_in_global, .value = value, .source_range = source_range }, scope);
                    return;
                }

                // A member of a module alias ends here too, since the alias is not a variable.
                if (std::holds_alternative<iris::Access_expression>(expression.data))
                {
                    store_in_place(context, scope, std::get<iris::Access_expression>(expression.data).expression.expression_index, value, source_range);
                    return;
                }

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    std::size_t const base = std::get<iris::Access_array_expression>(expression.data).expression.expression_index;
                    if (is_array(get_type(context, scope, base)))
                    {
                        store_in_place(context, scope, base, value, source_range);
                        return;
                    }
                }

                store_through_pointer(get_address(context, scope, index), value, scope, source_range);
            }

            // ---- Statements ----

            // Handles everything in a statement that stores a pointer, returns one, or runs a lambda.
            void process_effects(Statement_context& context, Scope& scope)
            {
                for (std::size_t index = 0; index < context.statement.expressions.size(); ++index)
                {
                    iris::Expression const& expression = context.get_expression(index);

                    if (std::holds_alternative<iris::Assignment_expression>(expression.data))
                    {
                        iris::Assignment_expression const& assignment = std::get<iris::Assignment_expression>(expression.data);
                        // `p += 1` leaves p pointing into what it pointed to.
                        if (assignment.additional_operation.has_value())
                            continue;

                        std::size_t const destination = assignment.left_hand_side.expression_index;
                        if (!holds_pointer(context, scope, destination))
                            continue;

                        std::optional<iris::Type_reference> const destination_type = get_type(context, scope, destination);
                        Node const value = get_converted_value(context, scope, assignment.right_hand_side.expression_index, destination_type);
                        store_in_place(context, scope, destination, value, expression.source_range);
                    }
                    else if (std::holds_alternative<iris::Return_expression>(expression.data))
                    {
                        iris::Return_expression const& return_expression = std::get<iris::Return_expression>(expression.data);
                        if (m_return_type.has_value() && return_expression.expression.has_value())
                            add_return_sink(context, scope, return_expression.expression->expression_index, expression.source_range);
                    }
                    else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
                    {
                        get_value(context, scope, index);
                    }
                    else if (std::holds_alternative<iris::Call_expression>(expression.data))
                    {
                        if (may_store_argument(context, scope, expression))
                            get_value(context, scope, index);
                        process_call_stores(context, scope, index);
                    }
                }
            }

            // Builtin calls that write to one of their arguments.
            static bool may_store_argument(Statement_context const& context, Scope const& scope, iris::Expression const& expression)
            {
                iris::Expression const& callee = context.get_expression(std::get<iris::Call_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Dereference_and_access_expression>(callee.data))
                    return std::get<iris::Dereference_and_access_expression>(callee.data).member_name == "push";

                if (!std::holds_alternative<iris::Access_expression>(callee.data))
                    return false;

                return std::get<iris::Access_expression>(callee.data).member_name == "push" || get_pipeline_sink_call(scope, context.statement, expression).has_value();
            }

            void walk_statements(std::span<iris::Statement const> const statements, Scope& scope)
            {
                std::size_t const variable_count = scope.variables.size();
                std::size_t const pipeline_count = scope.pipelines.size();
                m_depth += 1;

                for (iris::Statement const& statement : statements)
                    walk_statement(statement, scope);

                m_depth -= 1;
                leave_scope(scope, variable_count, pipeline_count);
            }

            void walk_statement(iris::Statement const& statement, Scope& scope)
            {
                if (statement.expressions.empty())
                    return;

                Statement_context context{statement};
                process_effects(context, scope);

                bool const is_compile_time = std::holds_alternative<iris::Compile_time_expression>(statement.expressions[0].data);

                std::size_t root = 0;
                if (is_compile_time)
                    root = std::get<iris::Compile_time_expression>(statement.expressions[0].data).expression.expression_index;
                else if (std::holds_alternative<iris::Defer_expression>(statement.expressions[0].data))
                    root = std::get<iris::Defer_expression>(statement.expressions[0].data).expression_to_defer.expression_index;
                if (root >= statement.expressions.size())
                    return;

                iris::Expression const& expression = statement.expressions[root];

                if (std::holds_alternative<iris::Block_expression>(expression.data))
                {
                    iris::Block_expression const& block_expression = std::get<iris::Block_expression>(expression.data);
                    bool const was_unsafe = scope.is_unsafe;
                    scope.is_unsafe = was_unsafe || block_expression.is_unsafe;
                    walk_statements(block_expression.statements, scope);
                    scope.is_unsafe = was_unsafe;
                }
                else if (std::holds_alternative<iris::If_expression>(expression.data))
                {
                    for (iris::Condition_statement_pair const& pair : std::get<iris::If_expression>(expression.data).series)
                    {
                        if (pair.condition.has_value())
                            walk_statement(pair.condition.value(), scope);
                        walk_statements(pair.then_statements, scope);
                    }
                }
                else if (std::holds_alternative<iris::While_loop_expression>(expression.data))
                {
                    iris::While_loop_expression const& while_loop_expression = std::get<iris::While_loop_expression>(expression.data);
                    walk_statement(while_loop_expression.condition, scope);
                    walk_statements(while_loop_expression.then_statements, scope);
                }
                else if (std::holds_alternative<iris::Switch_expression>(expression.data))
                {
                    for (iris::Switch_case_expression_pair const& pair : std::get<iris::Switch_expression>(expression.data).cases)
                        walk_statements(pair.statements, scope);
                }
                else if (std::holds_alternative<iris::For_loop_expression>(expression.data))
                {
                    walk_for_loop(context, scope, std::get<iris::For_loop_expression>(expression.data), is_compile_time, expression.source_range);
                }
                else if (std::holds_alternative<iris::For_each_expression>(expression.data))
                {
                    walk_for_each(context, scope, std::get<iris::For_each_expression>(expression.data));
                }
                else if (std::holds_alternative<iris::Pipeline_expression>(expression.data))
                {
                    iris::Pipeline_expression const& pipeline = std::get<iris::Pipeline_expression>(expression.data);
                    declare_pipeline(pipeline, scope);
                    add_pipeline_to_scope(scope, pipeline);
                }
                else if (is_compile_time)
                {
                    add_compile_time_variable_to_scope(m_core_module.name, m_function_declaration, scope, statement, m_declaration_database);
                    add_local_variables(scope);
                }
                else if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
                {
                    iris::Variable_declaration_expression const& declaration = std::get<iris::Variable_declaration_expression>(expression.data);
                    std::optional<iris::Type_reference> const type = get_type(context, scope, declaration.right_hand_side.expression_index);
                    declare_variable(context, scope, declaration.name, declaration.is_mutable, declaration.right_hand_side.expression_index, type, expression.source_range);
                }
                else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
                {
                    iris::Variable_declaration_with_type_expression const& declaration = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                    std::optional<iris::Type_reference> const type = get_variable_declaration_with_type_expression_type(statement, declaration);
                    declare_variable(context, scope, declaration.name, declaration.is_mutable, declaration.right_hand_side.expression_index, type, expression.source_range);
                }
            }

            void declare_variable(
                Statement_context& context,
                Scope& scope,
                std::string_view const name,
                bool const is_mutable,
                std::size_t const value_index,
                std::optional<iris::Type_reference> const& type,
                std::optional<iris::Source_range> const& source_range
            )
            {
                if (!type.has_value())
                    return;

                // The value cannot read the variable that it initializes.
                Node const value = m_pointer_types.holds_pointer(type.value()) ? get_converted_value(context, scope, value_index, type) : g_empty_node;

                scope.variables.push_back(create_variable(std::pmr::string{name}, type.value(), is_mutable, false, source_range));
                add_local_variables(scope);
                add_copy(m_variables[m_scope_variables.back()].contents, value);
            }

            void walk_for_loop(
                Statement_context& context,
                Scope& scope,
                iris::For_loop_expression const& for_loop_expression,
                bool const is_compile_time,
                std::optional<iris::Source_range> const& source_range
            )
            {
                std::size_t const variable_count = scope.variables.size();
                std::optional<iris::Type_reference> const type = get_type(context, scope, for_loop_expression.range_begin.expression_index);
                m_depth += 1;

                if (type.has_value())
                {
                    scope.variables.push_back(create_variable(for_loop_expression.variable_name, type.value(), true, is_compile_time, source_range));
                    add_local_variables(scope);
                }
                walk_statement(for_loop_expression.range_end, scope);
                walk_statements(for_loop_expression.then_statements, scope);

                m_depth -= 1;
                leave_scope(scope, variable_count, scope.pipelines.size());
            }

            void walk_for_each(Statement_context& context, Scope& scope, iris::For_each_expression const& for_each_expression)
            {
                std::size_t const variable_count = scope.variables.size();
                m_depth += 1;

                iris::Expression const& range_expression = context.get_expression(for_each_expression.range_expression.expression_index);
                iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(scope, context.statement, range_expression);
                if (pipeline != nullptr)
                {
                    Pipeline_variables const variables = consume_pipeline(context, scope, *pipeline, std::get<iris::Call_expression>(range_expression.data).arguments);

                    add_for_each_variables_to_scope(
                        m_core_module.name,
                        m_function_declaration,
                        scope,
                        *pipeline,
                        for_each_expression.variable_name,
                        for_each_expression.variable_name_source_position,
                        m_declaration_database
                    );
                    add_local_variables(scope);

                    // The body sees the bindings of the pipeline and the element that comes out of it.
                    for (std::size_t index = variable_count; index < m_scope_variables.size(); ++index)
                    {
                        std::uint32_t const variable = m_scope_variables[index];
                        if (m_variables[variable].name == std::string_view{for_each_expression.variable_name})
                            add_copy(m_variables[variable].contents, variables.output);

                        for (std::uint32_t const source : variables.all)
                        {
                            if (m_variables[source].name != m_variables[variable].name)
                                continue;

                            add_copy(m_variables[variable].contents, m_variables[source].contents);
                            m_variables[variable].written_through = m_variables[source].written_through;
                        }
                    }
                }

                walk_statements(for_each_expression.then_statements, scope);

                m_depth -= 1;
                leave_scope(scope, variable_count, scope.pipelines.size());
            }

            // ---- Reporting ----

            void add_diagnostic(Sink const& sink, std::string_view const message)
            {
                std::optional<Diagnostic> diagnostic = create_memory_safety_diagnostic(m_core_module, Scope{}, m_declaration_database, sink.source_range, message);
                if (diagnostic.has_value())
                    m_diagnostics.push_back(std::move(diagnostic.value()));
            }

            // Finds a local variable in the set, declared in a block nested deeper than `depth` if given.
            Variable_information const* find_local(Node const node, std::optional<std::uint32_t> const depth = std::nullopt) const
            {
                for (Origin const& origin : m_nodes[node])
                {
                    if (origin.kind == Origin_kind::Local && (!depth.has_value() || m_variables[origin.variable].depth > depth.value()))
                        return &m_variables[origin.variable];
                }
                return nullptr;
            }

            Variable_information const* find_parameter(Node const node) const
            {
                for (Origin const& origin : m_nodes[node])
                {
                    if (origin.kind == Origin_kind::Parameter || origin.kind == Origin_kind::Parameter_contents)
                        return &m_variables[origin.variable];
                }
                return nullptr;
            }

            void report()
            {
                for (Sink const& sink : m_sinks)
                {
                    switch (sink.kind)
                    {
                    case Sink_kind::Return:
                        report_return(sink);
                        break;
                    case Sink_kind::Store_in_variable:
                        report_store_in_variable(sink, m_variables[sink.variable]);
                        break;
                    case Sink_kind::Store_in_global:
                        report_store_in_global(sink);
                        break;
                    case Sink_kind::Store_through_pointer:
                        report_store_through_pointer(sink);
                        break;
                    }
                }

                report_stores_in_parameters();
            }

            // Adds what is stored in the memory that calls returned, however deep.
            std::vector<Origin> get_reachable_origins(Node const node) const
            {
                std::vector<Origin> origins = m_nodes[node];
                for (std::size_t index = 0; index < origins.size(); ++index)
                {
                    if (origins[index].kind != Origin_kind::Memory)
                        continue;

                    for (Origin const& origin : m_nodes[m_variables[origins[index].variable].contents])
                    {
                        if (std::find(origins.begin(), origins.end(), origin) == origins.end())
                            origins.push_back(origin);
                    }
                }
                return origins;
            }

            // The inputs that the origins lead to and that the clause does not list, in the order of the
            // parameters. `a` covers `*a`, so only one of them is returned.
            std::map<std::uint32_t, bool> find_missing_inputs(std::span<Origin const> const origins, iris::Function_dependency const* const dependency) const
            {
                std::map<std::uint32_t, bool> missing;
                for (Origin const& origin : origins)
                {
                    if (origin.kind != Origin_kind::Parameter && origin.kind != Origin_kind::Parameter_contents)
                        continue;

                    bool const is_indirection = origin.kind == Origin_kind::Parameter_contents;
                    if (dependency != nullptr && is_dependency_input(*dependency, m_variables[origin.variable].name, is_indirection))
                        continue;

                    auto const [location, inserted] = missing.try_emplace(origin.variable, is_indirection);
                    if (!inserted)
                        location->second = location->second && is_indirection;
                }
                return missing;
            }

            static std::string format_input(std::string_view const name, bool const is_indirection)
            {
                return is_indirection ? std::format("*{}", name) : std::string{name};
            }

            // The inputs of the clause together with the missing ones: "a, *b".
            std::string format_complete_inputs(iris::Function_dependency const* const dependency, std::map<std::uint32_t, bool> const& missing) const
            {
                std::vector<std::string> inputs;
                if (dependency != nullptr)
                {
                    for (iris::Function_dependency_input const& input : dependency->inputs)
                    {
                        // A listed `*a` is replaced by the missing `a`.
                        bool const is_replaced = std::any_of(missing.begin(), missing.end(), [&](auto const& pair) -> bool { return m_variables[pair.first].name == std::string_view{input.parameter_name}; });
                        if (!is_replaced)
                            inputs.push_back(format_input(input.parameter_name, input.is_indirection));
                    }
                }
                for (auto const& [variable, is_indirection] : missing)
                    inputs.push_back(format_input(m_variables[variable].name, is_indirection));

                return join(inputs);
            }

            std::string format_missing_inputs(std::map<std::uint32_t, bool> const& missing) const
            {
                std::vector<std::string> inputs;
                for (auto const& [variable, is_indirection] : missing)
                    inputs.push_back(std::format("'{}'", format_input(m_variables[variable].name, is_indirection)));
                return join(inputs);
            }

            static std::string join(std::span<std::string const> const values)
            {
                std::string output;
                for (std::string const& value : values)
                {
                    if (!output.empty())
                        output += ", ";
                    output += value;
                }
                return output;
            }

            void report_return(Sink const& sink)
            {
                if (Variable_information const* const local = find_local(sink.value); local != nullptr)
                {
                    add_diagnostic(sink, std::format("Returning a pointer to {}, which is destroyed when the function returns.", local->description));
                    return;
                }

                if (m_return_dependency == nullptr)
                    return;

                // A local variable that is stored in the memory was reported where it was stored.
                std::map<std::uint32_t, bool> const missing = find_missing_inputs(get_reachable_origins(sink.value), m_return_dependency);
                if (missing.empty())
                    return;

                add_diagnostic(
                    sink,
                    std::format(
                        "'{0}' may also point into {1}. Use 'where {0} depends_on {2}'.",
                        std::string_view{m_return_dependency->output_parameter_name},
                        format_missing_inputs(missing),
                        format_complete_inputs(m_return_dependency, missing)
                    )
                );
            }

            // Returns whether there was something to report.
            bool report_store_in_variable(Sink const& sink, Variable_information const& destination)
            {
                Variable_information const* const local = find_local(sink.value, destination.depth);
                if (local == nullptr)
                    return false;

                add_diagnostic(sink, std::format("Storing a pointer to {} in {}, which outlives it.", local->description, destination.description));
                return true;
            }

            void report_store_in_global(Sink const& sink)
            {
                if (Variable_information const* const local = find_local(sink.value); local != nullptr)
                    add_diagnostic(sink, std::format("Storing a pointer to {} in a global variable, which outlives it.", local->description));
                else if (Variable_information const* const parameter = find_parameter(sink.value); parameter != nullptr)
                    add_diagnostic(sink, std::format("Storing a pointer from {} in a global variable, which may outlive what it points to.", parameter->description));
            }

            void report_store_through_pointer(Sink const& sink)
            {
                // Memory that a call returned comes with the origins that say how long it lives.
                bool may_point_outside = std::all_of(m_nodes[sink.pointer].begin(), m_nodes[sink.pointer].end(), [](Origin const& pointer) -> bool { return pointer.kind == Origin_kind::Memory; });
                for (Origin const& pointer : m_nodes[sink.pointer])
                {
                    if (pointer.kind == Origin_kind::Memory)
                        continue;

                    if (pointer.kind != Origin_kind::Local)
                        may_point_outside = true;
                    else if (report_store_in_variable(sink, m_variables[pointer.variable]))
                        return;
                }

                if (!may_point_outside)
                    return;

                if (Variable_information const* const local = find_local(sink.value); local != nullptr)
                    add_diagnostic(sink, std::format("Storing a pointer to {} through a pointer to memory that may outlive it.", local->description));
            }

            // An input that is stored where another input points needs a 'where *out depends_on a' clause, so
            // that callers know about it. Every input that is missing from a clause is reported at once.
            void report_stores_in_parameters()
            {
                // The type of a lambda has no clauses.
                if (m_function_declaration == nullptr)
                    return;

                struct Missing_clause
                {
                    Sink const* first_sink = nullptr;
                    std::vector<Origin> origins;
                };
                std::map<std::uint32_t, Missing_clause> missing_clauses;

                for (Sink const& sink : m_sinks)
                {
                    if (sink.kind != Sink_kind::Store_through_pointer)
                        continue;

                    std::vector<Origin> const values = get_reachable_origins(sink.value);
                    for (Origin const& pointer : m_nodes[sink.pointer])
                    {
                        if ((pointer.kind != Origin_kind::Parameter && pointer.kind != Origin_kind::Parameter_contents) || pointer.is_allocated)
                            continue;

                        iris::Function_dependency const* const dependency = find_dependency(*m_function_declaration, m_variables[pointer.variable].name, true);
                        for (Origin const& value : values)
                        {
                            // Moving what the output already leads to adds nothing.
                            if (value.variable == pointer.variable || find_missing_inputs({ &value, 1 }, dependency).empty())
                                continue;

                            Missing_clause& missing_clause = missing_clauses[pointer.variable];
                            if (missing_clause.first_sink == nullptr)
                                missing_clause.first_sink = &sink;
                            missing_clause.origins.push_back(value);
                        }
                    }
                }

                for (auto const& [output, missing_clause] : missing_clauses)
                {
                    std::string const& output_name = m_variables[output].name;
                    iris::Function_dependency const* const dependency = find_dependency(*m_function_declaration, output_name, true);
                    std::map<std::uint32_t, bool> const missing = find_missing_inputs(missing_clause.origins, dependency);
                    add_diagnostic(
                        *missing_clause.first_sink,
                        std::format("'*{0}' may also point into {1}. Use 'where *{0} depends_on {2}'.", output_name, format_missing_inputs(missing), format_complete_inputs(dependency, missing))
                    );
                }
            }

            iris::Module const& m_core_module;
            Declaration_database const& m_declaration_database;
            Pointer_type_cache& m_pointer_types;
            std::pmr::vector<Diagnostic>& m_diagnostics;
            std::pmr::polymorphic_allocator<> m_temporaries_allocator;

            // Null in the body of a lambda.
            iris::Function_declaration const* m_function_declaration = nullptr;
            // Set when the function returns something that holds a pointer.
            std::optional<iris::Type_reference> m_return_type;
            iris::Function_dependency const* m_return_dependency = nullptr;

            std::vector<std::vector<Origin>> m_nodes;
            std::vector<Constraint> m_constraints;
            std::vector<Sink> m_sinks;
            std::vector<Variable_information> m_variables;
            // For each variable in the current scope, its index in m_variables.
            std::vector<std::uint32_t> m_scope_variables;
            std::uint32_t m_depth = 0;
            std::unordered_map<iris::Pipeline_expression const*, Pipeline_variables> m_pipelines;
            // The index in m_variables of the environment of each lambda that captures something.
            std::unordered_map<iris::Lambda_expression const*, std::uint32_t> m_lambda_environments;
        };
    }

    std::pmr::vector<Diagnostic> validate_function_dependencies(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        bool const is_function_constructor_instance,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<Diagnostic> diagnostics{temporaries_allocator};

        if (declaration.lifetime_checking == iris::Lifetime_checking::Trusted)
            return diagnostics;

        if (declaration.dependencies.empty() && declaration.type.output_parameter_types.empty())
            return diagnostics;

        Pointer_type_cache pointer_types{declaration_database};

        for (iris::Function_dependency const& dependency : declaration.dependencies)
        {
            auto const report = [&](std::string_view const message) -> void
            {
                diagnostics.push_back(create_error_diagnostic(core_module.source_file_path, dependency.source_range, message));
            };

            // '*out' is what an input parameter points to.
            bool const is_indirection = dependency.is_output_indirection;
            std::string_view const parameter_name = dependency.output_parameter_name;
            std::string const output_name = std::format("{}{}", is_indirection ? "*" : "", parameter_name);
            std::pmr::vector<std::pmr::string> const& output_names = is_indirection ? declaration.input_parameter_names : declaration.output_parameter_names;
            std::pmr::vector<iris::Type_reference> const& output_types = is_indirection ? declaration.type.input_parameter_types : declaration.type.output_parameter_types;

            auto const output_location = std::find(output_names.begin(), output_names.end(), parameter_name);
            if (output_location == output_names.end())
            {
                report(std::format("'{}' is not an {} parameter of the function.", parameter_name, is_indirection ? "input" : "output"));
                continue;
            }

            std::size_t const output_index = static_cast<std::size_t>(std::distance(output_names.begin(), output_location));
            if (!is_function_constructor_instance && !pointer_types.holds_pointer(output_types[output_index]))
            {
                report(std::format("'{}' does not hold a pointer, so it cannot have a lifetime dependency.", parameter_name));
                continue;
            }

            if (is_indirection && dependency.is_independent)
            {
                report(std::format("'{}' cannot be 'is_independent'. Without a clause, the function stores no other input there.", output_name));
                continue;
            }

            if (find_dependency(declaration, parameter_name, is_indirection) != &dependency)
            {
                report(std::format("'{}' already has a 'where' clause. An output has a single clause, which lists every input.", output_name));
                continue;
            }

            for (std::size_t name_index = 0; name_index < dependency.inputs.size(); ++name_index)
            {
                std::string_view const input_name = dependency.inputs[name_index].parameter_name;

                auto const input_location = std::find(declaration.input_parameter_names.begin(), declaration.input_parameter_names.end(), input_name);
                if (input_location == declaration.input_parameter_names.end())
                {
                    report(std::format("'{}' is not an input parameter of the function.", input_name));
                    continue;
                }

                std::size_t const input_index = static_cast<std::size_t>(std::distance(declaration.input_parameter_names.begin(), input_location));
                if (!is_function_constructor_instance && !pointer_types.holds_pointer(declaration.type.input_parameter_types[input_index]))
                {
                    report(std::format("'{}' does not hold a pointer, so nothing can depend on its lifetime.", input_name));
                    continue;
                }

                std::span<iris::Function_dependency_input const> const previous_inputs{ dependency.inputs.data(), name_index };
                if (std::any_of(previous_inputs.begin(), previous_inputs.end(), [&](iris::Function_dependency_input const& input) -> bool { return input.parameter_name == input_name; }))
                    report(std::format("'{}' is listed more than once.", input_name));
            }
        }

        for (std::size_t output_index = 0; output_index < declaration.type.output_parameter_types.size() && output_index < declaration.output_parameter_names.size(); ++output_index)
        {
            std::string_view const output_name = declaration.output_parameter_names[output_index];
            if (find_dependency(declaration, output_name) != nullptr || !pointer_types.holds_pointer(declaration.type.output_parameter_types[output_index]))
                continue;

            std::string candidates;
            std::size_t candidate_count = 0;
            for (std::size_t input_index = 0; input_index < declaration.type.input_parameter_types.size() && input_index < declaration.input_parameter_names.size(); ++input_index)
            {
                if (!pointer_types.holds_pointer(declaration.type.input_parameter_types[input_index]))
                    continue;

                if (candidate_count > 0)
                    candidates += ", ";
                candidates += std::string_view{declaration.input_parameter_names[input_index]};
                candidate_count += 1;
            }

            if (candidate_count < 2)
                continue;

            std::optional<Diagnostic> diagnostic = create_memory_safety_diagnostic(
                core_module,
                Scope{},
                declaration_database,
                get_source_range(declaration),
                std::format(
                    "'{0}' may point into more than one input. Add 'where {0} depends_on {1}' with only the inputs it can point into, or 'where {0} is_independent' if it points into none.",
                    output_name,
                    candidates
                )
            );
            if (diagnostic.has_value())
                diagnostics.push_back(std::move(diagnostic.value()));
        }

        return diagnostics;
    }

    std::pmr::vector<Diagnostic> check_function_lifetimes(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        iris::Function_definition const& definition,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<Diagnostic> diagnostics{temporaries_allocator};

        if (get_effective_memory_safety_level(core_module, Scope{}, declaration_database) == Memory_safety_level::Unchecked)
            return diagnostics;

        Pointer_type_cache pointer_types{declaration_database};
        Lifetime_checker checker{ core_module, declaration_database, pointer_types, diagnostics, temporaries_allocator };
        checker.check_function(declaration, definition);
        return diagnostics;
    }
}
