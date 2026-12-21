export module iris.compiler.lifetime_analysis;

import std;

import iris.compiler.diagnostic;
import iris.core;
import iris.core.declarations;

namespace iris::compiler
{
    // Validates the 'where' clauses of a function declaration, and that there is one when the function
    // returns a pointer that could point into more than one input (Plans/lifetimes.md).
    // In an instance of a function constructor, a clause may name a parameter that is not a pointer
    // for the type arguments of that instance.
    export std::pmr::vector<Diagnostic> validate_function_dependencies(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        bool is_function_constructor_instance,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // Reports pointers that outlive what they point to. Expects a function without errors.
    export std::pmr::vector<Diagnostic> check_function_lifetimes(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        iris::Function_definition const& definition,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );
}
