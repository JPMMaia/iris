export module iris.core.declarations;

import std;

import iris.core;
import iris.core.hash;
import iris.core.string_hash;

namespace iris
{
    export struct Function
    {
        iris::Function_declaration const* declaration;
        iris::Function_definition const* definition;
    };

    export struct Declaration
    {
        using Data_type = std::variant<
            Alias_type_declaration const*,
            Enum_declaration const*,
            Forward_declaration const*,
            Function_constructor const*,
            Function_declaration const*,
            Global_variable_declaration const*,
            Lambda_declaration const*,
            Struct_declaration const*,
            Type_constructor const*,
            Union_declaration const*,
            Tagged_union_declaration const*
        >;

        Data_type data;
        std::pmr::string module_name;
        bool is_export;
    };

    export struct Declaration_instance_storage
    {
        using Data_type = std::variant<
            Alias_type_declaration,
            Enum_declaration,
            Function_declaration,
            Struct_declaration,
            Union_declaration,
            Tagged_union_declaration
        >;

        Data_type data;
    };

    using Module_name = std::pmr::string;
    using Declaration_map = std::pmr::unordered_map<std::pmr::string, Declaration, String_hash, String_equal>;

    /*bool are_type_instances_equivalent(Type_instance const& lhs, Type_instance const& rhs);

    struct Are_type_instances_equivalent
    {
        bool operator()(Type_instance const& lhs, Type_instance const& rhs) const
        {
            return are_type_instances_equivalent(lhs, rhs);
        }
    };*/

    export struct Declaration_database
    {
        std::pmr::unordered_map<Module_name, Declaration_map, String_hash, String_equal> map;
        std::pmr::unordered_map<Module_name, Module_dependencies const*> dependencies;
        std::pmr::unordered_map<Module_name, Module const*, String_hash, String_equal> modules;
        // Memory safety level of the artifact that owns each module. A module without an entry is
        // 'checked'. A module's own @memory_safety attribute takes precedence.
        std::pmr::unordered_map<Module_name, Memory_safety_level, String_hash, String_equal> default_memory_safety_levels;
        // Whether any of the modules declares a tagged union, or a type constructor that returns one.
        bool has_tagged_unions = false;
    };

    export Declaration_database create_declaration_database();

    export void add_declarations(
        Declaration_database& database,
        std::string_view const module_name,
        bool const are_export,
        std::span<iris::Alias_type_declaration const> alias_type_declarations,
        std::span<iris::Enum_declaration const> enum_declarations,
        std::span<iris::Forward_declaration const> forward_declarations,
        std::span<iris::Global_variable_declaration const> global_variable_declarations,
        std::span<iris::Lambda_declaration const> lambda_declarations,
        std::span<iris::Struct_declaration const> struct_declarations,
        std::span<iris::Union_declaration const> union_declarations,
        std::span<iris::Function_declaration const> function_declarations,
        std::span<iris::Function_constructor const> function_constructors,
        std::span<iris::Type_constructor const> type_constructors
    );

    export void add_declarations(
        Declaration_database& database,
        std::string_view const module_name,
        bool const are_export,
        Module_declarations const& declarations
    );

    export void add_declarations(
        Declaration_database& database,
        Module const& core_module
    );

