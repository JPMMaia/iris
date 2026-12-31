export module iris.compiler.instructions;

import std;
import llvm;

import iris.core;

namespace iris::compiler
{
    export struct Value_and_type
    {
        std::pmr::string name;
        llvm::Value* value;
        std::optional<iris::Type_reference> type;
        // Set on a local variable that is declared without 'mutable', so its value never changes.
        bool is_immutable_variable = false;
    };

    export llvm::AllocaInst* create_alloca_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Function& llvm_function,
        llvm::Type* const llvm_type,
        std::string_view const name = "",
        llvm::Value* const constant_array_size = nullptr
    );

    export llvm::AllocaInst* create_alloca_dynamic_array_instruction(
        llvm::Value*& stack_save_pointer,
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Module& llvm_module,
        llvm::Type* const llvm_type,
        std::string_view const name,
        llvm::Value* const dynamic_array_size
    );

    export void create_free_dynamic_array_instruction(
        llvm::Value* stack_save_pointer,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Module& llvm_module
    );

    // Whether `type` has a union, and loading it as a value loses bytes that can be data of a member of the union.
    export bool loses_union_bytes_when_loaded(
        llvm::DataLayout const& llvm_data_layout,
        llvm::Type* const type
    );

    // Memory that is written once, before it is loaded. Storing the loaded value copies the bytes from this memory,
    // wherever the store is.
    export llvm::AllocaInst* create_unchanging_copy_alloca_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Type* const llvm_type
    );

    export llvm::LoadInst* create_load_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Type* const llvm_type,
        llvm::Value* const pointer
    );

    export llvm::Value* create_load_instruction_if_needed(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* llvm_value,
        bool const is_address_of
    );

    export llvm::Value* create_store_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* const value,
        llvm::Value* const pointer
    );

    // Stores an argument or a result to pass it on, with all bytes of the unions in it.
    export void create_argument_store_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* const value,
        llvm::Value* const pointer,
        llvm::Align const alignment
    );

    export void erase_dead_aggregate_loads(
        llvm::Module& llvm_module
    );

    export llvm::Value* create_memcpy_call(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Module& llvm_module,
        llvm::Value* const destination_pointer,
        llvm::Value* const source_pointer,
        std::uint64_t const size_in_bytes,
        llvm::Align const alignment = {}
    );

    export llvm::Value* create_memset_to_0_call(
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const destination_pointer,
        std::uint64_t const type_alloc_size_in_bytes,
        llvm::MaybeAlign const alignment
    );

    export llvm::Value* convert_to_boolean(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const llvm_value,
        std::optional<iris::Type_reference> const& type
    );

    export llvm::Value* convert_from_boolean(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const llvm_value
    );

    export llvm::Value* create_null_terminated_string_value(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder,
        std::string_view const null_terminated_string
    );

    export llvm::Value* create_log_error_instruction(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder,
        std::string_view const message
    );

    export llvm::Value* create_abort_instruction(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder
    );
}
