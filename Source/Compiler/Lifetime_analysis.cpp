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
            // What was read out of a variable, or out of the memory that a variable points to. Only says that the
            // value dies when what it was read from is invalidated, and is never reported as an escape.
            Borrowed,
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
            // How many loads and calls are between the variable and the value: 0 for `&array`, which stays valid
            // when `array` is invalidated, and 1 for `get(&array, 0)`, which does not. Only set when the function
            // calls something that invalidates an input, like `field`.
            std::uint32_t depth = 0;
            // The member of the variable that the value came from, as an index in Lifetime_checker::m_fields.
            // Invalidating `state.items` leaves what came from `state.names` alone. 0 when it is not known.
            std::uint32_t field = 0;
            // Set on what `take(&place)` returned: it left the place, so it stays valid when the place is
            // invalidated.
            bool is_taken = false;
            // Set when the value may point into a member of a tagged union, so that it dies when another member
            // becomes the active one. The tagged union is that many loads away from the variable, plus one. A
            // call may return a pointer into any tagged union that its argument leads to, which gives a range.
            std::uint8_t first_union_depth = 0;
            std::uint8_t last_union_depth = 0;

            friend auto operator<=>(Origin const&, Origin const&) = default;
        };

        // Deeper origins count as this deep, so that following a list in a loop ends.
        constexpr std::uint32_t g_maximum_origin_depth = 4;

        enum class Owner_kind
        {
            None,
            // A pointer or a slice that owns memory. It is followed on each path.
            Direct,
            // Contains one. Its memory may be freed in a loop over its elements, or only when an optional has a
            // value, so a path that does not free it may be fine.
            Indirect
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
            // Nothing for a temporary.
            std::optional<iris::Type_reference> type;
            Owner_kind owner_kind = Owner_kind::None;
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
            Store,
            // Like Load_allocated, for a value that was moved out of the place that source points to.
            Take,
            // destination contains what a call returned that depends on source.
            Borrow,
            // Like Borrow, when the result may point into a tagged union that source leads to.
            Borrow_into_tagged_union,
            // destination contains the address of a member of what source points to.
            Select_field,
            // Like Select_field, for a member of a tagged union.
            Select_active_member
        };

        struct Constraint
        {
            Constraint_kind kind;
            Node destination;
            Node source;
            // Load and Select_field: the member that is read, as an index in Lifetime_checker::m_fields.
            std::uint32_t field = 0;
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

        // ---- Invalidation ----
        //
        // Whether a pointer is dead depends on the order of the statements, unlike where it may point. So a
        // function that calls something with a 'where array is_invalidated' clause also records what it does as
        // a graph of blocks, and the graph is followed once the origins are known.

        enum class Flow_event_kind
        {
            // Reads the variable.
            Use,
            // Replaces what the variable holds with a value.
            Assign,
            // Adds a value to what the variable holds: `view.data = value`.
            Store,
            // Calls a function that invalidates some of its inputs.
            Invalidate,
            // Reads or writes a part of the variable that holds no pointer.
            Touch,
            // Hands over what the variable holds: `move x`.
            Move,
            // The variable now owns the memory that was just assigned to it.
            Own,
            // The scope of the variable ends.
            Leave,
            // Stores a value in a place that is not a whole variable: `table->rows = value`.
            Store_in_place,
            // Reads what is stored in a place behind a pointer: `table->rows`.
            Read_place,
            // Assigns something that has a tagged union in it, which may get another active member.
            Replace_tagged_union,
            // The function returns, after its deferred statements.
            Exit
        };

        struct Flow_event
        {
            Flow_event_kind kind = Flow_event_kind::Use;
            // Not for Invalidate: index in Lifetime_checker::m_variables.
            std::uint32_t variable = 0;
            // Assign and Store.
            Node value = g_empty_node;
            // Invalidate: index in Lifetime_checker::m_invalidating_calls. Move: index in m_moves. Own: index in
            // m_owned_values. Store_in_place: index in m_place_stores. Read_place: index in m_place_reads.
            // Replace_tagged_union: index in m_tagged_union_assignments.
            std::uint32_t call = 0;
            bool is_unsafe = false;
            std::optional<iris::Source_range> source_range;
        };

        struct Flow_block
        {
            std::vector<Flow_event> events;
            std::vector<std::uint32_t> successors;
        };

        // The blocks of a deferred statement. They are copied to each place where it runs.
        struct Deferred_blocks
        {
            std::uint32_t first = 0;
            std::uint32_t end = 0;
            std::uint32_t last_block = 0;
        };

        // What `break` and `continue` leave.
        struct Breakable
        {
            std::uint32_t break_block = 0;
            // Nothing for a switch.
            std::optional<std::uint32_t> continue_block;
            // How many scopes with deferred statements enclose it.
            std::size_t deferred_count = 0;
            // How many variables are declared outside of it.
            std::size_t variable_count = 0;
        };

        struct Flow_argument
        {
            Node value = g_empty_node;
            // Set when the argument is just a variable.
            std::optional<std::uint32_t> variable;
            // Whether the clause is 'where *a is_invalidated'.
            bool is_indirection = false;
            // Whether the function also has a 'where *a depends_on b' clause.
            bool is_stored_to = false;
            std::string parameter_name;
            std::optional<iris::Source_range> source_range;
        };

        // Names a place by how it is reached from a variable. The steps are ".name" for a member, "*" for what a
        // pointer points to, "#" for an element of a slice, "@" for an element of an array, and "?" for a part
        // that is not known. `table->rows` is `table` with "*" and ".rows".
        struct Place
        {
            // Index in Lifetime_checker::m_variables. Nothing when the place has no name, as in `get()->rows`.
            std::optional<std::uint32_t> root;
            std::vector<std::string> steps;
        };

        // A statement that stores a value where a pointer points. The caller may still find it there when the
        // function returns.
        struct Place_store
        {
            Place place;
            // Where the store writes. Empty when it is not behind a pointer.
            Node pointer = g_empty_node;
            Node value = g_empty_node;
            // The variable that the value was read from, if it is a pointer or a view and owns nothing.
            std::optional<std::uint32_t> source_variable;
            // Holds the value while the place has the same name. Index in Lifetime_checker::m_variables.
            std::uint32_t variable = 0;
            // Holds the value after the name started to mean another place, as `node->rows` does when `node` is
            // assigned. Nothing can replace the value then.
            std::uint32_t renamed_variable = 0;
            bool is_unsafe = false;
            std::optional<iris::Source_range> source_range;
        };

        struct Place_read
        {
            Place place;
            // Whether the value that is read holds a pointer.
            bool holds_pointer = false;
        };

        struct Invalidating_call
        {
            std::string function_name;
            std::vector<Flow_argument> invalidated;
            // The arguments that hold a pointer and that the function does not invalidate.
            std::vector<Flow_argument> others;
            bool is_unsafe = false;
            std::optional<iris::Source_range> source_range;
        };

        // `shape = value`, where the type of `shape` is a tagged union, or has one in it.
        struct Tagged_union_assignment
        {
            Node address = g_empty_node;
            bool is_unsafe = false;
            std::optional<iris::Source_range> source_range;
        };

        enum class Death_reason
        {
            Call,
            Move,
            Assignment
        };

        struct Dead_value
        {
            // Index in Lifetime_checker::m_invalidating_calls, in m_moves when the target was moved, or in
            // m_tagged_union_assignments.
            std::uint32_t call = 0;
            // What the call invalidated.
            Origin target;
            Death_reason reason = Death_reason::Call;

            friend auto operator<=>(Dead_value const&, Dead_value const&) = default;
        };

        struct Variable_state
        {
            // What was assigned to the variable, on every path that leads here.
            std::set<Node> values;
            // Set when a value may point to what a call invalidated.
            std::optional<Dead_value> dead;
            // Set when the variable was moved on some path that leads here: index in Lifetime_checker::m_moves.
            std::optional<std::uint32_t> moved;
            // Set when the variable owns memory on some path that leads here: index in m_owned_values.
            std::optional<std::uint32_t> owned;

            friend bool operator==(Variable_state const&, Variable_state const&) = default;
        };

        using Flow_state = std::map<std::uint32_t, Variable_state>;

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

        // A `move x`.
        struct Move
        {
            std::uint32_t variable = 0;
            std::optional<iris::Source_range> source_range;
            std::optional<iris::Source_range> operand_source_range;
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
                bool const tracks_invalidation,
                std::pmr::polymorphic_allocator<> const& temporaries_allocator
            ) :
                m_core_module{core_module},
                m_declaration_database{declaration_database},
                m_pointer_types{pointer_types},
                m_diagnostics{diagnostics},
                m_tracks_invalidation{tracks_invalidation},
                m_temporaries_allocator{temporaries_allocator}
            {
                m_nodes.resize(2);
                m_nodes[g_other_node].push_back(Origin{});
                m_flow_blocks.resize(1);
            }

            // Calls `check` with a checker. Few functions call one that invalidates an input or move a value, and
            // only those are checked again by a checker that follows the order of the statements.
            template <typename Function_t>
            static void run(
                iris::Module const& core_module,
                Declaration_database const& declaration_database,
                Pointer_type_cache& pointer_types,
                std::pmr::vector<Diagnostic>& diagnostics,
                std::pmr::polymorphic_allocator<> const& temporaries_allocator,
                Function_t const& check
            )
            {
                std::size_t const diagnostic_count = diagnostics.size();

                Lifetime_checker checker{ core_module, declaration_database, pointer_types, diagnostics, false, temporaries_allocator };
                check(checker);
                if (!checker.m_needs_order)
                    return;

                diagnostics.erase(diagnostics.begin() + diagnostic_count, diagnostics.end());
                Lifetime_checker tracking_checker{ core_module, declaration_database, pointer_types, diagnostics, true, temporaries_allocator };
                check(tracking_checker);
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

                for (std::size_t index = 0; index < m_scope_variables.size(); ++index)
                {
                    std::optional<iris::Source_range> source_range = get_source_range(declaration);
                    if (declaration.input_parameter_source_positions.has_value() && index < declaration.input_parameter_source_positions->size())
                    {
                        iris::Source_position const start = declaration.input_parameter_source_positions.value()[index];
                        source_range = iris::Source_range{ .start = start, .end = { start.line, start.column + static_cast<std::uint32_t>(m_variables[index].name.size()) } };
                    }
                    own_memory(m_scope_variables[index], scope, source_range);
                }

                // A function with a result aborts if it ends without returning one.
                m_is_end_of_function = !declaration.type.output_parameter_types.empty();
                walk_statements(definition.statements, scope);
                leave_variables(0, scope, std::nullopt);
                add_flow_event({ .kind = Flow_event_kind::Exit }, scope);
                solve();
                report();
            }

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
                    record_expression(context, scope, 0);
                    if (m_return_type.has_value())
                        add_return_sink(context, scope, 0, body.expressions[0].source_range);
                }
                add_flow_event({ .kind = Flow_event_kind::Exit }, scope);

                solve();
                report();
            }

        private:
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

            Node load(Node const pointer, Constraint_kind const kind = Constraint_kind::Load, std::uint32_t const field = 0)
            {
                if (pointer == g_empty_node || pointer == g_other_node)
                    return pointer;

                Node const node = create_node();
                m_constraints.push_back({ kind, node, pointer, field });
                return node;
            }

            // What a call returns that points into `value`.
            Node borrow(Node const value, bool const may_point_into_tagged_union)
            {
                return m_tracks_invalidation ? load(value, may_point_into_tagged_union ? Constraint_kind::Borrow_into_tagged_union : Constraint_kind::Borrow) : value;
            }

            // What the call returns that points into one of its arguments.
            Node borrow_argument(Statement_context& context, Scope& scope, std::size_t const call_index, Argument const& argument, Node const value)
            {
                if (!m_tracks_invalidation)
                    return value;

                std::optional<iris::Type_reference> const& result_type = get_type(context, scope, call_index);
                std::optional<iris::Type_reference> const& argument_type = get_type(context, scope, argument.index);
                return borrow(value, result_type.has_value() && argument_type.has_value() && m_pointer_types.may_point_into_tagged_union(result_type.value(), argument_type.value()));
            }

            // The address of a member of what `address` points to. `type` is the type that has the member.
            Node select_field(Node const address, std::string_view const member_name, std::optional<iris::Type_reference> const& type)
            {
                if (!m_tracks_invalidation)
                    return address;

                bool const is_tagged_union = find_switched_tagged_union(m_declaration_database, type) != nullptr;
                return load(address, is_tagged_union ? Constraint_kind::Select_active_member : Constraint_kind::Select_field, get_field(member_name));
            }

            // The index of a member name in m_fields.
            std::uint32_t get_field(std::string_view const member_name)
            {
                if (!m_tracks_invalidation)
                    return 0;

                auto const location = std::find(m_fields.begin(), m_fields.end(), member_name);
                if (location == m_fields.end())
                {
                    m_fields.emplace_back(member_name);
                    return static_cast<std::uint32_t>(m_fields.size() - 1);
                }
                return static_cast<std::uint32_t>(std::distance(m_fields.begin(), location));
            }

            // What is stored in a variable, or in one of its members.
            Node read_variable(std::uint32_t const variable, std::uint32_t const field = 0)
            {
                Node const contents = m_variables[variable].contents;
                if (!m_tracks_invalidation || contents == g_empty_node)
                    return contents;

                return combine(contents, create_node(Origin{ .kind = Origin_kind::Borrowed, .variable = variable, .depth = 1, .field = field }));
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
                    bool const is_parameter = origin.kind == Origin_kind::Parameter || origin.kind == Origin_kind::Parameter_contents;
                    if (is_allocated && (is_parameter || (m_tracks_invalidation && origin.kind != Origin_kind::Other)))
                        origin.is_allocated = true;
                    changed |= insert(m_nodes[destination], origin);
                }
                return changed;
            }

            static void set_field(Origin& origin, std::uint32_t const field)
            {
                // A pointer that was read out of a variable leads to the members of what it points to.
                std::uint32_t const base_depth = origin.kind == Origin_kind::Borrowed ? 1 : 0;
                if (origin.depth == base_depth && origin.field == 0)
                    origin.field = field;
            }

            void make_deeper(Origin& origin, std::uint32_t const field) const
            {
                if (!m_tracks_invalidation || origin.kind == Origin_kind::Other)
                    return;

                set_field(origin, field);
                origin.depth = std::min(origin.depth + 1, g_maximum_origin_depth);
            }

            // What is read out of a tagged union stays valid when another member becomes the active one.
            void read_from(Origin& origin, std::uint32_t const field) const
            {
                origin.first_union_depth = 0;
                origin.last_union_depth = 0;
                make_deeper(origin, field);
            }

            // How a depth is stored in Origin::first_union_depth.
            static std::uint8_t get_union_depth(std::uint32_t const depth)
            {
                return static_cast<std::uint8_t>(depth + 1);
            }

            void solve()
            {
                bool changed = !m_sinks.empty() || !m_invalidating_calls.empty() || !m_moves.empty() || !m_tagged_union_assignments.empty();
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

                        bool const is_borrow = constraint.kind == Constraint_kind::Borrow || constraint.kind == Constraint_kind::Borrow_into_tagged_union;
                        if (is_borrow || constraint.kind == Constraint_kind::Select_field || constraint.kind == Constraint_kind::Select_active_member)
                        {
                            for (std::size_t index = 0; index < m_nodes[constraint.source].size(); ++index)
                            {
                                Origin origin = m_nodes[constraint.source][index];
                                if (constraint.kind == Constraint_kind::Borrow_into_tagged_union && origin.kind != Origin_kind::Other)
                                {
                                    if (origin.first_union_depth == 0)
                                        origin.first_union_depth = get_union_depth(origin.depth);
                                    origin.last_union_depth = get_union_depth(g_maximum_origin_depth);
                                }
                                else if (constraint.kind == Constraint_kind::Select_active_member && origin.kind != Origin_kind::Other)
                                {
                                    origin.first_union_depth = get_union_depth(origin.depth);
                                    origin.last_union_depth = origin.first_union_depth;
                                }

                                if (is_borrow)
                                    make_deeper(origin, 0);
                                else if (origin.kind != Origin_kind::Other)
                                    set_field(origin, constraint.field);
                                changed |= insert(m_nodes[constraint.destination], origin);
                            }
                            continue;
                        }

                        // The contents of a variable may be the very set that is read here, so read it by index.
                        Node const pointer = constraint.kind == Constraint_kind::Store ? constraint.destination : constraint.source;
                        bool const is_taken = constraint.kind == Constraint_kind::Take;
                        bool const is_allocated = constraint.kind == Constraint_kind::Load_allocated || is_taken;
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

                                if (m_tracks_invalidation && !is_taken)
                                {
                                    Origin borrowed = origin;
                                    borrowed.kind = Origin_kind::Borrowed;
                                    borrowed.is_allocated = origin.is_allocated || is_allocated;
                                    read_from(borrowed, constraint.field);
                                    changed |= insert(m_nodes[constraint.destination], borrowed);
                                }
                            }
                            else if (!is_taken || origin.kind != Origin_kind::Borrowed)
                            {
                                Origin contents = origin;
                                contents.is_taken = origin.is_taken || is_taken;
                                if (origin.kind == Origin_kind::Parameter)
                                    contents.kind = Origin_kind::Parameter_contents;
                                if (contents.kind == Origin_kind::Parameter_contents || contents.kind == Origin_kind::Borrowed)
                                    contents.is_allocated = origin.is_allocated || is_allocated;
                                read_from(contents, constraint.field);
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
                    set_variable_type(variable, scope_variable.type);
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
                    set_variable_type(m_scope_variables.back(), variable.type);
                }
            }

            void set_variable_type(std::uint32_t const variable, iris::Type_reference const& type)
            {
                m_variables[variable].type = type;
                if (!m_pointer_types.is_owned(type))
                    return;

                std::optional<iris::Type_reference> const underlying_type = get_underlying_type(m_declaration_database, type);
                bool const is_direct = underlying_type.has_value() && (is_pointer(underlying_type.value()) || std::holds_alternative<iris::Array_slice_type>(underlying_type->data) || std::holds_alternative<iris::Soa_array_view_type>(underlying_type->data));
                m_variables[variable].owner_kind = is_direct ? Owner_kind::Direct : Owner_kind::Indirect;
                m_needs_order = true;
            }

            void own_memory(std::uint32_t const variable, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                if (m_variables[variable].owner_kind == Owner_kind::None)
                    return;

                m_owned_values.push_back(source_range);
                add_flow_event({ .kind = Flow_event_kind::Own, .variable = variable, .call = static_cast<std::uint32_t>(m_owned_values.size() - 1) }, scope);
            }

            // Whether the value of an owned type has memory to free. `{}` and `null` have none, and a copy is
            // reported as such.
            static bool has_owned_memory(Statement_context const& context, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return has_owned_memory(context, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                // `create_buffer().values` and `(move buffer).values`. `buffer.values` is a copy.
                if (std::holds_alternative<iris::Access_expression>(expression.data))
                    return has_owned_memory(context, std::get<iris::Access_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
                {
                    std::pmr::vector<iris::Instantiate_member_value_pair> const& members = std::get<iris::Instantiate_expression>(expression.data).members;
                    return std::any_of(members.begin(), members.end(), [&](iris::Instantiate_member_value_pair const& member) -> bool { return has_owned_memory(context, member.value.expression_index); });
                }

                if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
                    return !std::get<iris::Constant_array_expression>(expression.data).array_data.empty();

                return is_move(expression) || std::holds_alternative<iris::Call_expression>(expression.data) || std::holds_alternative<iris::Ternary_condition_expression>(expression.data);
            }

            // Leaves the scopes of the variables that were declared after the first ones.
            void leave_variables(std::size_t const first_variable, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                for (std::size_t index = first_variable; index < m_scope_variables.size(); ++index)
                {
                    if (m_variables[m_scope_variables[index]].owner_kind != Owner_kind::None)
                        add_flow_event({ .kind = Flow_event_kind::Leave, .variable = m_scope_variables[index], .source_range = source_range }, scope);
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

            bool has_tagged_union(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                std::optional<iris::Type_reference> const& type = get_type(context, scope, index);
                return type.has_value() && m_pointer_types.contains_tagged_union(type.value());
            }

            bool is_enum(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                std::optional<iris::Type_reference> const& type = get_type(context, scope, index);
                return type.has_value() && is_enum_type(m_declaration_database, type.value());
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
                    if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
                        return iris::get_member_type(std::get<iris::Tagged_union_declaration>(storage.data), member_name);
                    return std::nullopt;
                }

                std::optional<Declaration> const declaration = find_underlying_declaration(m_declaration_database, underlying_type.value());
                if (!declaration.has_value())
                    return std::nullopt;
                if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
                    return find_member(*std::get<iris::Struct_declaration const*>(declaration->data));
                if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
                    return find_member(*std::get<iris::Union_declaration const*>(declaration->data));
                if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
                    return iris::get_member_type(*std::get<iris::Tagged_union_declaration const*>(declaration->data), member_name);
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
                    return variable.has_value() ? read_variable(variable.value()) : g_other_node;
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

                    // What was moved is no longer borrowed from the variable.
                    if (unary_expression.operation == iris::Unary_operation::Move)
                    {
                        std::optional<std::uint32_t> const variable = find_expression_variable(context, scope, unary_expression.expression.expression_index);
                        return variable.has_value() ? m_variables[variable.value()].contents : get_value(context, scope, unary_expression.expression.expression_index);
                    }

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

                    std::optional<std::uint32_t> const base_variable = m_tracks_invalidation ? find_expression_variable(context, scope, base) : std::nullopt;
                    Node const value = base_variable.has_value() ?
                        read_variable(base_variable.value(), get_field(std::get<iris::Access_expression>(expression.data).member_name)) :
                        get_value(context, scope, base);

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

                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
                    return load(get_value(context, scope, access_expression.expression.expression_index), Constraint_kind::Load, get_field(access_expression.member_name));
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
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
                    Node const address = get_address(context, scope, access_expression.expression.expression_index);
                    return select_field(address, access_expression.member_name, get_type(context, scope, access_expression.expression.expression_index));
                }

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    std::size_t const base = std::get<iris::Access_array_expression>(expression.data).expression.expression_index;
                    return is_array(get_type(context, scope, base)) ? get_address(context, scope, base) : get_value(context, scope, base);
                }

                if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                {
                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
                    Node const address = get_value(context, scope, access_expression.expression.expression_index);
                    return select_field(address, access_expression.member_name, get_type(context, scope, access_expression.expression.expression_index));
                }

                if (std::holds_alternative<iris::Unary_expression>(expression.data))
                {
                    iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
                    if (unary_expression.operation == iris::Unary_operation::Indirection)
                        return get_value(context, scope, unary_expression.expression.expression_index);
                    // It is not copied to another place.
                    if (unary_expression.operation == iris::Unary_operation::Move)
                        return get_address(context, scope, unary_expression.expression.expression_index);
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
                    auto const check_body = [&](Lifetime_checker& checker) -> void { checker.check_lambda_body(expression, lambda_type.value(), scope); };
                    run(m_core_module, m_declaration_database, m_pointer_types, m_diagnostics, m_temporaries_allocator, check_body);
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

            // What a constant such as `var destroy_ints = destroy::<Int32>;` names. Other declarations are returned as they are.
            std::optional<Declaration> find_constant_function(std::optional<Declaration> declaration) const
            {
                constexpr std::size_t maximum_constants = 16;
                for (std::size_t count = 0; declaration.has_value() && std::holds_alternative<iris::Global_variable_declaration const*>(declaration->data); ++count)
                {
                    iris::Global_variable_declaration const& constant = *std::get<iris::Global_variable_declaration const*>(declaration->data);
                    std::span<iris::Expression const> const expressions = constant.initial_value.expressions;
                    if (count == maximum_constants || constant.global_type != iris::Global_variable_type::Constant || expressions.empty())
                        return std::nullopt;

                    std::size_t index = 0;
                    if (std::holds_alternative<iris::Instance_call_expression>(expressions[index].data))
                        index = std::get<iris::Instance_call_expression>(expressions[index].data).left_hand_side.expression_index;

                    std::pmr::string const module_name = declaration->module_name;
                    iris::Expression const& value = expressions[index];
                    if (std::holds_alternative<iris::Variable_expression>(value.data))
                    {
                        declaration = find_underlying_declaration(m_declaration_database, module_name, std::get<iris::Variable_expression>(value.data).name);
                    }
                    else if (std::holds_alternative<iris::Access_expression>(value.data))
                    {
                        iris::Access_expression const& access_expression = std::get<iris::Access_expression>(value.data);
                        iris::Expression const& base = expressions[access_expression.expression.expression_index];
                        if (!std::holds_alternative<iris::Variable_expression>(base.data))
                            return std::nullopt;

                        declaration = find_underlying_declaration_using_import_alias(
                            m_declaration_database,
                            module_name,
                            std::get<iris::Variable_expression>(base.data).name,
                            access_expression.member_name
                        );
                    }
                    else
                    {
                        return std::nullopt;
                    }
                }

                return declaration;
            }

            // Null when the callee is a function pointer or a lambda.
            iris::Function_declaration const* find_callee_declaration(
                Statement_context& context,
                Scope const& scope,
                iris::Call_expression const& call_expression,
                std::size_t const argument_count,
                bool* const is_take = nullptr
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

                if (declaration.has_value())
                    declaration = find_constant_function(declaration.value());

                if (!declaration.has_value())
                    return nullptr;

                if (std::holds_alternative<iris::Function_declaration const*>(declaration->data))
                    return std::get<iris::Function_declaration const*>(declaration->data);

                if (!std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                    return nullptr;

                if (is_take != nullptr)
                    *is_take = declaration->module_name == "iris.memory" && std::get<iris::Function_constructor const*>(declaration->data)->name == "take";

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
                bool is_take = false;
                iris::Function_declaration const* const declaration = find_callee_declaration(context, scope, call_expression, arguments.size(), &is_take);

                if (declaration == nullptr)
                    return get_indirect_call_value(context, scope, index, callee_index, arguments);

                // Without a clause the result depends on the only pointer input. When there are more, the
                // clause is missing, and the result may point into any of them.
                iris::Function_dependency const* const dependency = find_result_dependency(*declaration);

                // A C function without a dependency is trusted.
                if (dependency == nullptr && declaration->lifetime_checking == iris::Lifetime_checking::Trusted)
                    return add_returned_memory(g_other_node);

                if (std::optional<iris::Type_reference> const type = get_type(context, scope, index); dependency == nullptr && type.has_value() && !m_pointer_types.may_borrow(type.value()))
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
                        value = combine(value, is_indirection ? load(argument_value, is_take ? Constraint_kind::Take : Constraint_kind::Load_allocated) : borrow_argument(context, scope, index, argument, argument_value));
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
                for (Call_store const& store : get_call_stores(context, scope, index))
                    store_through_pointer(store.pointer, store.value, scope, context.get_expression(index).source_range);
            }

            struct Call_store
            {
                Argument output;
                Node pointer = g_empty_node;
                Node value = g_empty_node;
            };

            std::vector<Call_store> get_call_stores(Statement_context& context, Scope& scope, std::size_t const index)
            {
                std::vector<Call_store> stores;
                iris::Expression const& expression = context.get_expression(index);
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

                std::vector<Argument> const arguments = get_arguments(context, scope, call_expression);
                iris::Function_declaration const* const declaration = find_callee_declaration(context, scope, call_expression, arguments.size());
                if (declaration == nullptr)
                    return stores;

                m_needs_order |= !m_tracks_invalidation && !declaration->invalidations.empty();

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
                    if (pointer == g_empty_node)
                        continue;

                    auto const output_location = std::find(declaration->input_parameter_names.begin(), declaration->input_parameter_names.end(), dependency.output_parameter_name);
                    std::size_t const output_index = static_cast<std::size_t>(std::distance(declaration->input_parameter_names.begin(), output_location));
                    stores.push_back({ .output = arguments[output_index], .pointer = pointer, .value = value });
                }
                return stores;
            }

            // The result of a function pointer or a lambda may point into any argument, and into what the
            // lambda captured.
            Node get_indirect_call_value(Statement_context& context, Scope& scope, std::size_t const call_index, std::size_t const callee_index, std::span<Argument const> const arguments)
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
                        value = combine(value, borrow_argument(context, scope, call_index, arguments[argument_index], get_argument_value(context, scope, arguments[argument_index], parameter_type)));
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
                        m_needs_order |= !m_tracks_invalidation && has_tagged_union(context, scope, destination);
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
                    else if (is_move(expression))
                    {
                        m_needs_order = true;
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
                m_deferred.emplace_back();

                bool const is_end_of_function = m_is_end_of_function;
                for (iris::Statement const& statement : statements)
                {
                    m_is_end_of_function = is_end_of_function && &statement == &statements.back();
                    walk_statement(statement, scope);
                }
                m_is_end_of_function = is_end_of_function;

                run_deferred_statements(m_deferred.size() - 1);
                leave_variables(variable_count, scope, std::nullopt);
                m_deferred.pop_back();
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

                bool const is_deferred = m_tracks_invalidation && std::holds_alternative<iris::Defer_expression>(statement.expressions[0].data);
                if (!is_deferred)
                {
                    walk_root_expression(context, scope, root, is_compile_time);
                    return;
                }

                // It runs when the scope ends, so only its blocks are recorded here.
                std::uint32_t const previous_block = m_current_block;
                std::uint32_t const first_block = create_flow_block();
                m_current_block = first_block;
                walk_root_expression(context, scope, root, is_compile_time);
                if (!m_deferred.empty())
                    m_deferred.back().push_back({ .first = first_block, .end = static_cast<std::uint32_t>(m_flow_blocks.size()), .last_block = m_current_block });
                m_current_block = previous_block;
            }

            void walk_root_expression(Statement_context& context, Scope& scope, std::size_t const root, bool const is_compile_time)
            {
                iris::Statement const& statement = context.statement;
                iris::Expression const& expression = statement.expressions[root];

                // What comes after the body of a loop is the next iteration.
                bool const was_end_of_function = m_is_end_of_function;
                m_is_end_of_function = was_end_of_function && (
                    std::holds_alternative<iris::Block_expression>(expression.data) ||
                    std::holds_alternative<iris::If_expression>(expression.data) ||
                    std::holds_alternative<iris::Switch_expression>(expression.data)
                );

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
                    std::uint32_t const after_block = create_flow_block();
                    for (iris::Condition_statement_pair const& pair : std::get<iris::If_expression>(expression.data).series)
                    {
                        if (pair.condition.has_value())
                        {
                            bool const is_end_of_function = m_is_end_of_function;
                            walk_statement(pair.condition.value(), scope);
                            m_is_end_of_function = is_end_of_function;
                        }

                        std::uint32_t const condition_block = m_current_block;
                        m_current_block = create_flow_block({ &condition_block, 1 });
                        walk_statements(pair.then_statements, scope);
                        add_flow_edge(m_current_block, after_block);

                        // Nothing leads to what comes after an `else`.
                        m_current_block = pair.condition.has_value() ? create_flow_block({ &condition_block, 1 }) : create_flow_block();
                    }
                    add_flow_edge(m_current_block, after_block);
                    m_current_block = after_block;
                }
                else if (std::holds_alternative<iris::While_loop_expression>(expression.data))
                {
                    iris::While_loop_expression const& while_loop_expression = std::get<iris::While_loop_expression>(expression.data);
                    std::uint32_t const loop_block = create_flow_block({ &m_current_block, 1 });
                    m_current_block = loop_block;
                    walk_statement(while_loop_expression.condition, scope);
                    walk_loop_body(while_loop_expression.then_statements, scope, loop_block);
                }
                else if (std::holds_alternative<iris::Switch_expression>(expression.data))
                {
                    iris::Switch_expression const& switch_expression = std::get<iris::Switch_expression>(expression.data);
                    record_expression(context, scope, switch_expression.value.expression_index);

                    std::uint32_t const value_block = m_current_block;
                    std::uint32_t const after_block = create_flow_block();
                    m_breakables.push_back({ .break_block = after_block, .continue_block = std::nullopt, .deferred_count = m_deferred.size(), .variable_count = m_scope_variables.size() });

                    bool has_default = false;
                    m_current_block = create_flow_block();
                    for (iris::Switch_case_expression_pair const& pair : switch_expression.cases)
                    {
                        has_default |= !pair.case_value.has_value();

                        // A case that does not end with `break` goes on with the next one.
                        std::array<std::uint32_t, 2> const predecessors{ value_block, m_current_block };
                        m_current_block = create_flow_block(predecessors);

                        std::size_t const variable_count = scope.variables.size();
                        if (pair.binding_name.has_value())
                            declare_switch_case_binding(context, scope, switch_expression, pair);
                        walk_statements(pair.statements, scope);
                        if (scope.variables.size() > variable_count)
                        {
                            leave_variables(variable_count, scope, std::nullopt);
                            leave_scope(scope, variable_count, scope.pipelines.size());
                        }
                    }
                    add_flow_edge(m_current_block, after_block);

                    // An enum can have a number that is not one of its values, for example one that C code gave it.
                    // No case runs for it, and the function aborts if it ends there.
                    // With a tagged union it aborts at once.
                    bool const is_tagged_union = find_switched_tagged_union(m_declaration_database, get_type(context, scope, switch_expression.value.expression_index)) != nullptr;
                    bool const aborts_without_case = is_tagged_union || (m_is_end_of_function && is_enum(context, scope, switch_expression.value.expression_index));
                    if (!has_default && !aborts_without_case)
                        add_flow_edge(value_block, after_block);

                    m_breakables.pop_back();
                    m_current_block = after_block;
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
                    record_expression(context, scope, declaration.right_hand_side.expression_index);
                    std::optional<iris::Type_reference> const type = get_type(context, scope, declaration.right_hand_side.expression_index);
                    declare_variable(context, scope, declaration.name, declaration.is_mutable, declaration.right_hand_side.expression_index, type, expression.source_range);
                }
                else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
                {
                    iris::Variable_declaration_with_type_expression const& declaration = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                    record_expression(context, scope, declaration.right_hand_side.expression_index);
                    std::optional<iris::Type_reference> const type = get_variable_declaration_with_type_expression_type(statement, declaration);
                    declare_variable(context, scope, declaration.name, declaration.is_mutable, declaration.right_hand_side.expression_index, type, expression.source_range);
                }
                else
                {
                    record_expression(context, scope, root);

                    bool const is_new_value = std::holds_alternative<iris::Call_expression>(expression.data) || std::holds_alternative<iris::Access_expression>(expression.data);
                    if (is_new_value && !scope.is_unsafe && has_owned_memory(context, root))
                    {
                        std::optional<iris::Type_reference> const type = get_type(context, scope, root);
                        if (type.has_value() && m_pointer_types.is_owned(type.value()))
                            add_diagnostic({ .source_range = expression.source_range }, "This call returns memory that the caller owns, and nothing stores it, so it is never freed.");
                    }
                }
            }

            // `radius` in `case Shape.circle as radius:`, which is a copy of the member, or a pointer to it.
            void declare_switch_case_binding(
                Statement_context& context,
                Scope& scope,
                iris::Switch_expression const& switch_expression,
                iris::Switch_case_expression_pair const& pair
            )
            {
                std::size_t const value_index = switch_expression.value.expression_index;
                std::optional<iris::Type_reference> const type = get_switch_case_binding_type(m_declaration_database, context.statement, switch_expression, pair, get_type(context, scope, value_index));
                if (!type.has_value())
                    return;

                std::optional<iris::Type_reference> const& value_type = get_type(context, scope, value_index);
                std::string_view const member_name = get_switch_case_member_name(context.statement, pair).value();
                bool const is_pointer_to_member = is_non_void_pointer(value_type.value());

                Node value = g_empty_node;
                if (is_pointer_to_member)
                {
                    value = select_field(get_value(context, scope, value_index), member_name, value_type);
                }
                else if (m_pointer_types.holds_pointer(type.value()))
                {
                    std::optional<std::uint32_t> const variable = m_tracks_invalidation ? find_expression_variable(context, scope, value_index) : std::nullopt;
                    value = variable.has_value() ? read_variable(variable.value(), get_field(member_name)) : get_value(context, scope, value_index);
                }

                scope.variables.push_back(create_variable(pair.binding_name.value(), type.value(), false, false, pair.binding_source_position));
                add_local_variables(scope);
                add_copy(m_variables[m_scope_variables.back()].contents, value);
                add_flow_event({ .kind = Flow_event_kind::Assign, .variable = m_scope_variables.back(), .value = value }, scope);

                if (!is_pointer_to_member && !is_place(context.statement, value_index))
                {
                    std::optional<iris::Source_range> source_range;
                    if (pair.binding_source_position.has_value())
                    {
                        iris::Source_position const start = pair.binding_source_position.value();
                        source_range = iris::Source_range{ .start = start, .end = { start.line, start.column + static_cast<std::uint32_t>(pair.binding_name->size()) } };
                    }
                    own_memory(m_scope_variables.back(), scope, source_range);
                }
            }

            // Walks the body of a loop. The current block decides whether the loop goes on.
            void walk_loop_body(std::span<iris::Statement const> const statements, Scope& scope, std::uint32_t const loop_block)
            {
                std::uint32_t const condition_block = m_current_block;
                std::uint32_t const after_block = create_flow_block({ &condition_block, 1 });
                m_breakables.push_back({ .break_block = after_block, .continue_block = loop_block, .deferred_count = m_deferred.size(), .variable_count = m_scope_variables.size() });

                m_current_block = create_flow_block({ &condition_block, 1 });
                walk_statements(statements, scope);
                add_flow_edge(m_current_block, loop_block);

                m_breakables.pop_back();
                m_current_block = after_block;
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
                add_flow_event({ .kind = Flow_event_kind::Assign, .variable = m_scope_variables.back(), .value = value }, scope);
                if (has_owned_memory(context, value_index))
                    own_memory(m_scope_variables.back(), scope, source_range);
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

                record_expression(context, scope, for_loop_expression.range_begin.expression_index);
                std::uint32_t const loop_block = create_flow_block({ &m_current_block, 1 });
                m_current_block = loop_block;
                if (for_loop_expression.step_by.has_value())
                    record_expression(context, scope, for_loop_expression.step_by->expression_index);
                walk_statement(for_loop_expression.range_end, scope);
                walk_loop_body(for_loop_expression.then_statements, scope, loop_block);

                m_depth -= 1;
                leave_scope(scope, variable_count, scope.pipelines.size());
            }

            void walk_for_each(Statement_context& context, Scope& scope, iris::For_each_expression const& for_each_expression)
            {
                std::size_t const variable_count = scope.variables.size();
                m_depth += 1;

                iris::Expression const& range_expression = context.get_expression(for_each_expression.range_expression.expression_index);
                iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(scope, context.statement, range_expression);

                record_expression(context, scope, for_each_expression.range_expression.expression_index);
                std::uint32_t const loop_block = create_flow_block({ &m_current_block, 1 });
                if (pipeline != nullptr)
                {
                    std::span<iris::Expression_index const> const inputs = std::get<iris::Call_expression>(range_expression.data).arguments;
                    Pipeline_variables const variables = consume_pipeline(context, scope, *pipeline, inputs);

                    // Every iteration reads the next element of the inputs.
                    if (m_tracks_invalidation)
                    {
                        Node value = g_empty_node;
                        for (iris::Expression_index const input : inputs)
                            value = combine(value, get_value(context, scope, input.expression_index));

                        std::uint32_t const range = add_temporary("The range of this loop");
                        m_flow_blocks[m_current_block].events.push_back({ .kind = Flow_event_kind::Assign, .variable = range, .value = value });
                        m_flow_blocks[loop_block].events.push_back({ .kind = Flow_event_kind::Use, .variable = range, .is_unsafe = scope.is_unsafe, .source_range = range_expression.source_range });
                    }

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

                        if (m_tracks_invalidation && m_variables[variable].contents != g_empty_node)
                            m_flow_blocks[loop_block].events.push_back({ .kind = Flow_event_kind::Assign, .variable = variable, .value = m_variables[variable].contents });
                    }
                }

                m_current_block = loop_block;
                walk_loop_body(for_each_expression.then_statements, scope, loop_block);

                m_depth -= 1;
                leave_scope(scope, variable_count, scope.pipelines.size());
            }

            // ---- Recording what happens in order ----

            std::uint32_t create_flow_block(std::span<std::uint32_t const> const predecessors = {})
            {
                if (!m_tracks_invalidation)
                    return 0;

                m_flow_blocks.emplace_back();
                std::uint32_t const block = static_cast<std::uint32_t>(m_flow_blocks.size() - 1);
                for (std::uint32_t const predecessor : predecessors)
                    add_flow_edge(predecessor, block);
                return block;
            }

            void add_flow_edge(std::uint32_t const from, std::uint32_t const to)
            {
                if (m_tracks_invalidation)
                    m_flow_blocks[from].successors.push_back(to);
            }

            void add_flow_event(Flow_event event, Scope const& scope)
            {
                if (!m_tracks_invalidation)
                    return;

                event.is_unsafe = scope.is_unsafe;
                m_flow_blocks[m_current_block].events.push_back(std::move(event));
            }

            // Runs the deferred statements of the scopes that are left, the last ones first.
            void run_deferred_statements(std::size_t const first_scope)
            {
                for (std::size_t scope_index = m_deferred.size(); scope_index > first_scope; --scope_index)
                {
                    std::vector<Deferred_blocks> const& deferred_statements = m_deferred[scope_index - 1];
                    for (auto deferred = deferred_statements.rbegin(); deferred != deferred_statements.rend(); ++deferred)
                    {
                        std::uint32_t const offset = static_cast<std::uint32_t>(m_flow_blocks.size()) - deferred->first;
                        for (std::uint32_t index = deferred->first; index < deferred->end; ++index)
                        {
                            Flow_block block = m_flow_blocks[index];
                            for (std::uint32_t& successor : block.successors)
                            {
                                if (successor >= deferred->first && successor < deferred->end)
                                    successor += offset;
                            }
                            m_flow_blocks.push_back(std::move(block));
                        }

                        add_flow_edge(m_current_block, deferred->first + offset);
                        m_current_block = deferred->last_block + offset;
                    }
                }
            }

            // Computes a value that may have been computed before, without reporting anything in it twice.
            template <typename Function_t>
            Node compute_quietly(Function_t const& compute)
            {
                std::size_t const sink_count = m_sinks.size();
                std::size_t const diagnostic_count = m_diagnostics.size();
                Node const value = compute();
                m_sinks.erase(m_sinks.begin() + sink_count, m_sinks.end());
                m_diagnostics.erase(m_diagnostics.begin() + diagnostic_count, m_diagnostics.end());
                return value;
            }

            static bool is_move(iris::Expression const& expression)
            {
                return std::holds_alternative<iris::Unary_expression>(expression.data) && std::get<iris::Unary_expression>(expression.data).operation == iris::Unary_operation::Move;
            }

            static bool contains_move(iris::Statement const& statement)
            {
                return visit_expressions(statement, [](iris::Expression const& expression, iris::Statement const&) -> bool { return is_move(expression); });
            }

            // The variable that the expression names, or nothing when it is something else.
            std::optional<std::uint32_t> find_expression_variable(Statement_context const& context, Scope const& scope, std::size_t const index) const
            {
                iris::Expression const& expression = context.get_expression(index);
                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return find_expression_variable(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);
                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                    return find_variable(scope, std::get<iris::Variable_expression>(expression.data).name);
                return std::nullopt;
            }

            void record_use(std::uint32_t const variable, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                add_flow_event({ .kind = Flow_event_kind::Use, .variable = variable, .source_range = source_range }, scope);
            }

            void record_touch(std::optional<std::uint32_t> const variable, Scope const& scope, std::optional<iris::Source_range> const& source_range)
            {
                if (variable.has_value())
                    add_flow_event({ .kind = Flow_event_kind::Touch, .variable = variable.value(), .source_range = source_range }, scope);
            }

            // When one operand is moved, the one that receives it may free it while another operand still borrows
            // from it: `f(slice, move owner)`. So each operand that holds a pointer is read again after the last
            // one was evaluated. Returns the temporary to read.
            std::optional<std::uint32_t> keep_operand(Statement_context& context, Scope& scope, std::size_t const index, Node const value)
            {
                if (value == g_empty_node || is_move(context.get_expression(index)))
                    return std::nullopt;

                std::uint32_t const temporary = add_temporary("This value");
                add_flow_event({ .kind = Flow_event_kind::Assign, .variable = temporary, .value = value }, scope);
                return temporary;
            }

            // The place that the expression names, or nothing when it does not start at a variable.
            std::optional<Place> find_place(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                auto const add_steps = [&](iris::Expression_index const base, std::initializer_list<std::string> const steps) -> std::optional<Place>
                {
                    std::optional<Place> place = find_place(context, scope, base.expression_index);
                    if (place.has_value())
                        place->steps.insert(place->steps.end(), steps.begin(), steps.end());
                    return place;
                };

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = find_expression_variable(context, scope, index);
                    return variable.has_value() ? std::optional<Place>{ Place{ .root = variable } } : std::nullopt;
                }

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return find_place(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_expression>(expression.data))
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
                    return add_steps(access_expression.expression, { std::format(".{}", std::string_view{access_expression.member_name}) });
                }

                if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                {
                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
                    return add_steps(access_expression.expression, { "*", std::format(".{}", std::string_view{access_expression.member_name}) });
                }

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    iris::Expression_index const base = std::get<iris::Access_array_expression>(expression.data).expression;
                    return add_steps(base, { is_array(get_type(context, scope, base.expression_index)) ? "@" : "#" });
                }

                if (std::holds_alternative<iris::Unary_expression>(expression.data))
                {
                    iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
                    if (unary_expression.operation == iris::Unary_operation::Indirection)
                        return add_steps(unary_expression.expression, { "*" });
                }

                return std::nullopt;
            }

            // The place that a function stores to when it stores where the argument points.
            std::optional<Place> find_argument_place(Statement_context& context, Scope const& scope, Argument const& argument)
            {
                iris::Expression const& expression = context.get_expression(argument.index);

                std::optional<Place> place;
                if (argument.take_address_of)
                    place = find_place(context, scope, argument.index);
                else if (std::holds_alternative<iris::Unary_expression>(expression.data) && std::get<iris::Unary_expression>(expression.data).operation == iris::Unary_operation::Address_of)
                    place = find_place(context, scope, std::get<iris::Unary_expression>(expression.data).expression.expression_index);
                else if (place = find_place(context, scope, argument.index); place.has_value())
                    place->steps.push_back(is_view(get_type(context, scope, argument.index)) ? "#" : "*");

                if (place.has_value())
                    place->steps.push_back("?");
                return place;
            }

            // The pointer that a store to the place writes through, as in store_in_place. Empty when the place is
            // in a variable.
            Node find_store_pointer(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                    return g_empty_node;

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return find_store_pointer(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_expression>(expression.data))
                    return find_store_pointer(context, scope, std::get<iris::Access_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    std::size_t const base = std::get<iris::Access_array_expression>(expression.data).expression.expression_index;
                    if (is_array(get_type(context, scope, base)))
                        return find_store_pointer(context, scope, base);
                }

                return get_address(context, scope, index);
            }

            void record_place_store(
                std::optional<Place> place,
                Node const pointer,
                Node const value,
                std::optional<std::uint32_t> const source_variable,
                Scope const& scope,
                std::optional<iris::Source_range> const& source_range
            )
            {
                if (!m_tracks_invalidation || (!place.has_value() && pointer == g_empty_node))
                    return;

                m_place_stores.push_back(
                    {
                        .place = std::move(place).value_or(Place{}),
                        .pointer = pointer,
                        .value = value,
                        .source_variable = source_variable,
                        .variable = add_temporary("A stored value"),
                        .renamed_variable = add_temporary("A stored value"),
                        .is_unsafe = scope.is_unsafe,
                        .source_range = source_range,
                    }
                );
                add_flow_event({ .kind = Flow_event_kind::Store_in_place, .call = static_cast<std::uint32_t>(m_place_stores.size() - 1) }, scope);
            }

            void record_place_read(Statement_context& context, Scope& scope, std::size_t const index)
            {
                std::optional<Place> place = find_place(context, scope, index);
                bool const is_behind_pointer = place.has_value() && std::any_of(place->steps.begin(), place->steps.end(), is_pointer_step);
                if (!is_behind_pointer)
                    return;

                m_place_reads.push_back({ .place = std::move(place.value()), .holds_pointer = holds_pointer(context, scope, index) });
                add_flow_event({ .kind = Flow_event_kind::Read_place, .call = static_cast<std::uint32_t>(m_place_reads.size() - 1), .source_range = context.get_expression(index).source_range }, scope);
            }

            // The variable whose value on each path is what the expression holds. An owner is left out, since
            // what it holds is borrowed from the owner itself, and so is anything that is not just a pointer.
            std::optional<std::uint32_t> find_source_variable(Statement_context& context, Scope const& scope, std::size_t const index)
            {
                std::optional<std::uint32_t> const variable = find_expression_variable(context, scope, index);
                if (!variable.has_value() || m_variables[variable.value()].owner_kind != Owner_kind::None)
                    return std::nullopt;

                std::optional<iris::Type_reference> const type = get_underlying(m_variables[variable.value()].type);
                return type.has_value() && (is_pointer(type.value()) || is_view(type)) ? variable : std::nullopt;
            }

            // Records an expression that names a place without reading the pointers in it, such as the left side
            // of an assignment. Returns the variable that the place is in, if it is not behind a pointer.
            std::optional<std::uint32_t> record_place(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                    return find_expression_variable(context, scope, index);

                if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                    return record_place(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

                if (std::holds_alternative<iris::Access_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = record_place(context, scope, std::get<iris::Access_expression>(expression.data).expression.expression_index);
                    record_touch(variable, scope, expression.source_range);
                    return variable;
                }

                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(expression.data);
                    if (is_array(get_type(context, scope, access_expression.expression.expression_index)))
                    {
                        std::optional<std::uint32_t> const variable = record_place(context, scope, access_expression.expression.expression_index);
                        record_expression(context, scope, access_expression.index.expression_index);
                        record_touch(variable, scope, expression.source_range);
                        return variable;
                    }
                }

                // Writing through a pointer reads the pointer.
                if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    record_expression(context, scope, std::get<iris::Access_array_expression>(expression.data).expression.expression_index);
                    record_expression(context, scope, std::get<iris::Access_array_expression>(expression.data).index.expression_index);
                }
                else
                {
                    record_expression(context, scope, index, false);
                }
                return std::nullopt;
            }

            void record_statement_expression(iris::Statement const& statement, Scope& scope)
            {
                if (statement.expressions.empty())
                    return;

                Statement_context context{statement};
                record_expression(context, scope, 0);
            }

            // Records what an expression reads, assigns and calls, in the order that it is evaluated.
            // `is_read` is not set when only the address of the expression is used, or when the place around it was
            // recorded as read.
            void record_expression(Statement_context& context, Scope& scope, std::size_t const index, bool const is_read = true)
            {
                if (!m_tracks_invalidation || index >= context.statement.expressions.size())
                    return;

                iris::Expression const& expression = context.get_expression(index);
                auto const record = [&](iris::Expression_index const child) -> void { record_expression(context, scope, child.expression_index); };

                if (std::holds_alternative<iris::Variable_expression>(expression.data))
                {
                    std::optional<std::uint32_t> const variable = find_expression_variable(context, scope, index);
                    if (variable.has_value())
                        record_use(variable.value(), scope, expression.source_range);
                }
                else if (std::holds_alternative<iris::Access_expression>(expression.data))
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
                    // `view.length` does not read where `view` points.
                    if (!is_module_alias(context, scope, access_expression.expression.expression_index) && !holds_pointer(context, scope, index))
                    {
                        record_touch(record_place(context, scope, access_expression.expression.expression_index), scope, expression.source_range);
                    }
                    else
                    {
                        if (is_read)
                            record_place_read(context, scope, index);
                        record_expression(context, scope, access_expression.expression.expression_index, false);
                    }
                }
                else if (std::holds_alternative<iris::Access_array_expression>(expression.data))
                {
                    iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(expression.data);
                    bool const is_array_element = is_array(get_type(context, scope, access_expression.expression.expression_index));
                    if (!holds_pointer(context, scope, index) && is_array_element)
                    {
                        record_touch(record_place(context, scope, access_expression.expression.expression_index), scope, expression.source_range);
                    }
                    else
                    {
                        if (is_read)
                            record_place_read(context, scope, index);
                        record_expression(context, scope, access_expression.expression.expression_index, !is_read && !is_array_element);
                    }
                    record(access_expression.index);
                }
                else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                {
                    if (is_read)
                        record_place_read(context, scope, index);
                    record_expression(context, scope, std::get<iris::Dereference_and_access_expression>(expression.data).expression.expression_index, !is_read);
                }
                else if (std::holds_alternative<iris::Assignment_expression>(expression.data))
                {
                    record_assignment(context, scope, std::get<iris::Assignment_expression>(expression.data));
                }
                else if (std::holds_alternative<iris::Call_expression>(expression.data))
                {
                    record_call(context, scope, index);
                }
                else if (std::holds_alternative<iris::Unary_expression>(expression.data))
                {
                    iris::Expression_index const operand = std::get<iris::Unary_expression>(expression.data).expression;
                    iris::Unary_operation const operation = std::get<iris::Unary_expression>(expression.data).operation;
                    if (operation == iris::Unary_operation::Indirection && is_read)
                        record_place_read(context, scope, index);
                    bool const is_operand_read = operation == iris::Unary_operation::Indirection ? !is_read : operation != iris::Unary_operation::Address_of;
                    record_expression(context, scope, operand.expression_index, is_operand_read);

                    std::optional<std::uint32_t> const variable = is_move(expression) ? find_expression_variable(context, scope, operand.expression_index) : std::nullopt;
                    if (variable.has_value())
                    {
                        m_moves.push_back({ .variable = variable.value(), .source_range = expression.source_range, .operand_source_range = context.get_expression(operand.expression_index).source_range });
                        add_flow_event({ .kind = Flow_event_kind::Move, .variable = variable.value(), .call = static_cast<std::uint32_t>(m_moves.size() - 1) }, scope);
                    }
                }
                else if (std::holds_alternative<iris::Binary_expression>(expression.data))
                {
                    record(std::get<iris::Binary_expression>(expression.data).left_hand_side);
                    record(std::get<iris::Binary_expression>(expression.data).right_hand_side);
                }
                else if (std::holds_alternative<iris::Range_expression>(expression.data))
                {
                    record(std::get<iris::Range_expression>(expression.data).begin);
                    record(std::get<iris::Range_expression>(expression.data).end);
                }
                else if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
                {
                    record_expression(context, scope, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index, is_read);
                }
                else if (std::holds_alternative<iris::Cast_expression>(expression.data))
                {
                    record(std::get<iris::Cast_expression>(expression.data).source);
                }
                else if (std::holds_alternative<iris::Compile_time_expression>(expression.data))
                {
                    record(std::get<iris::Compile_time_expression>(expression.data).expression);
                }
                else if (std::holds_alternative<iris::Assert_expression>(expression.data))
                {
                    record_statement_expression(std::get<iris::Assert_expression>(expression.data).statement, scope);
                }
                else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
                {
                    std::vector<iris::Expression_index> values;
                    for (iris::Instantiate_member_value_pair const& member : std::get<iris::Instantiate_expression>(expression.data).members)
                        values.push_back(member.value);

                    bool const has_move = contains_move(context.statement);
                    std::vector<std::pair<std::uint32_t, std::size_t>> operands;
                    for (iris::Expression_index const value : values)
                    {
                        record(value);
                        std::optional<std::uint32_t> const operand = has_move ? keep_operand(context, scope, value.expression_index, compute_quietly([&]() -> Node { return get_value(context, scope, value.expression_index); })) : std::nullopt;
                        if (operand.has_value())
                            operands.push_back({ operand.value(), value.expression_index });
                    }
                    for (auto const& [operand, value_index] : operands)
                        record_use(operand, scope, context.get_expression(value_index).source_range);
                }
                else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
                {
                    for (iris::Statement const& element : std::get<iris::Constant_array_expression>(expression.data).array_data)
                        record_statement_expression(element, scope);
                }
                else if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
                {
                    iris::Ternary_condition_expression const& ternary = std::get<iris::Ternary_condition_expression>(expression.data);
                    record(ternary.condition);

                    std::uint32_t const condition_block = m_current_block;
                    m_current_block = create_flow_block({ &condition_block, 1 });
                    record_statement_expression(ternary.then_statement, scope);
                    std::uint32_t const then_block = m_current_block;
                    m_current_block = create_flow_block({ &condition_block, 1 });
                    record_statement_expression(ternary.else_statement, scope);

                    std::array<std::uint32_t, 2> const predecessors{ then_block, m_current_block };
                    m_current_block = create_flow_block(predecessors);
                }
                else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
                {
                    for (std::pmr::string const& capture : get_lambda_captures(std::get<iris::Lambda_expression>(expression.data), scope))
                    {
                        std::optional<std::uint32_t> const variable = find_variable(scope, capture);
                        if (variable.has_value())
                            record_use(variable.value(), scope, expression.source_range);
                    }
                }
                else if (std::holds_alternative<iris::Return_expression>(expression.data))
                {
                    record_return(context, scope, index);
                }
                else if (std::holds_alternative<iris::Break_expression>(expression.data))
                {
                    std::size_t const count = std::max<std::size_t>(std::get<iris::Break_expression>(expression.data).loop_count, 1);
                    if (count <= m_breakables.size())
                    {
                        Breakable const breakable = m_breakables[m_breakables.size() - count];
                        run_deferred_statements(breakable.deferred_count);
                        leave_variables(breakable.variable_count, scope, expression.source_range);
                        add_flow_edge(m_current_block, breakable.break_block);
                    }
                    m_current_block = create_flow_block();
                }
                else if (std::holds_alternative<iris::Continue_expression>(expression.data))
                {
                    auto const breakable = std::find_if(m_breakables.rbegin(), m_breakables.rend(), [](Breakable const& value) -> bool { return value.continue_block.has_value(); });
                    if (breakable != m_breakables.rend())
                    {
                        run_deferred_statements(breakable->deferred_count);
                        leave_variables(breakable->variable_count, scope, expression.source_range);
                        add_flow_edge(m_current_block, breakable->continue_block.value());
                    }
                    m_current_block = create_flow_block();
                }
            }

            void record_assignment(Statement_context& context, Scope& scope, iris::Assignment_expression const& assignment)
            {
                std::size_t const destination = assignment.left_hand_side.expression_index;

                // `p += 1` also reads p, and leaves it pointing into what it pointed to.
                if (assignment.additional_operation.has_value())
                {
                    record_expression(context, scope, destination);
                    record_expression(context, scope, assignment.right_hand_side.expression_index);
                    return;
                }

                std::optional<std::uint32_t> const variable = record_place(context, scope, destination);
                record_expression(context, scope, assignment.right_hand_side.expression_index);
                if (!m_tracks_invalidation)
                    return;

                if (has_tagged_union(context, scope, destination))
                {
                    Node const address = compute_quietly([&]() -> Node { return get_address(context, scope, destination); });
                    m_tagged_union_assignments.push_back({ .address = address, .is_unsafe = scope.is_unsafe, .source_range = context.get_expression(destination).source_range });
                    add_flow_event({ .kind = Flow_event_kind::Replace_tagged_union, .call = static_cast<std::uint32_t>(m_tagged_union_assignments.size() - 1) }, scope);
                }

                if (!holds_pointer(context, scope, destination))
                    return;

                Node const value = compute_quietly([&]() -> Node { return get_converted_value(context, scope, assignment.right_hand_side.expression_index, get_type(context, scope, destination)); });
                bool const is_whole_variable = find_expression_variable(context, scope, destination).has_value();
                if (!is_whole_variable)
                {
                    Node const pointer = compute_quietly([&]() -> Node { return find_store_pointer(context, scope, destination); });
                    std::optional<std::uint32_t> const source_variable = find_source_variable(context, scope, assignment.right_hand_side.expression_index);
                    record_place_store(find_place(context, scope, destination), pointer, value, source_variable, scope, context.get_expression(destination).source_range);
                }
                if (!variable.has_value())
                    return;

                add_flow_event({ .kind = is_whole_variable ? Flow_event_kind::Assign : Flow_event_kind::Store, .variable = variable.value(), .value = value, .source_range = context.get_expression(destination).source_range }, scope);
                if (is_whole_variable && has_owned_memory(context, assignment.right_hand_side.expression_index))
                    own_memory(variable.value(), scope, context.get_expression(destination).source_range);
            }

            void record_return(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);
                iris::Return_expression const& return_expression = std::get<iris::Return_expression>(expression.data);
                if (return_expression.expression.has_value())
                    record_expression(context, scope, return_expression.expression->expression_index);

                // The deferred statements run after the value is computed.
                bool const has_deferred = std::any_of(m_deferred.begin(), m_deferred.end(), [](std::vector<Deferred_blocks> const& statements) -> bool { return !statements.empty(); });
                if (has_deferred)
                {
                    bool const checks_value = return_expression.expression.has_value() && m_return_type.has_value();
                    std::uint32_t const returned_value = checks_value ? add_temporary("The returned value") : 0;
                    if (checks_value)
                    {
                        Node const value = compute_quietly([&]() -> Node { return get_converted_value(context, scope, return_expression.expression->expression_index, m_return_type); });
                        add_flow_event({ .kind = Flow_event_kind::Assign, .variable = returned_value, .value = value }, scope);
                    }

                    run_deferred_statements(0);
                    if (checks_value)
                        record_use(returned_value, scope, expression.source_range);
                }
                leave_variables(0, scope, expression.source_range);
                add_flow_event({ .kind = Flow_event_kind::Exit, .source_range = expression.source_range }, scope);

                m_current_block = create_flow_block();
            }

            // The stages of a pipeline run where it is consumed, and read what is in scope where it is declared.
            void record_pipeline(Statement_context& context, Scope& scope, iris::Pipeline_expression const& pipeline, std::span<iris::Expression_index const> const inputs, std::optional<iris::Source_range> const& source_range)
            {
                for (iris::Expression_index const input : inputs)
                    record_expression(context, scope, input.expression_index);

                auto const is_pipeline_name = [&](std::string_view const name) -> bool
                {
                    return std::find(pipeline.input_parameter_names.begin(), pipeline.input_parameter_names.end(), name) != pipeline.input_parameter_names.end() ||
                        std::any_of(pipeline.stages.begin(), pipeline.stages.end(), [&](iris::Pipeline_stage const& stage) -> bool { return stage.binding_name.has_value() && stage.binding_name.value() == name; });
                };

                for (iris::Pipeline_stage const& stage : pipeline.stages)
                {
                    for (iris::Expression const& expression : stage.expression.expressions)
                    {
                        if (!std::holds_alternative<iris::Variable_expression>(expression.data))
                            continue;

                        std::pmr::string const& name = std::get<iris::Variable_expression>(expression.data).name;
                        std::optional<std::uint32_t> const variable = is_pipeline_name(name) ? std::nullopt : find_variable(scope, name);
                        if (variable.has_value())
                            record_use(variable.value(), scope, source_range);
                    }
                }
            }

            void record_call(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Expression const& expression = context.get_expression(index);
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

                if (std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(scope, context.statement, expression); sink_call.has_value())
                {
                    record_pipeline(context, scope, *sink_call->pipeline, sink_call->input_arguments, expression.source_range);
                    if (!sink_call->is_on_pipeline_name)
                    {
                        for (iris::Expression_index const argument : call_expression.arguments)
                            record_expression(context, scope, argument.expression_index);
                    }
                    return;
                }

                if (iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(scope, context.statement, expression); pipeline != nullptr)
                {
                    record_pipeline(context, scope, *pipeline, call_expression.arguments, expression.source_range);
                    return;
                }

                std::size_t callee_index = call_expression.expression.expression_index;
                bool const is_builtin = find_builtin_name(context, scope, callee_index).has_value();
                if (std::holds_alternative<iris::Instance_call_expression>(context.get_expression(callee_index).data))
                    callee_index = std::get<iris::Instance_call_expression>(context.get_expression(callee_index).data).left_hand_side.expression_index;

                iris::Expression const& callee = context.get_expression(callee_index);
                std::string function_name = "the call";
                std::optional<std::size_t> receiver;
                if (std::holds_alternative<iris::Variable_expression>(callee.data))
                {
                    function_name = std::format("'{}'", std::string_view{std::get<iris::Variable_expression>(callee.data).name});
                }
                else if (std::holds_alternative<iris::Access_expression>(callee.data))
                {
                    iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callee.data);
                    function_name = std::format("'{}'", std::string_view{access_expression.member_name});
                    receiver = access_expression.expression.expression_index;
                }
                else if (std::holds_alternative<iris::Dereference_and_access_expression>(callee.data))
                {
                    iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(callee.data);
                    function_name = std::format("'{}'", std::string_view{access_expression.member_name});
                    receiver = access_expression.expression.expression_index;
                }

                // A method reads its receiver. Otherwise the callee is a function, or a value that holds one.
                std::vector<Argument> const arguments = get_arguments(context, scope, call_expression);
                bool const is_method = receiver.has_value() && (is_builtin || arguments.size() > call_expression.arguments.size());
                record_expression(context, scope, is_method ? receiver.value() : callee_index);
                iris::Function_declaration const* const declaration = is_builtin ? nullptr : find_callee_declaration(context, scope, call_expression, arguments.size());

                bool const has_move = !is_builtin && contains_move(context.statement);
                std::vector<std::pair<std::uint32_t, std::size_t>> operands;
                std::size_t const receiver_count = arguments.size() - std::min(arguments.size(), call_expression.arguments.size());
                for (std::size_t argument_index = 0; argument_index < arguments.size(); ++argument_index)
                {
                    Argument const& argument = arguments[argument_index];
                    if (argument_index >= receiver_count)
                        record_expression(context, scope, argument.index);
                    if (!has_move)
                        continue;

                    std::optional<iris::Type_reference> parameter_type = std::nullopt;
                    if (declaration != nullptr && argument_index < declaration->type.input_parameter_types.size())
                        parameter_type = declaration->type.input_parameter_types[argument_index];

                    Node const value = compute_quietly([&]() -> Node { return get_argument_value(context, scope, argument, parameter_type); });
                    std::optional<std::uint32_t> const operand = keep_operand(context, scope, argument.index, value);
                    if (operand.has_value())
                        operands.push_back({ operand.value(), argument.index });
                }
                for (auto const& [operand, argument_index] : operands)
                    record_use(operand, scope, context.get_expression(argument_index).source_range);

                if (is_builtin)
                    record_builtin_store(context, scope, index);

                if (declaration == nullptr)
                    return;

                if (!declaration->invalidations.empty())
                    record_invalidations(context, scope, *declaration, arguments, std::move(function_name), expression.source_range);

                // What the function stores is still there after it invalidated what was there before.
                if (m_tracks_invalidation && !declaration->dependencies.empty())
                {
                    std::vector<Call_store> stores;
                    compute_quietly([&]() -> Node { stores = get_call_stores(context, scope, index); return g_empty_node; });
                    for (Call_store const& store : stores)
                        record_place_store(find_argument_place(context, scope, store.output), store.pointer, store.value, std::nullopt, scope, expression.source_range);
                }
            }

            // `table->names.push(name)`.
            void record_builtin_store(Statement_context& context, Scope& scope, std::size_t const index)
            {
                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(context.get_expression(index).data);
                std::size_t const callee_index = call_expression.expression.expression_index;
                if (!m_tracks_invalidation || call_expression.arguments.empty() || find_builtin_name(context, scope, callee_index) != "fixed_capacity_array_push")
                    return;

                iris::Expression const& callee = context.get_expression(callee_index);
                bool const is_through_pointer = std::holds_alternative<iris::Dereference_and_access_expression>(callee.data);
                if (!is_through_pointer && !std::holds_alternative<iris::Access_expression>(callee.data))
                    return;

                std::size_t const receiver = is_through_pointer ?
                    std::get<iris::Dereference_and_access_expression>(callee.data).expression.expression_index :
                    std::get<iris::Access_expression>(callee.data).expression.expression_index;
                std::size_t const argument = call_expression.arguments[0].expression_index;
                std::optional<iris::Type_reference> const type = get_type(context, scope, argument);
                if (!type.has_value() || !m_pointer_types.holds_pointer(type.value()))
                    return;

                Node const value = compute_quietly([&]() -> Node { return get_converted_value(context, scope, argument, type); });
                Node const pointer = compute_quietly([&]() -> Node { return is_through_pointer ? get_value(context, scope, receiver) : find_store_pointer(context, scope, receiver); });
                std::optional<Place> place = find_place(context, scope, receiver);
                if (place.has_value())
                {
                    if (is_through_pointer)
                        place->steps.push_back("*");
                    place->steps.push_back("@");
                }
                record_place_store(std::move(place), pointer, value, find_source_variable(context, scope, argument), scope, context.get_expression(argument).source_range);
            }

            void record_invalidations(
                Statement_context& context,
                Scope& scope,
                iris::Function_declaration const& declaration,
                std::span<Argument const> const arguments,
                std::string function_name,
                std::optional<iris::Source_range> const& source_range
            )
            {
                Invalidating_call call{ .function_name = std::move(function_name), .is_unsafe = scope.is_unsafe, .source_range = source_range };
                for (std::size_t argument_index = 0; argument_index < arguments.size() && argument_index < declaration.input_parameter_names.size(); ++argument_index)
                {
                    Argument const& argument = arguments[argument_index];
                    std::string_view const parameter_name = declaration.input_parameter_names[argument_index];
                    iris::Function_invalidation const* const invalidation = find_invalidation(declaration, parameter_name, true);

                    Flow_argument flow_argument
                    {
                        .value = compute_quietly([&]() -> Node { return get_argument_value(context, scope, argument, declaration.type.input_parameter_types[argument_index]); }),
                        .variable = argument.take_address_of ? std::nullopt : find_expression_variable(context, scope, argument.index),
                        .is_indirection = invalidation != nullptr && invalidation->is_indirection,
                        .is_stored_to = find_dependency(declaration, parameter_name, true) != nullptr,
                        .parameter_name = std::string{parameter_name},
                        .source_range = context.get_expression(argument.index).source_range,
                    };
                    if (flow_argument.value != g_empty_node)
                        (invalidation != nullptr ? call.invalidated : call.others).push_back(std::move(flow_argument));
                }

                m_invalidating_calls.push_back(std::move(call));
                add_flow_event({ .kind = Flow_event_kind::Invalidate, .call = static_cast<std::uint32_t>(m_invalidating_calls.size() - 1) }, scope);
            }

            // ---- Following what happens in order ----

            static bool is_parameter_origin(Origin const& origin)
            {
                return origin.kind == Origin_kind::Parameter || origin.kind == Origin_kind::Parameter_contents;
            }

            // ---- Values stored behind pointers ----

            static bool is_pointer_step(std::string_view const step)
            {
                return step == "*" || step == "#";
            }

            // Whether the caller can find what the function stored there.
            static bool is_visible_to_caller(Origin const& pointer)
            {
                return is_parameter_origin(pointer) && !pointer.is_allocated && !pointer.is_taken;
            }

            bool is_visible_to_caller(Place_store const& store) const
            {
                return std::any_of(m_nodes[store.pointer].begin(), m_nodes[store.pointer].end(), [](Origin const& pointer) -> bool { return is_visible_to_caller(pointer); });
            }

            // The steps that lead from `outer` to `inner`, or nothing when `inner` is not in it.
            static std::optional<std::span<std::string const>> find_inner_steps(Place const& outer, Place const& inner)
            {
                if (!outer.root.has_value() || outer.root != inner.root || outer.steps.size() > inner.steps.size() || !std::equal(outer.steps.begin(), outer.steps.end(), inner.steps.begin()))
                    return std::nullopt;
                return std::span<std::string const>{ inner.steps }.subspan(outer.steps.size());
            }

            // The name of the place now means another one, but the value is still where it was stored.
            static void rename_place(Place_store const& store, Flow_state& state)
            {
                auto const location = state.find(store.variable);
                if (location == state.end())
                    return;

                Flow_state renamed;
                renamed.emplace(store.renamed_variable, std::move(location->second));
                state.erase(location);
                merge(state, renamed);
            }

            void rename_places(std::uint32_t const root, Flow_state& state) const
            {
                for (Place_store const& store : m_place_stores)
                {
                    if (store.place.root == root)
                        rename_place(store, state);
                }
            }

            void store_in_place(std::uint32_t const store_index, Flow_state& state) const
            {
                Place_store const& store = m_place_stores[store_index];

                // Another element, or an unknown part, keeps what was stored there before.
                bool const replaces_value = store.place.root.has_value() && std::none_of(store.place.steps.begin(), store.place.steps.end(), [](std::string_view const step) -> bool { return step == "#" || step == "@" || step == "?"; });
                bool const is_part = !store.place.steps.empty() && store.place.steps.back() == "?";

                std::set<Node> values{ store.value };
                if (store.source_variable.has_value())
                {
                    auto const location = state.find(store.source_variable.value());
                    if (location != state.end() && !location->second.values.empty())
                        values = location->second.values;
                }

                for (Place_store const& other : m_place_stores)
                {
                    std::optional<std::span<std::string const>> const steps = is_part ? std::nullopt : find_inner_steps(store.place, other.place);
                    if (!steps.has_value())
                        continue;

                    if (std::any_of(steps->begin(), steps->end(), is_pointer_step))
                        rename_place(other, state);
                    else if (replaces_value)
                        state.erase(other.variable);
                }

                if (store.pointer != g_empty_node)
                    state[store.variable].values.insert(values.begin(), values.end());
            }

            // Whether the function invalidates the memory that the store writes to. Such a function takes care of
            // the pointers that are stored there.
            bool is_store_target(Place_store const& store, std::span<Origin const> const targets) const
            {
                return std::any_of(targets.begin(), targets.end(), [&](Origin const& target) -> bool
                {
                    return is_parameter_origin(target) && std::any_of(m_nodes[store.pointer].begin(), m_nodes[store.pointer].end(), [&](Origin const& pointer) -> bool
                    {
                        return is_visible_to_caller(pointer) && pointer.variable == target.variable && (target.field == 0 || target.field == pointer.field);
                    });
                });
            }

            // What the argument points to. Memory from an allocator is found by its own origin, so the allocator
            // is left out: invalidating the memory does not invalidate what else the allocator holds.
            std::vector<Origin> get_targets(Flow_argument const& argument, Flow_state const& state) const
            {
                std::vector<Origin> targets;
                for (Node const value : get_argument_values(argument, state))
                {
                    for (Origin const& origin : m_nodes[value])
                    {
                        if (origin.kind != Origin_kind::Other && !origin.is_allocated && !origin.is_taken)
                            targets.push_back(origin);
                    }
                }
                return targets;
            }

            // A variable has the values that were last assigned to it, not every one that it ever holds.
            static std::vector<Node> get_argument_values(Flow_argument const& argument, Flow_state const& state)
            {
                if (argument.variable.has_value())
                {
                    auto const location = state.find(argument.variable.value());
                    if (location != state.end() && !location->second.values.empty())
                        return { location->second.values.begin(), location->second.values.end() };
                }
                return { argument.value };
            }

            // Finds what a value was borrowed from among the targets of an invalidated input. A target with a name
            // is preferred, since it is part of the message. `variable` is the one that holds the value.
            std::optional<Origin> find_target(
                std::span<Node const> const values,
                std::span<Origin const> const targets,
                bool const is_indirection,
                std::optional<std::uint32_t> const variable
            ) const
            {
                std::optional<Origin> unnamed;
                for (Node const value : values)
                {
                    for (Origin const& origin : m_nodes[value])
                    {
                        if (origin.kind == Origin_kind::Other || origin.is_taken || (is_indirection && !origin.is_allocated))
                            continue;

                        // What a variable holds does not depend on the variable itself.
                        if (!is_parameter_origin(origin) && variable == origin.variable)
                            continue;

                        for (Origin const& target : targets)
                        {
                            bool const is_borrowed_from_target =
                                origin.variable == target.variable &&
                                is_parameter_origin(origin) == is_parameter_origin(target) &&
                                (origin.depth > target.depth || origin.last_union_depth >= get_union_depth(target.depth)) &&
                                (origin.field == target.field || origin.field == 0 || target.field == 0);
                            if (!is_borrowed_from_target)
                                continue;

                            if (!m_variables[target.variable].name.empty())
                                return target;
                            unnamed = target;
                        }
                    }
                }
                return unnamed;
            }

            void invalidate(std::uint32_t const call_index, Flow_state& state) const
            {
                Invalidating_call const& call = m_invalidating_calls[call_index];

                // Computed before anything dies, since the inputs may be variables.
                std::vector<std::vector<Origin>> targets;
                for (Flow_argument const& argument : call.invalidated)
                    targets.push_back(get_targets(argument, state));

                // The call may have freed the memory of an owner that it was given a pointer to.
                for (std::vector<Origin> const& call_targets : targets)
                {
                    for (Origin const& target : call_targets)
                    {
                        m_released_variables.insert(target.variable);
                        auto const location = state.find(target.variable);
                        if (location != state.end())
                            location->second.owned = std::nullopt;
                    }
                }

                std::set<std::uint32_t> kept_variables;
                for (Place_store const& store : m_place_stores)
                {
                    for (std::size_t index = 0; index < targets.size(); ++index)
                    {
                        if (call.invalidated[index].is_indirection || !is_store_target(store, targets[index]))
                            continue;

                        // A function that stores something there, such as `push`, keeps the rest. Others, such as
                        // `clear` and `take`, leave nothing.
                        if (call.invalidated[index].is_stored_to)
                        {
                            kept_variables.insert(store.variable);
                            kept_variables.insert(store.renamed_variable);
                        }
                        else
                        {
                            state.erase(store.variable);
                            state.erase(store.renamed_variable);
                        }
                    }
                }

                for (auto& [variable, variable_state] : state)
                {
                    if (variable_state.dead.has_value() || kept_variables.contains(variable))
                        continue;

                    std::vector<Node> const values{ variable_state.values.begin(), variable_state.values.end() };
                    for (std::size_t index = 0; index < targets.size() && !variable_state.dead.has_value(); ++index)
                    {
                        // The input itself stays valid.
                        if (call.invalidated[index].variable == variable)
                            continue;

                        std::optional<Origin> const target = find_target(values, targets[index], call.invalidated[index].is_indirection, variable);
                        if (target.has_value())
                            variable_state.dead = Dead_value{ call_index, target.value() };
                    }
                }
            }

            // After `shape = value`, what pointed into the member that was active before may point into another one.
            void replace_tagged_union(std::uint32_t const assignment_index, Flow_state& state) const
            {
                auto const points_into = [](Origin const& origin, Origin const& target) -> bool
                {
                    std::uint8_t const depth = get_union_depth(target.depth);
                    return
                        origin.variable == target.variable &&
                        is_parameter_origin(origin) == is_parameter_origin(target) &&
                        origin.first_union_depth != 0 && origin.first_union_depth <= depth && depth <= origin.last_union_depth &&
                        (origin.field == target.field || origin.field == 0 || target.field == 0);
                };

                for (Origin const& target : m_nodes[m_tagged_union_assignments[assignment_index].address])
                {
                    if (target.kind == Origin_kind::Other || target.is_allocated || target.is_taken)
                        continue;

                    for (auto& [variable, variable_state] : state)
                    {
                        // What a variable holds does not depend on the variable itself.
                        if (!is_parameter_origin(target) && variable == target.variable)
                            continue;

                        bool const is_dead = std::any_of(variable_state.values.begin(), variable_state.values.end(), [&](Node const value) -> bool
                        {
                            return std::any_of(m_nodes[value].begin(), m_nodes[value].end(), [&](Origin const& origin) -> bool { return points_into(origin, target); });
                        });
                        if (!is_dead)
                            continue;

                        // A target with a name is preferred, since it is part of the message.
                        bool const has_unnamed_target = variable_state.dead.has_value() && variable_state.dead->reason == Death_reason::Assignment && variable_state.dead->call == assignment_index && m_variables[variable_state.dead->target.variable].name.empty();
                        if (!variable_state.dead.has_value() || (has_unnamed_target && !m_variables[target.variable].name.empty()))
                            variable_state.dead = Dead_value{ .call = assignment_index, .target = target, .reason = Death_reason::Assignment };
                    }
                }
            }

            // Whether an origin says that the value was borrowed from what the variable owns. A member that owns
            // nothing, such as a pointer to an allocator, stays valid when the variable is moved.
            bool is_borrowed_from_owner(Origin const& origin, std::uint32_t const variable) const
            {
                if (origin.variable != variable || (origin.kind != Origin_kind::Local && origin.kind != Origin_kind::Borrowed))
                    return false;

                if (origin.field == 0)
                    return true;

                std::optional<iris::Type_reference> const field_type = get_member_type(m_variables[variable].type, m_fields[origin.field]);
                return !field_type.has_value() || is_owned_type(m_declaration_database, field_type.value());
            }

            // After `move x`, x holds nothing, and neither does what was borrowed from it: the compiler no longer
            // knows when the new owner frees the memory.
            void move_variable(std::uint32_t const move_index, Flow_state& state) const
            {
                std::uint32_t const moved_variable = m_moves[move_index].variable;
                std::optional<iris::Type_reference> const& type = m_variables[moved_variable].type;

                if (type.has_value() && is_owned_type(m_declaration_database, type.value()))
                {
                    for (auto& [variable, variable_state] : state)
                    {
                        if (variable == moved_variable || variable_state.dead.has_value())
                            continue;

                        bool const is_borrowed = std::any_of(variable_state.values.begin(), variable_state.values.end(), [&](Node const value) -> bool
                        {
                            return std::any_of(m_nodes[value].begin(), m_nodes[value].end(), [&](Origin const& origin) -> bool { return is_borrowed_from_owner(origin, moved_variable); });
                        });
                        if (is_borrowed)
                            variable_state.dead = Dead_value{ .call = move_index, .target = Origin{ .kind = Origin_kind::Local, .variable = moved_variable }, .reason = Death_reason::Move };
                    }
                }

                // The caller no longer has the memory of a parameter that was moved.
                for (Place_store const& store : m_place_stores)
                {
                    bool const is_moved = is_visible_to_caller(store) && std::all_of(m_nodes[store.pointer].begin(), m_nodes[store.pointer].end(), [&](Origin const& pointer) -> bool { return !is_visible_to_caller(pointer) || pointer.variable == moved_variable; });
                    if (is_moved)
                    {
                        state.erase(store.variable);
                        state.erase(store.renamed_variable);
                    }
                }

                m_released_variables.insert(moved_variable);
                rename_places(moved_variable, state);
                state.insert_or_assign(moved_variable, Variable_state{ .moved = move_index });
            }

            // Returns whether the state grew.
            static bool merge(Flow_state& destination, Flow_state const& source)
            {
                bool changed = false;
                for (auto const& [variable, source_state] : source)
                {
                    Variable_state& destination_state = destination[variable];
                    std::size_t const value_count = destination_state.values.size();
                    destination_state.values.insert(source_state.values.begin(), source_state.values.end());
                    changed |= destination_state.values.size() != value_count;

                    // Keeping the smallest makes the result independent of the order of the paths.
                    if (source_state.dead.has_value() && (!destination_state.dead.has_value() || source_state.dead < destination_state.dead))
                    {
                        destination_state.dead = source_state.dead;
                        changed = true;
                    }

                    if (source_state.moved.has_value() && (!destination_state.moved.has_value() || source_state.moved < destination_state.moved))
                    {
                        destination_state.moved = source_state.moved;
                        changed = true;
                    }

                    if (source_state.owned.has_value() && (!destination_state.owned.has_value() || source_state.owned < destination_state.owned))
                    {
                        destination_state.owned = source_state.owned;
                        changed = true;
                    }
                }
                return changed;
            }

            // Calls `on_event` with the state before each event.
            template <typename Function_t>
            Flow_state follow_block(Flow_block const& block, Flow_state state, Function_t const& on_event) const
            {
                for (Flow_event const& event : block.events)
                {
                    on_event(event, state);

                    if (event.kind == Flow_event_kind::Assign)
                    {
                        rename_places(event.variable, state);
                        state.insert_or_assign(event.variable, Variable_state{ .values = { event.value } });
                    }
                    else if (event.kind == Flow_event_kind::Store_in_place)
                    {
                        store_in_place(event.call, state);
                    }
                    else if (event.kind == Flow_event_kind::Store)
                    {
                        state[event.variable].values.insert(event.value);
                    }
                    else if (event.kind == Flow_event_kind::Invalidate)
                    {
                        invalidate(event.call, state);
                    }
                    else if (event.kind == Flow_event_kind::Replace_tagged_union)
                    {
                        replace_tagged_union(event.call, state);
                    }
                    else if (event.kind == Flow_event_kind::Move)
                    {
                        move_variable(event.call, state);
                    }
                    else if (event.kind == Flow_event_kind::Own)
                    {
                        state[event.variable].owned = event.call;
                    }
                    else if (event.kind == Flow_event_kind::Leave)
                    {
                        // The next iteration of a loop declares a new variable.
                        state[event.variable].owned = std::nullopt;
                    }
                }
                return state;
            }

            std::string format_target(Origin const& target) const
            {
                Variable_information const& variable = m_variables[target.variable];
                if (variable.name.empty())
                    return "memory";
                if (target.field == 0)
                    return std::format("'{}'", variable.name);
                return std::format("'{}{}{}'", variable.name, is_parameter_origin(target) ? "->" : ".", m_fields[target.field]);
            }

            // "table->rows". The elements of an array and of a slice are written as "table->rows[...]".
            std::string format_place(Place const& place) const
            {
                std::string output = place.root.has_value() ? m_variables[place.root.value()].name : std::string{};
                for (std::size_t index = 0; index < place.steps.size(); ++index)
                {
                    std::string const& step = place.steps[index];
                    if (step == "#" || step == "@")
                    {
                        output += "[...]";
                    }
                    else if (step == "*" && index + 1 < place.steps.size() && place.steps[index + 1].starts_with('.'))
                    {
                        output += std::format("->{}", std::string_view{place.steps[index + 1]}.substr(1));
                        index += 1;
                    }
                    else if (step == "*")
                    {
                        bool const is_last = index + 1 == place.steps.size();
                        output = is_last ? std::format("*{}", output) : std::format("(*{})", output);
                    }
                    else if (step != "?")
                    {
                        output += step;
                    }
                }
                return output;
            }

            std::string format_tagged_union(Origin const& target) const
            {
                return m_variables[target.variable].name.empty() ? std::string{"a tagged union"} : format_target(target);
            }

            std::uint32_t get_assignment_line(Dead_value const& dead) const
            {
                std::optional<iris::Source_range> const& source_range = m_tagged_union_assignments[dead.call].source_range;
                return source_range.has_value() ? source_range->start.line : 0;
            }

            std::string format_dead_value(std::string_view const name, Dead_value const& dead) const
            {
                if (dead.reason == Death_reason::Move)
                {
                    Move const& move = m_moves[dead.call];
                    return std::format(
                        "{} may point into '{}', which was moved on line {}. Borrow it again from the new owner.",
                        name,
                        m_variables[move.variable].name,
                        move.source_range.has_value() ? move.source_range->start.line : 0
                    );
                }

                if (dead.reason == Death_reason::Assignment)
                {
                    return std::format(
                        "{} may point into a member of {} that is no longer active after the assignment on line {}. Get it again after the assignment.",
                        name,
                        format_tagged_union(dead.target),
                        get_assignment_line(dead)
                    );
                }

                Invalidating_call const& call = m_invalidating_calls[dead.call];
                return std::format(
                    "{} may point into {}, which {} invalidated on line {}. Get it again after the call.",
                    name,
                    format_target(dead.target),
                    call.function_name,
                    call.source_range.has_value() ? call.source_range->start.line : 0
                );
            }

            std::string format_dead_store(Dead_value const& dead) const
            {
                if (dead.reason == Death_reason::Move)
                {
                    Move const& move = m_moves[dead.call];
                    return std::format(
                        "What is stored here may point into '{}', which was moved on line {}, and the caller can still read it. Borrow it from the new owner after the move, or store another value before the function returns.",
                        m_variables[move.variable].name,
                        move.source_range.has_value() ? move.source_range->start.line : 0
                    );
                }

                if (dead.reason == Death_reason::Assignment)
                {
                    return std::format(
                        "What is stored here may point into a member of {} that is no longer active after the assignment on line {}, and the caller can still read it. Get it again after the assignment, or store another value before the function returns.",
                        format_tagged_union(dead.target),
                        get_assignment_line(dead)
                    );
                }

                Invalidating_call const& call = m_invalidating_calls[dead.call];
                return std::format(
                    "What is stored here may point into {}, which {} invalidated on line {}, and the caller can still read it. Get it again after the call, or store another value before the function returns.",
                    format_target(dead.target),
                    call.function_name,
                    call.source_range.has_value() ? call.source_range->start.line : 0
                );
            }

            void report_invalidated_values()
            {
                if (m_invalidating_calls.empty() && m_moves.empty() && m_owned_values.empty() && m_tagged_union_assignments.empty())
                    return;

                std::vector<std::optional<Flow_state>> states(m_flow_blocks.size());
                states[0].emplace();
                std::set<std::uint32_t> pending{ 0 };
                while (!pending.empty())
                {
                    std::uint32_t const block_index = *pending.begin();
                    pending.erase(pending.begin());

                    Flow_block const& block = m_flow_blocks[block_index];
                    Flow_state const state = follow_block(block, *states[block_index], [](Flow_event const&, Flow_state const&) -> void {});
                    for (std::uint32_t const successor : block.successors)
                    {
                        bool const is_new = !states[successor].has_value();
                        if (is_new)
                            states[successor].emplace();
                        if (merge(*states[successor], state) || is_new)
                            pending.insert(successor);
                    }
                }

                // A deferred statement is in several blocks, and is reported once. Ordered by position.
                std::map<std::pair<std::uint32_t, std::uint32_t>, std::set<std::string>> messages;
                std::map<std::pair<std::uint32_t, std::uint32_t>, iris::Source_range> source_ranges;
                auto const add_message = [&](std::optional<iris::Source_range> const& source_range, std::string message) -> void
                {
                    iris::Source_range const range = source_range.value_or(iris::Source_range{});
                    std::pair<std::uint32_t, std::uint32_t> const position{ range.start.line, range.start.column };
                    source_ranges.emplace(position, range);
                    messages[position].insert(std::move(message));
                };

                // Reports the first place where the memory is lost.
                std::set<std::uint32_t> leaked_values;
                auto const report_leak = [&](Flow_event const& event, Flow_state const& state) -> void
                {
                    auto const location = state.find(event.variable);
                    if (location == state.end() || !location->second.owned.has_value())
                        return;

                    Variable_information const& variable = m_variables[event.variable];
                    if (variable.owner_kind == Owner_kind::Indirect && m_released_variables.contains(event.variable))
                        return;

                    std::uint32_t const owned_value = location->second.owned.value();
                    if (!leaked_values.insert(owned_value).second)
                        return;

                    std::optional<iris::Source_range> const& owned_source_range = m_owned_values[owned_value];
                    if (event.kind == Flow_event_kind::Assign)
                    {
                        add_message(
                            event.source_range,
                            std::format(
                                "'{}' still owns the memory that it got on line {}, so assigning to it leaks that memory. Move it to the function that frees it first.",
                                variable.name,
                                owned_source_range.has_value() ? owned_source_range->start.line : 0
                            )
                        );
                        return;
                    }

                    add_message(
                        owned_source_range,
                        std::format(
                            "'{}' owns memory that is not freed {}. Move it to the function that frees it, or to a new owner.",
                            variable.name,
                            event.source_range.has_value() ? std::format("when its scope is left on line {}", event.source_range->start.line) : "when its scope ends"
                        )
                    );
                };

                auto const report_event = [&](Flow_event const& event, Flow_state const& state) -> void
                {
                    // Whether a store is reported depends on where it is, and not on where the function returns.
                    if (event.kind == Flow_event_kind::Exit)
                    {
                        for (Place_store const& store : m_place_stores)
                        {
                            if (store.is_unsafe || !is_visible_to_caller(store))
                                continue;

                            for (std::uint32_t const variable : { store.variable, store.renamed_variable })
                            {
                                auto const location = state.find(variable);
                                if (location != state.end() && location->second.dead.has_value())
                                {
                                    add_message(store.source_range, format_dead_store(location->second.dead.value()));
                                    break;
                                }
                            }
                        }
                        return;
                    }

                    if (event.is_unsafe)
                        return;

                    if (event.kind == Flow_event_kind::Read_place)
                    {
                        Place_read const& read = m_place_reads[event.call];
                        for (Place_store const& store : m_place_stores)
                        {
                            std::optional<std::span<std::string const>> const steps = find_inner_steps(store.place, read.place);
                            if (!steps.has_value() || (!read.holds_pointer && std::none_of(steps->begin(), steps->end(), is_pointer_step)) || !is_visible_to_caller(store))
                                continue;

                            auto const location = state.find(store.variable);
                            if (location != state.end() && location->second.dead.has_value())
                            {
                                add_message(event.source_range, format_dead_value(std::format("'{}'", format_place(store.place)), location->second.dead.value()));
                                return;
                            }
                        }
                        return;
                    }

                    if (event.kind == Flow_event_kind::Leave || (event.kind == Flow_event_kind::Assign && m_variables[event.variable].owner_kind == Owner_kind::Direct))
                    {
                        report_leak(event, state);
                        return;
                    }

                    if (event.kind == Flow_event_kind::Use || event.kind == Flow_event_kind::Touch)
                    {
                        auto const location = state.find(event.variable);
                        if (location == state.end())
                            return;

                        Variable_information const& variable = m_variables[event.variable];
                        if (location->second.moved.has_value())
                        {
                            Move const& move = m_moves[location->second.moved.value()];
                            iris::Source_position const move_position = move.source_range.value_or(iris::Source_range{}).start;
                            // Only a loop leads from a move to itself.
                            bool const is_in_loop = event.source_range.has_value() && event.source_range == move.operand_source_range;
                            add_message(
                                event.source_range,
                                std::format(
                                    "'{}' was moved on line {}{}, so it no longer holds a value. Assign it again first, or borrow it instead of moving it.",
                                    variable.name,
                                    move_position.line,
                                    is_in_loop ? " in an earlier iteration of the loop" : ""
                                )
                            );
                            return;
                        }

                        if (event.kind == Flow_event_kind::Touch || !location->second.dead.has_value())
                            return;

                        add_message(event.source_range, format_dead_value(variable.name.empty() ? variable.description : std::format("'{}'", variable.name), location->second.dead.value()));
                    }
                    else if (event.kind == Flow_event_kind::Invalidate)
                    {
                        // The function may read the argument after it invalidated what the argument points to.
                        Invalidating_call const& call = m_invalidating_calls[event.call];
                        for (Flow_argument const& argument : call.others)
                        {
                            std::vector<Node> const values = get_argument_values(argument, state);
                            for (Flow_argument const& invalidated : call.invalidated)
                            {
                                std::optional<Origin> const target = find_target(values, get_targets(invalidated, state), invalidated.is_indirection, std::nullopt);
                                if (!target.has_value())
                                    continue;

                                add_message(
                                    argument.source_range.has_value() ? argument.source_range : call.source_range,
                                    std::format(
                                        "The argument '{0}' may point into {1}, which {2} invalidates. Pass a copy, or add 'where {0} is_invalidated' to {2} if it does not use '{0}' afterwards.",
                                        argument.parameter_name,
                                        format_target(target.value()),
                                        call.function_name
                                    )
                                );
                                break;
                            }
                        }
                    }
                };

                for (std::size_t block_index = 0; block_index < m_flow_blocks.size(); ++block_index)
                {
                    if (states[block_index].has_value())
                        follow_block(m_flow_blocks[block_index], *states[block_index], report_event);
                }

                for (auto const& [position, position_messages] : messages)
                {
                    for (std::string const& message : position_messages)
                        add_diagnostic({ .source_range = source_ranges.at(position) }, message);
                }
            }

            // A function that invalidates what one of its inputs points to must say so, since its callers only
            // see its declaration.
            void report_missing_invalidations()
            {
                // The type of a lambda has no clauses.
                if (m_function_declaration == nullptr)
                    return;

                struct Missing_clause
                {
                    Invalidating_call const* first_call = nullptr;
                    bool is_indirection = true;
                };
                std::map<std::uint32_t, Missing_clause> missing_clauses;

                for (Invalidating_call const& call : m_invalidating_calls)
                {
                    if (call.is_unsafe)
                        continue;

                    for (Flow_argument const& argument : call.invalidated)
                    {
                        for (Origin const& target : m_nodes[argument.value])
                        {
                            if (!is_parameter_origin(target) || target.is_allocated || target.is_taken)
                                continue;

                            if (find_invalidation(*m_function_declaration, m_variables[target.variable].name, argument.is_indirection) != nullptr)
                                continue;

                            Missing_clause& missing_clause = missing_clauses[target.variable];
                            if (missing_clause.first_call == nullptr)
                                missing_clause.first_call = &call;
                            missing_clause.is_indirection = missing_clause.is_indirection && argument.is_indirection;
                        }
                    }
                }

                for (auto const& [variable, missing_clause] : missing_clauses)
                {
                    std::string const& name = m_variables[variable].name;
                    add_diagnostic(
                        { .source_range = missing_clause.first_call->source_range },
                        std::format(
                            "{} invalidates what was obtained from '{}'. Add 'where {} is_invalidated' to this function, so that its callers know.",
                            missing_clause.first_call->function_name,
                            name,
                            format_input(name, missing_clause.is_indirection)
                        )
                    );
                }

                std::set<std::uint32_t> reported_variables;
                for (Tagged_union_assignment const& assignment : m_tagged_union_assignments)
                {
                    if (assignment.is_unsafe)
                        continue;

                    for (Origin const& target : m_nodes[assignment.address])
                    {
                        std::string const& name = m_variables[target.variable].name;
                        if (!is_visible_to_caller(target) || missing_clauses.contains(target.variable) || find_invalidation(*m_function_declaration, name, false) != nullptr)
                            continue;

                        if (!reported_variables.insert(target.variable).second)
                            continue;

                        add_diagnostic(
                            { .source_range = assignment.source_range },
                            std::format("This can change the active member of a tagged union, and callers may have pointers to the old one. Add 'where {} is_invalidated' to this function, so that they get them again.", name)
                        );
                    }
                }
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
                report_missing_invalidations();
                report_invalidated_values();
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
                auto const says_nothing = [](Origin const& pointer) -> bool { return pointer.kind == Origin_kind::Memory || pointer.kind == Origin_kind::Borrowed; };
                bool may_point_outside = std::all_of(m_nodes[sink.pointer].begin(), m_nodes[sink.pointer].end(), says_nothing);
                for (Origin const& pointer : m_nodes[sink.pointer])
                {
                    if (says_nothing(pointer))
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
            // Whether the order of the statements is followed, to find pointers that a call invalidated.
            bool m_tracks_invalidation = false;
            // Set when the function needs a checker that tracks invalidation.
            bool m_needs_order = false;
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

            // Names of members. The first one stands for the whole variable.
            std::vector<std::string> m_fields{ std::string{} };
            std::vector<Flow_block> m_flow_blocks;
            std::uint32_t m_current_block = 0;
            // The deferred statements of each scope that encloses the current statement.
            std::vector<std::vector<Deferred_blocks>> m_deferred;
            std::vector<Breakable> m_breakables;
            // Whether nothing runs after the current statement, in a function that has a result.
            bool m_is_end_of_function = false;
            std::vector<Invalidating_call> m_invalidating_calls;
            std::vector<Move> m_moves;
            std::vector<Place_store> m_place_stores;
            std::vector<Place_read> m_place_reads;
            std::vector<Tagged_union_assignment> m_tagged_union_assignments;
            // Where a variable was given memory that it owns.
            std::vector<std::optional<iris::Source_range>> m_owned_values;
            // The variables that were moved, or that a call may have freed, while following the flow graph.
            mutable std::set<std::uint32_t> m_released_variables;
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

        if (declaration.dependencies.empty() && declaration.invalidations.empty() && declaration.type.output_parameter_types.empty())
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

        for (std::size_t index = 0; index < declaration.invalidations.size(); ++index)
        {
            iris::Function_invalidation const& invalidation = declaration.invalidations[index];
            std::string_view const parameter_name = invalidation.parameter_name;

            auto const report = [&](std::string_view const message) -> void
            {
                diagnostics.push_back(create_error_diagnostic(core_module.source_file_path, invalidation.source_range, message));
            };

            auto const location = std::find(declaration.input_parameter_names.begin(), declaration.input_parameter_names.end(), parameter_name);
            if (location == declaration.input_parameter_names.end())
            {
                report(std::format("'{}' is not an input parameter of the function.", parameter_name));
                continue;
            }

            std::size_t const input_index = static_cast<std::size_t>(std::distance(declaration.input_parameter_names.begin(), location));
            if (!is_function_constructor_instance && !pointer_types.holds_pointer(declaration.type.input_parameter_types[input_index]))
            {
                report(std::format("'{}' does not hold a pointer, so the function cannot invalidate what it points to.", parameter_name));
                continue;
            }

            std::span<iris::Function_invalidation const> const previous{ declaration.invalidations.data(), index };
            if (std::any_of(previous.begin(), previous.end(), [&](iris::Function_invalidation const& other) -> bool { return other.parameter_name == parameter_name; }))
                report(std::format("'{0}' already has an 'is_invalidated' clause. 'where {0} is_invalidated' covers '*{0}' too.", parameter_name));
        }

        for (std::size_t output_index = 0; output_index < declaration.type.output_parameter_types.size() && output_index < declaration.output_parameter_names.size(); ++output_index)
        {
            std::string_view const output_name = declaration.output_parameter_names[output_index];
            if (find_dependency(declaration, output_name) != nullptr || !pointer_types.may_borrow(declaration.type.output_parameter_types[output_index]))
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
        auto const check = [&](Lifetime_checker& checker) -> void { checker.check_function(declaration, definition); };
        Lifetime_checker::run(core_module, declaration_database, pointer_types, diagnostics, temporaries_allocator, check);
        return diagnostics;
    }
}