    export void add_struct_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Struct_declaration const& declaration
    );

    export void add_union_declaration(
        Declaration_database& database,
        std::string_view module_name,
        bool is_export,
        iris::Union_declaration const& declaration
    );

    export void add_tagged_union_declaration(
        Declaration_database& database,
        std::string_view module_name,
        bool is_export,
        iris::Tagged_union_declaration const& declaration
    );

    export void add_function_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Function_declaration const& declaration
    );

    export void add_instance_type_struct_declaration(
        Declaration_database& database,
        Type_instance const& type_instance,
        Struct_declaration const& struct_declaration
    );

    // Null when the module was not added as a whole.
    export Module const* find_module(
        Declaration_database const& database,
        std::string_view const module_name
    );

    export Module_dependencies const& get_module_dependencies(
        Declaration_database const& database,
        std::string_view const module_name
    );

    export std::optional<Declaration> find_declaration(
        Declaration_database const& database,
        std::string_view const module_name,
        std::string_view const declaration_name
    );

    export std::optional<Declaration> find_declaration(
        Declaration_database const& database,
        Type_reference const& type_reference
    );

    export std::optional<Declaration> find_underlying_declaration(
        Declaration_database const& database,
        std::string_view const module_name,
        std::string_view const declaration_name
    );

    export std::optional<Declaration> find_underlying_declaration(
        Declaration_database const& database,
        Type_reference const& type_reference
    );

    export std::optional<Declaration> find_declaration_using_import_alias(
        Declaration_database const& database,
        std::string_view const current_module_name,
        std::string_view const import_alias_name,
        std::string_view const declaration_name
    );

    export std::optional<Declaration> find_underlying_declaration_using_import_alias(
        Declaration_database const& database,
        std::string_view const current_module_name,
        std::string_view const import_alias_name,
        std::string_view const declaration_name
    );

    // The number of each value of an enum, or nullopt if one of them uses an expression that is not
    // evaluated here (integers, characters, Bools, other constants, operators and casts are).
    // The numbers of the values that come before the first one that cannot be calculated.
    export std::pmr::vector<std::int32_t> evaluate_leading_enum_values(
        Declaration_database const& database,
        std::string_view module_name,
        Enum_declaration const& declaration,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    export std::optional<std::pmr::vector<std::int32_t>> evaluate_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    // The number of a constant expression such as `Kind.Circle`, or nullopt if it is not evaluated here.
    export std::optional<std::int64_t> evaluate_integer_expression(
        Declaration_database const& database,
        std::string_view const module_name,
        Statement const& statement,
        Expression_index const expression_index
    );

    // Whether the expression names a value of an enum, such as `Kind.Circle` or `alias.Kind.Circle`. The members of a
    // tagged union are values of its tag.
    export bool is_enum_member_expression(
        Declaration_database const& database,
        std::string_view const module_name,
        Statement const& statement,
        Expression_index const expression_index
    );

    // The enum that holds the tag. Nullopt if the declaration is not a tagged union, or its tag is not an enum.
    export std::optional<Declaration> find_tag_enum(
        Declaration_database const& database,
        std::optional<Declaration> const& tagged_union_declaration
    );

    // The declaration itself if it is an enum, or the enum of the tag if it is a tagged union.
    export std::optional<Declaration> find_enum_or_tag_enum(
        Declaration_database const& database,
        std::optional<Declaration> const& declaration
    );

    // The union that a type constructor returns, with the types still in terms of its parameters.
    export Union_declaration const* find_union_of_type_constructor(
        Type_constructor const& type_constructor
    );

    // The tagged union that a type constructor returns, with the types still in terms of its parameters.
    export Tagged_union_declaration const* find_tagged_union_of_type_constructor(
        Type_constructor const& type_constructor
    );

    // Owns the declaration when the type is an instance of a type constructor, because it is created on demand.
    // Otherwise the declaration is in the database.
    export std::shared_ptr<Tagged_union_declaration const> find_tagged_union(
        Declaration_database const& database,
        Type_reference const& type_reference
    );

    export std::optional<std::size_t> find_member_index(
        Tagged_union_declaration const& declaration,
        std::string_view const member_name
    );

    // The type of `shape.tag` or `shape.circle`. Nullopt for a member that carries no data.
    export std::optional<Type_reference> get_member_type(
        Tagged_union_declaration const& declaration,
        std::string_view const member_name
    );

    // The types of the members that carry data.
    export std::pmr::vector<Type_reference> get_data_member_types(
        Tagged_union_declaration const& declaration
    );

    // A tagged union has the memory layout of a struct with the members `tag` and `value`. The type of `value` is a
    // union with the members that carry data.
    export Struct_declaration create_tagged_union_struct_declaration(
        std::string_view const module_name,
        Tagged_union_declaration const& declaration
    );

    export Union_declaration create_tagged_union_value_declaration(
        Tagged_union_declaration const& declaration
    );

    // Adds the struct and the union above for each tagged union of the module. Only code generation needs them. Looking
    // for the name of the tagged union still finds the tagged union.
    export void add_tagged_union_layout_declarations(
        Module& core_module
    );

    export std::optional<Declaration> find_declaration_in_instanced_module_declarations(
        iris::Module_instanced_declarations const& declarations,
        std::string_view const module_name,
        std::string_view const declaration_name
    );

    export std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference
    );

    export std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        std::optional<Type_reference> const& type_reference
    );

    export std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration
    );

    export std::optional<Declaration> get_underlying_declaration(
        Declaration_database const& declaration_database,
        Declaration const& declaration
    );

    export std::optional<Declaration> get_underlying_declaration(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration
    );

    export Declaration_instance_storage instantiate_type_instance(
        Declaration_database const& declaration_database,
        Type_instance const& type_instance
    );

    // Like find_underlying_declaration, but for an instance of a type constructor it gives the struct or tagged union
    // instead of the type constructor. That declaration is created in `instance_storage`, which has to outlive the result.
    export std::optional<Declaration> find_underlying_declaration_or_instance(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        std::optional<Declaration_instance_storage>& instance_storage
    );

    export std::pmr::string mangle_type_instance_name(
        Type_instance const& type_instance
    );

    export std::string_view get_mangled_instance_separator();

    export std::optional<iris::Custom_type_reference> unmangle_type_instance_name(
        std::string_view const name
    );

    export std::optional<Custom_type_reference> get_function_constructor_type_reference(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Expression const& expression,
        Statement const& statement
    );

    export Instance_call_key create_instance_call_key(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Instance_call_expression const& expression,
        Statement const& statement
    );

    // The type that `@element_type::<T>()` names, or nothing if T has no elements.
    export std::optional<Type_reference> get_reflection_element_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference
    );

    // The type that `@member_type::<T>(index)` names, or nothing if T has no such member.
    export std::optional<Type_reference> get_reflection_member_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        std::uint64_t const member_index
    );

    // Replaces the reflection calls in the arguments of an instance call by the types they name.
    // Returns nothing if one of them is not known yet, such as a `@member_type` that is indexed by
    // the variable of a `compile_time for`.
    export std::optional<std::pmr::vector<Statement>> resolve_instance_call_arguments(
        Declaration_database const& declaration_database,
        std::span<Statement const> const arguments
    );

    export Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        std::string_view const declaration_name
    );

    export Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        Custom_type_reference const& custom_type_reference
    );

    export Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Expression const& expression,
        Statement const& statement
    );

    export std::optional<Function_expression> get_instance_call_function_expression(
        Declaration_database const& declaration_database,
        Module const& core_module,
        Instance_call_key const& key
    );

    export std::string mangle_instance_call_name(
        Instance_call_key const& key
    );

    export std::optional<iris::Custom_type_reference> unmangle_instance_call_name(
        std::string_view const name
    );

    export Function_expression create_instance_call_expression_value(
        Function_constructor const& function_constructor,
        std::span<Statement const> const arguments,
        Instance_call_key const& key
    );

    export std::pair<Instance_call_key, Function_expression> create_instance_call_expression_value(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Instance_call_expression const& expression,
        Statement const& statement
    );

    export std::optional<std::string_view> get_declaration_unique_name(
        Declaration const& declaration
    );

    export std::string_view get_declaration_name(
        Declaration const& declaration
    );

    export std::optional<iris::Source_range_location> get_declaration_source_location(
        Declaration const& declaration
    );

    export void visit_declarations(
        Declaration_database const& database,
        std::string_view const module_name,
        std::function<bool(Declaration const& declaration)> const& visitor
    );

    export bool is_enum_type(
        Declaration_database const& database,
        Type_reference const& type
    );
}
