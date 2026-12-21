export module iris.core.lifetimes;

import std;

import iris.core;
import iris.core.declarations;

namespace iris
{
    // Answers whether a value of a type can point at memory that may be destroyed. Function pointers do
    // not count, since code is never destroyed. Remembers the answer for each declared type.
    export class Pointer_type_cache
    {
    public:
        explicit Pointer_type_cache(Declaration_database const& declaration_database);

        bool holds_pointer(Type_reference const& type);

        bool any_holds_pointer(std::span<Type_reference const> types);

    private:
        template <typename Function_t>
        bool find_or_compute(std::string key, Function_t const& compute);

        bool declaration_holds_pointer(Custom_type_reference const& custom_type);
        bool instance_holds_pointer(Type_instance const& type_instance);

        Declaration_database const& m_declaration_database;
        std::unordered_map<std::string, bool> m_results;
    };

    // Whether the clause lists the parameter. With is_indirection, 'input' also covers '*input': what a
    // value points to lives at least as long as the value.
    export bool is_dependency_input(
        Function_dependency const& dependency,
        std::string_view parameter_name,
        bool is_indirection
    );

    // Returns the 'where' clause of an output parameter, or null.
    export Function_dependency const* find_dependency(
        Function_declaration const& declaration,
        std::string_view output_parameter_name
    );

    // Returns the 'where' clause of the value that the function returns, or null.
    export Function_dependency const* find_result_dependency(Function_declaration const& declaration);

    // Returns the indices of the input parameters that the value the function returns points into: those
    // in its clause or, without one, the only input that holds a pointer. Returns none when the clause
    // is missing, since then it is not known. Leaves out '*input', since such a value may outlive what
    // the input points to.
    export std::pmr::vector<std::size_t> get_result_dependencies(
        Function_declaration const& declaration,
        Pointer_type_cache& pointer_types
    );
}
