export module iris.core.lifetimes;

import std;

import iris.core;
import iris.core.declarations;

namespace iris
{
    // Answers whether a value of a type can point at memory that may be destroyed. Function pointers do
    // not count, since code is never destroyed. Neither do handles: pointers to a C type that is only
    // forward declared, since no variable can have that type. Remembers the answer for each declared type.
    export class Pointer_type_cache
    {
    public:
        explicit Pointer_type_cache(Declaration_database const& declaration_database);

        bool holds_pointer(Type_reference const& type);

        bool any_holds_pointer(std::span<Type_reference const> types);

        // Whether a value of the type can point at memory that something else owns. A value whose only pointers
        // are owned cannot, so it stays valid whatever happens to the inputs of the function that returned it.
        bool may_borrow(Type_reference const& type);

        // Like is_owned_type, but remembers the answer for each declared type.
        bool is_owned(Type_reference const& type);

        // Whether a value of the type has a tagged union in it, and not only behind a pointer.
        bool contains_tagged_union(Type_reference const& type);

        // Whether a value of type `result` can point into a member of a tagged union that a value of type `argument`
        // leads to, going by the types of the members.
        bool may_point_into_tagged_union(Type_reference const& result, Type_reference const& argument);

    private:
        // The types of what is stored in the members of the tagged unions that a value of the type leads to.
        std::vector<Type_reference> const& get_types_in_tagged_unions(Type_reference const& type);

        template <typename Function_t>
        bool find_or_compute(std::string key, Function_t const& compute);

        bool is_opaque_handle(Type_reference const& pointer_type);
        bool declaration_holds_pointer(Custom_type_reference const& custom_type);
        bool instance_holds_pointer(Type_instance const& type_instance);

        Declaration_database const& m_declaration_database;
        std::unordered_map<std::string, bool> m_results;
        std::unordered_map<std::string, bool> m_owned_results;
        std::unordered_map<std::string, bool> m_tagged_union_results;
        std::unordered_map<std::string, std::vector<Type_reference>> m_types_in_tagged_unions;
        // For each forward declared type, whether no module defines it.
        std::unordered_map<std::string, bool> m_opaque_types;
    };

    // Whether a value of this type owns memory, directly or in a member: '*owned T', 'Array_slice::<owned T>',
    // 'Soa_array_view::<owned T>', and everything that has one inside it. Such a value is moved, never copied.
    export bool is_owned_type(Declaration_database const& declaration_database, Type_reference const& type);

    // Whether the clause lists the parameter. With is_indirection, 'input' also covers '*input': what a
    // value points to lives at least as long as the value.
    export bool is_dependency_input(
        Function_dependency const& dependency,
        std::string_view parameter_name,
        bool is_indirection
    );

    // Returns the 'where' clause of an output parameter, or null. With is_output_indirection, returns the
    // clause of what an input parameter points to: 'where *out depends_on a'.
    export Function_dependency const* find_dependency(
        Function_declaration const& declaration,
        std::string_view output_parameter_name,
        bool is_output_indirection = false
    );

    // Returns the 'where' clause of the value that the function returns, or null.
    export Function_dependency const* find_result_dependency(Function_declaration const& declaration);

    // Returns the 'where array is_invalidated' clause of an input parameter, or null. 'array' also covers
    // '*array', so with is_indirection either one is returned.
    export Function_invalidation const* find_invalidation(
        Function_declaration const& declaration,
        std::string_view parameter_name,
        bool is_indirection
    );

    // Says that the result of a C function points into some of its parameters. The names of the parameters
    // of a C function vary with the platform, so they are given by index.
    export struct C_function_lifetime
    {
        std::pmr::string function_name;
        std::pmr::vector<std::size_t> parameter_indices;

        friend bool operator==(C_function_lifetime const&, C_function_lifetime const&) = default;
    };

    // Adds a parameter to the clause of the value that the function returns.
    export void add_result_dependency(Function_declaration& declaration, std::size_t parameter_index);

    // Applies the lifetimes to the functions of a module that was imported from a C header. The functions
    // are found by their name in C. Returns a message for the first one that is wrong.
    export std::optional<std::string> apply_c_function_lifetimes(Module& core_module, std::span<C_function_lifetime const> lifetimes);

    // Returns the indices of the input parameters that the value the function returns points into: those
    // in its clause or, without one, the only input that holds a pointer. Returns none when the clause
    // is missing, since then it is not known. Leaves out '*input', since such a value may outlive what
    // the input points to.
    export std::pmr::vector<std::size_t> get_result_dependencies(
        Function_declaration const& declaration,
        Pointer_type_cache& pointer_types
    );
}
