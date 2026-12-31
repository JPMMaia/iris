export module iris.compiler;

import std;
import llvm;

import iris.core;
import iris.core.declarations;
import iris.compiler.clang_data;
import iris.compiler.lambda_database;
import iris.compiler.diagnostic;
import iris.compiler.expressions;
import iris.compiler.types;

namespace iris::compiler
{
    export struct Optimization_managers
    {
        Optimization_managers() = default;
        Optimization_managers(Optimization_managers&&) = default;
        Optimization_managers& operator=(Optimization_managers&&) = default;
        Optimization_managers(Optimization_managers const&) = delete;
        Optimization_managers& operator=(Optimization_managers const&) = delete;
        ~Optimization_managers();

        // The analysis managers keep callbacks that refer to the pass builder (the alias analysis
        // pipeline, for example, is built from it on first use), so it must outlive them. Members are
        // destroyed in reverse order, so it comes first.
        std::unique_ptr<llvm::PassBuilder> pass_builder;
        std::unique_ptr<llvm::LoopAnalysisManager> loop_analysis_manager;
        std::unique_ptr<llvm::FunctionAnalysisManager> function_analysis_manager;
        std::unique_ptr<llvm::CGSCCAnalysisManager> cgscc_analysis_manager;
        std::unique_ptr<llvm::ModuleAnalysisManager> module_analysis_manager;
        // O2 when set, otherwise O0. The pass pipeline itself is built per module.
        bool is_optimized = false;
    };

    export struct LLVM_data
    {
        LLVM_data(
            llvm::Triple target_triple,
            llvm::Target const* target,
            std::unique_ptr<llvm::TargetMachine> target_machine,
            llvm::DataLayout data_layout,
            std::unique_ptr<llvm::LLVMContext> context,
            Optimization_managers optimization_managers,
            std::unique_ptr<Clang_data, void(*)(Clang_data*)> clang_data,
            Simd_target_info simd_target_info
        );
        LLVM_data(LLVM_data&&) = default;
        LLVM_data& operator=(LLVM_data&&) = default;
        LLVM_data(LLVM_data const&) = delete;
        LLVM_data& operator=(LLVM_data const&) = delete;
        ~LLVM_data();

        llvm::Triple target_triple;
        llvm::Target const* target;
        std::unique_ptr<llvm::TargetMachine> target_machine;
        llvm::DataLayout data_layout;
        std::unique_ptr<llvm::LLVMContext> context;
        Optimization_managers optimization_managers;
        std::unique_ptr<Clang_data, void(*)(Clang_data*)> clang_data;
        Simd_target_info simd_target_info;
    };

    export struct LLVM_module_data
    {
        std::pmr::unordered_map<std::pmr::string, iris::Module> dependencies;
        std::unique_ptr<llvm::Module> module;
    };

    export struct Compilation_options
    {
        std::optional<std::string_view> target_triple;
        // LLVM CPU name, such as "x86-64-v3" or "znver4". "native" means the CPU of the machine
        // running the compiler. When unset, the target's generic CPU is used.
        std::optional<std::string_view> target_cpu;
        // Comma separated LLVM feature list added on top of the CPU, such as "+avx2,+fma".
        std::optional<std::string_view> target_features;
        bool is_optimized = false;
        bool debug = true;
        bool output_debug_code_view = false;
        Contract_options contract_options = Contract_options::Log_error_and_abort;
        bool enable_bounds_checks = true;
        bool enable_decimal_overflow_checks = false;
        // Aborts when .value is read from an empty Optional.
        bool enable_optional_checks = true;
        // Aborts when a member of a tagged union is accessed and is not the active one.
        bool enable_tagged_union_checks = true;
        // Generation check on pool handle access. Nothing reads it yet: the switch exists ahead
        // of the handle pools (Plans/memory_safety.md, phase 6), so builds already key on it.
        bool is_test_mode = false;
    };

    export std::optional<iris::Module> read_core_module(
        std::filesystem::path const& path
    );

    export std::optional<iris::Module> read_core_module_declarations(
        std::filesystem::path const& path
    );

    // Creates a new LLVM context, target machine, pass pipeline and clang instance. None of these
    // may be used from two threads at once, so concurrent work needs one LLVM_data per thread.
    // Safe to call from several threads.
    export LLVM_data initialize_llvm(
        Compilation_options const& compilation_options
    );

    export std::pmr::vector<iris::Module const*> sort_core_modules(
        std::span<iris::Module const> const core_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    std::pmr::vector<iris::Module const*> sort_core_modules(
        std::pmr::unordered_map<std::pmr::string, iris::Module const*> const& core_module_dependencies,
        iris::Module const* const core_module,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export Declaration_database create_declaration_database_and_add_modules(
        std::span<iris::Module const> const header_modules,
        std::span<iris::Module const* const> const sorted_core_modules
    );

    export struct Declaration_database_and_sorted_modules
    {
        std::pmr::vector<iris::Module const*> sorted_core_modules;
        Declaration_database declaration_database;
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics;
    };

    export Declaration_database_and_sorted_modules create_declaration_database_and_sorted_modules(
        std::span<iris::Module const> const header_modules,
        std::span<iris::Module> const core_modules,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export void print_diagnostics_and_exit_if_needed(
        std::span<iris::compiler::Diagnostic const> const diagnostics,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator,
        std::string_view const failure_summary = "Validation failed."
    );

    export struct Compilation_database
    {
        Clang_module_data_pointer clang_module_data;
        Type_database type_database;
    };

    export Compilation_database process_modules_and_create_compilation_database(
        LLVM_data& llvm_data,
        Clang_context_pointer&& clang_context,
        std::span<iris::Module const* const> const sorted_modules,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export void optimize_llvm_module(
        LLVM_data& llvm_data,
        llvm::Module& llvm_module
    );

    export std::string to_string(
        llvm::Module const& llvm_module
    );

    export void write_bitcode_to_file(
        LLVM_data const& llvm_data,
        llvm::Module& llvm_module,
        std::filesystem::path const& output_file_path
    );

    export void write_llvm_ir_to_file(
        llvm::Module& llvm_module,
        std::filesystem::path const& output_file_path
    );

    export void write_object_file(
        LLVM_data const& llvm_data,
        llvm::Module& llvm_module,
        std::filesystem::path const& output_file_path
    );

    export void add_import_usages(
        iris::Module& core_module,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    export void add_builtin_module(
        std::pmr::vector<iris::Module>& core_modules
    );

    export struct Preprocessed_modules
    {
        std::pmr::vector<iris::Module> transformed_core_modules;
        // Copies of the header modules that declare tagged unions, with the declarations of their layout.
        std::pmr::vector<iris::Module> transformed_header_modules;
        std::pmr::vector<iris::Module const*> sorted_modules;
        Declaration_database declaration_database;
        Lambda_database lambda_database;
    };

    export Preprocessed_modules preprocess_modules(
        LLVM_data& llvm_data,
        std::span<iris::Module const* const> const header_modules,
        std::span<iris::Module const> const core_modules,
        Compilation_options const& compilation_options,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    export std::unique_ptr<llvm::Module> create_llvm_module(
        LLVM_data& llvm_data,
        iris::Module const& core_module,
        std::span<iris::Module const* const> const all_sorted_modules,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& module_name_to_file_path_map,
        Declaration_database const& declaration_database,
        Lambda_database const& lambda_database,
        Compilation_options const& compilation_options
    );
}
