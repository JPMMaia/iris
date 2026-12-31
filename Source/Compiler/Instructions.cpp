module iris.compiler.instructions;

import std;
import llvm;

import iris.compiler.diagnostic;
import iris.core.types;

namespace iris::compiler
{
    static void check_layout_is_known(llvm::Type* const llvm_type)
    {
        llvm::StructType const* const struct_type = llvm::dyn_cast<llvm::StructType>(llvm_type);
        if (struct_type != nullptr && struct_type->isOpaque())
            throw Compile_error{ std::format("Cannot use '{}' by value because its layout is not known. Use a pointer to it instead.", std::string_view{ struct_type->getName() }), std::nullopt };
    }

    llvm::AllocaInst* create_alloca_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Function& llvm_function,
        llvm::Type* const llvm_type,
        std::string_view const name,
        llvm::Value* const constant_array_size
    )
    {
        check_layout_is_known(llvm_type);

        // If the value is not sized, we cannot create alloca for it.
        if (!llvm_type->isSized())
            return nullptr;

        llvm::BasicBlock* llvm_original_insert_block = llvm_builder.GetInsertBlock();
        llvm_builder.SetInsertPointPastAllocas(&llvm_function);

        llvm::AllocaInst* const instruction = llvm_builder.CreateAlloca(llvm_type, constant_array_size, name.data());
        
        llvm::Align const type_alignment = llvm_data_layout.getABITypeAlign(llvm_type);
        instruction->setAlignment(type_alignment);

        llvm_builder.SetInsertPoint(llvm_original_insert_block);

        return instruction;
    }

    llvm::AllocaInst* create_alloca_dynamic_array_instruction(
        llvm::Value*& stack_save_pointer,
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Module& llvm_module,
        llvm::Type* const llvm_type,
        std::string_view const name,
        llvm::Value* const dynamic_array_size
    )
    {
        // If the value is not sized, we cannot create alloca for it.
        if (!llvm_type->isSized())
            return nullptr;

        if (stack_save_pointer == nullptr)
        {
            llvm::Function* stack_save_function = llvm::Intrinsic::getOrInsertDeclaration(&llvm_module, llvm::Intrinsic::stacksave, {llvm_builder.getPtrTy()});
            stack_save_pointer = llvm_builder.CreateCall(stack_save_function, {}, "stack_save_pointer");
        }

        llvm::AllocaInst* const instruction = llvm_builder.CreateAlloca(llvm_type, dynamic_array_size, name.data());
        
        llvm::MaybeAlign const stack_alignment = llvm_data_layout.getStackAlignment();
        llvm::Align const type_alignment = llvm_data_layout.getABITypeAlign(llvm_type);

        if (stack_alignment && *stack_alignment > type_alignment)
            instruction->setAlignment(*stack_alignment);
        else
            instruction->setAlignment(type_alignment);

        return instruction;
    }

    void create_free_dynamic_array_instruction(
        llvm::Value* stack_save_pointer,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Module& llvm_module
    )
    {
        if (stack_save_pointer != nullptr)
        {
            llvm::Function* stack_restore_function = llvm::Intrinsic::getOrInsertDeclaration(&llvm_module, llvm::Intrinsic::stackrestore, {llvm_builder.getPtrTy()});
            llvm_builder.CreateCall(stack_restore_function, {stack_save_pointer});
        }
    }

    // The number of bytes of `type` that a load reads into a value. The rest is padding.
    static std::uint64_t get_loaded_size_in_bytes(llvm::DataLayout const& llvm_data_layout, llvm::Type* const type)
    {
        if (llvm::StructType* const struct_type = llvm::dyn_cast<llvm::StructType>(type))
        {
            std::uint64_t size = 0;
            for (llvm::Type* const element_type : struct_type->elements())
                size += get_loaded_size_in_bytes(llvm_data_layout, element_type);
            return size;
        }

        if (llvm::ArrayType* const array_type = llvm::dyn_cast<llvm::ArrayType>(type))
            return array_type->getNumElements() * get_loaded_size_in_bytes(llvm_data_layout, array_type->getElementType());

        return llvm_data_layout.getTypeStoreSize(type);
    }

    bool loses_union_bytes_when_loaded(llvm::DataLayout const& llvm_data_layout, llvm::Type* const type)
    {
        if (llvm::ArrayType* const array_type = llvm::dyn_cast<llvm::ArrayType>(type))
            return loses_union_bytes_when_loaded(llvm_data_layout, array_type->getElementType());

        llvm::StructType* const struct_type = llvm::dyn_cast<llvm::StructType>(type);
        if (struct_type == nullptr || struct_type->isOpaque())
            return false;

        // The name that clang gives to the type of a union.
        if (struct_type->hasName() && struct_type->getName().starts_with("union."))
            return get_loaded_size_in_bytes(llvm_data_layout, struct_type) < llvm_data_layout.getTypeAllocSize(struct_type).getFixedValue();

        for (llvm::Type* const element_type : struct_type->elements())
        {
            if (loses_union_bytes_when_loaded(llvm_data_layout, element_type))
                return true;
        }

        return false;
    }

    static constexpr char const* g_unchanging_copy_metadata = "iris.unchanging_copy";

    llvm::AllocaInst* create_unchanging_copy_alloca_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Type* const llvm_type
    )
    {
        llvm::AllocaInst* const copy = create_alloca_instruction(llvm_builder, llvm_data_layout, *llvm_builder.GetInsertBlock()->getParent(), llvm_type);
        copy->setMetadata(g_unchanging_copy_metadata, llvm::MDNode::get(llvm_builder.getContext(), {}));
        return copy;
    }

    static bool is_load_of_unchanging_copy(llvm::LoadInst const& load)
    {
        llvm::AllocaInst const* const alloca_instruction = llvm::dyn_cast<llvm::AllocaInst>(load.getPointerOperand());
        return alloca_instruction != nullptr && alloca_instruction->getMetadata(g_unchanging_copy_metadata) != nullptr;
    }

    llvm::LoadInst* create_load_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Type* const llvm_type,
        llvm::Value* const pointer
    )
    {
        check_layout_is_known(llvm_type);

        // If the value is not sized, we cannot load it.
        if (!llvm_type->isSized())
            return nullptr;

        llvm::Align const type_alignment = llvm_data_layout.getABITypeAlign(llvm_type);

        // The type of a union is the type of its largest member. The padding of that member can be data of another
        // one, and a loaded value does not have it. So the value is loaded from a copy that nothing else writes to,
        // and create_store_instruction copies the bytes from there.
        bool const is_unchanging_copy = llvm::isa<llvm::AllocaInst>(pointer) && llvm::cast<llvm::AllocaInst>(pointer)->getMetadata(g_unchanging_copy_metadata) != nullptr;
        if (!is_unchanging_copy && loses_union_bytes_when_loaded(llvm_data_layout, llvm_type))
        {
            llvm::AllocaInst* const copy = create_unchanging_copy_alloca_instruction(llvm_builder, llvm_data_layout, llvm_type);
            llvm_builder.CreateMemCpy(copy, type_alignment, pointer, type_alignment, llvm_data_layout.getTypeAllocSize(llvm_type).getFixedValue());
            return llvm_builder.CreateAlignedLoad(llvm_type, copy, type_alignment);
        }

        llvm::LoadInst* const instruction = llvm_builder.CreateAlignedLoad(llvm_type, pointer, type_alignment);
        return instruction;
    }

    llvm::Value* create_load_instruction_if_needed(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* llvm_value,
        bool const is_address_of
    )
    {
        if (is_address_of)
            return llvm_value;

        if (llvm::AllocaInst::classof(llvm_value))
        {
            llvm::AllocaInst* alloca_instruction = static_cast<llvm::AllocaInst*>(llvm_value);
            llvm::Type* const allocated_type = alloca_instruction->getAllocatedType();
            llvm::Value* const loaded_value = create_load_instruction(llvm_builder, llvm_data_layout, allocated_type, llvm_value);
            return loaded_value;
        }
        else if (llvm::GetElementPtrInst::classof(llvm_value))
        {
            llvm::GetElementPtrInst* get_element_ptr_instruction = static_cast<llvm::GetElementPtrInst*>(llvm_value);
            llvm::Type* const result_type = get_element_ptr_instruction->getResultElementType();
            llvm::Value* const loaded_value = create_load_instruction(llvm_builder, llvm_data_layout, result_type, llvm_value);
            return loaded_value;
        }
        else
        {
            return llvm_value;
        }
    }

    static bool can_write_memory(llvm::Instruction const& instruction)
    {
        return llvm::isa<llvm::StoreInst>(instruction)
            || llvm::isa<llvm::CallBase>(instruction)
            || llvm::isa<llvm::AtomicCmpXchgInst>(instruction)
            || llvm::isa<llvm::AtomicRMWInst>(instruction)
            || llvm::isa<llvm::VAArgInst>(instruction);
    }

    // True when `load` is earlier in the block being built and nothing between it and the insert
    // point can write memory, so the loaded value still equals what its source pointer holds.
    static bool is_source_unchanged_since(
        llvm::IRBuilder<>& llvm_builder,
        llvm::LoadInst const& load
    )
    {
        constexpr std::size_t maximum_instructions_to_scan = 32;

        llvm::BasicBlock* const block = llvm_builder.GetInsertBlock();
        if (block == nullptr || load.getParent() != block)
            return false;

        llvm::BasicBlock::iterator current = llvm_builder.GetInsertPoint();
        for (std::size_t scanned = 0; scanned < maximum_instructions_to_scan && current != block->begin(); ++scanned)
        {
            --current;

            if (&*current == &load)
                return true;

            if (can_write_memory(*current))
                return false;
        }

        return false;
    }

    // A first-class aggregate reaches instruction selection split into one value per scalar leaf,
    // which makes code generation grow with the product of the aggregate's size and the number of
    // times it is moved: copying a [64 x 170-leaf struct] a dozen times took minutes. Aggregates are
    // therefore zeroed and copied through memory, which is what clang emits.
    //
    // A load is only turned into a copy from its source when nothing between the load and the store
    // can write memory. A write in between could have gone through that source, as the middle step
    // of `temporary = a; a = b; b = temporary` does.
    llvm::Value* create_store_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* const value,
        llvm::Value* const pointer
    )
    {
        llvm::Type* const value_type = value->getType();

        // If the value is not sized, we cannot store it.
        if (!value_type->isSized())
            return nullptr;

        llvm::Align const type_alignment = llvm_data_layout.getABITypeAlign(value_type);

        if (value_type->isAggregateType())
        {
            std::uint64_t const size_in_bytes = llvm_data_layout.getTypeAllocSize(value_type);

            if (llvm::Constant const* const constant = llvm::dyn_cast<llvm::Constant>(value); constant != nullptr && constant->isNullValue())
                return create_memset_to_0_call(llvm_builder, pointer, size_in_bytes, type_alignment);

            if (llvm::LoadInst* const load = llvm::dyn_cast<llvm::LoadInst>(value); load != nullptr && (is_load_of_unchanging_copy(*load) || is_source_unchanged_since(llvm_builder, *load)))
                return llvm_builder.CreateMemCpy(pointer, type_alignment, load->getPointerOperand(), load->getAlign(), size_in_bytes);
        }

        llvm::StoreInst* const instruction = llvm_builder.CreateAlignedStore(value, pointer, type_alignment);
        return instruction;
    }

    void create_argument_store_instruction(
        llvm::IRBuilder<>& llvm_builder,
        llvm::DataLayout const& llvm_data_layout,
        llvm::Value* const value,
        llvm::Value* const pointer,
        llvm::Align const alignment
    )
    {
        llvm::LoadInst* const load = llvm::dyn_cast<llvm::LoadInst>(value);
        if (load != nullptr && is_load_of_unchanging_copy(*load))
            create_store_instruction(llvm_builder, llvm_data_layout, value, pointer);
        else
            llvm_builder.CreateAlignedStore(value, pointer, alignment);
    }

    // Loads left without users once their stores became copies. They are erased only after the whole
    // module is generated, because the code generator may still hold on to them until then.
    void erase_dead_aggregate_loads(
        llvm::Module& llvm_module
    )
    {
        std::vector<llvm::LoadInst*> dead_loads;

        for (llvm::Function& function : llvm_module)
        {
            for (llvm::BasicBlock& block : function)
            {
                for (llvm::Instruction& instruction : block)
                {
                    llvm::LoadInst* const load = llvm::dyn_cast<llvm::LoadInst>(&instruction);
                    if (load != nullptr && load->getType()->isAggregateType() && load->use_empty() && !load->isVolatile())
                        dead_loads.push_back(load);
                }
            }
        }

        for (llvm::LoadInst* const load : dead_loads)
            load->eraseFromParent();
    }

    llvm::Value* create_memcpy_call(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Module& llvm_module,
        llvm::Value* const destination_pointer,
        llvm::Value* const source_pointer,
        std::uint64_t const size_in_bytes,
        llvm::Align const alignment
    )
    {
        if (size_in_bytes == 0)
            return nullptr;

        llvm::Type* const int64_type = llvm::Type::getInt64Ty(llvm_context);
        llvm::Type* const int1_type = llvm::Type::getInt1Ty(llvm_context);
        llvm::Type* const pointer_type = llvm::PointerType::get(llvm_context, 0);
        llvm::Function* const memcpy_function = llvm::Intrinsic::getOrInsertDeclaration(&llvm_module, llvm::Intrinsic::memcpy, {pointer_type, pointer_type, int64_type});

        llvm::Value* const size = llvm::ConstantInt::get(int64_type, size_in_bytes);
        llvm::Value* const is_volatile = llvm::ConstantInt::get(int1_type, 0);

        llvm::CallInst* const call = llvm_builder.CreateCall(memcpy_function, {destination_pointer, source_pointer, size, is_volatile});    
        if (alignment != llvm::Align{})
        {
            call->addParamAttr(0, llvm::Attribute::getWithAlignment(llvm_context, alignment));
            call->addParamAttr(1, llvm::Attribute::getWithAlignment(llvm_context, alignment));
        }
        
        return call;
    }

    llvm::Value* create_memset_to_0_call(
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const destination_pointer,
        std::uint64_t const type_alloc_size_in_bytes,
        llvm::MaybeAlign const alignment
    )
    {
        llvm::Value* const zero_value = llvm_builder.getInt8(0);
        bool const is_volatile = false;

        return llvm_builder.CreateMemSet(destination_pointer, zero_value, type_alloc_size_in_bytes, alignment, is_volatile);
    }

    llvm::Value* convert_to_boolean(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const llvm_value,
        std::optional<iris::Type_reference> const& type
    )
    {
        return (type.has_value() && (is_bool(*type) || is_c_bool(*type))) ?
            llvm_builder.CreateTrunc(llvm_value, llvm::Type::getInt1Ty(llvm_context)) :
            llvm_value;
    }

    llvm::Value* convert_from_boolean(
        llvm::LLVMContext& llvm_context,
        llvm::IRBuilder<>& llvm_builder,
        llvm::Value* const llvm_value
    )
    {
        return llvm_builder.CreateZExt(llvm_value, llvm::Type::getInt8Ty(llvm_context));
    }

    llvm::Value* create_null_terminated_string_value(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder,
        std::string_view const string
    )
    {
        llvm::Constant* const string_constant = llvm::ConstantDataArray::getString(llvm_context, string, true);

        llvm::GlobalVariable* const global_string = new llvm::GlobalVariable(
            llvm_module,
            string_constant->getType(),
            true,  
            llvm::GlobalValue::PrivateLinkage,
            string_constant,
            "iris_error_string"
        );

        global_string->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);

        return global_string;
    }

    // 'stderr' is a C macro, and the object it expands to differs per platform, so it cannot
    // simply be referenced by name. Resolve it here so that run-time diagnostics do not land on
    // stdout, where they interleave with the program's own output and are invisible to anything
    // reading stderr for errors.
    llvm::Value* create_stderr_pointer_value(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder
    )
    {
        llvm::PointerType* const pointer_type = llvm::PointerType::get(llvm_context, 0);
        llvm::Triple const& target_triple = llvm_module.getTargetTriple();

        // The UCRT does not export a 'stderr' object; stderr is __acrt_iob_func(2).
        if (target_triple.isOSWindows())
        {
            llvm::Function* iob_function = llvm_module.getFunction("__acrt_iob_func");
            if (!iob_function)
            {
                llvm::FunctionType* const iob_function_type = llvm::FunctionType::get(
                    pointer_type,
                    llvm::Type::getInt32Ty(llvm_context),
                    false
                );

                iob_function = llvm::Function::Create(iob_function_type, llvm::Function::ExternalLinkage, "__acrt_iob_func", llvm_module);
            }

            return llvm_builder.CreateCall(iob_function, { llvm_builder.getInt32(2) }, "stderr_pointer");
        }

        char const* const stderr_global_name = target_triple.isOSDarwin() ? "__stderrp" : "stderr";

        llvm::GlobalVariable* stderr_global = llvm_module.getNamedGlobal(stderr_global_name);
        if (!stderr_global)
        {
            stderr_global = new llvm::GlobalVariable(
                llvm_module,
                pointer_type,
                false,
                llvm::GlobalValue::ExternalLinkage,
                nullptr,
                stderr_global_name
            );
        }

        return llvm_builder.CreateLoad(pointer_type, stderr_global, "stderr_pointer");
    }

    llvm::Value* create_log_error_instruction(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder,
        std::string_view const message
    )
    {
        llvm::PointerType* const pointer_type = llvm::PointerType::get(llvm_context, 0);

        llvm::Function* fputs_function = llvm_module.getFunction("fputs");
        if (!fputs_function)
        {
            llvm::FunctionType* const fputs_function_type = llvm::FunctionType::get(
                llvm::Type::getInt32Ty(llvm_context),
                { pointer_type, pointer_type },
                false
            );

            fputs_function = llvm::Function::Create(fputs_function_type, llvm::Function::ExternalLinkage, "fputs", llvm_module);
        }

        std::string const message_with_newline = std::format("{}\n", message);

        llvm::Value* const message_value = create_null_terminated_string_value(
            llvm_context,
            llvm_module,
            llvm_builder,
            message_with_newline
        );

        llvm::Value* const stderr_pointer = create_stderr_pointer_value(llvm_context, llvm_module, llvm_builder);

        llvm_builder.CreateCall(fputs_function, { message_value, stderr_pointer });

        llvm::Function* flush_function = llvm_module.getFunction("fflush");
        if (!flush_function)
        {
            llvm::FunctionType* const flush_function_type = llvm::FunctionType::get(
                llvm::Type::getInt32Ty(llvm_context),
                llvm::PointerType::get(llvm_context, 0),
                false
            );

            flush_function = llvm::Function::Create(flush_function_type, llvm::Function::ExternalLinkage, "fflush", llvm_module);
        }

        return llvm_builder.CreateCall(flush_function, { llvm::ConstantPointerNull::get(llvm::PointerType::get(llvm_context, 0)) });
    }

    llvm::Value* create_abort_instruction(
        llvm::LLVMContext& llvm_context,
        llvm::Module& llvm_module,
        llvm::IRBuilder<>& llvm_builder
    )
    {
        llvm::Function* abort_function = llvm_module.getFunction("abort");
        if (!abort_function)
        {
            llvm::FunctionType* const abort_function_type = llvm::FunctionType::get(llvm::Type::getVoidTy(llvm_context), false);
            abort_function = llvm::Function::Create(abort_function_type, llvm::Function::ExternalLinkage, "abort", llvm_module);
        }

        return llvm_builder.CreateCall(abort_function);
    }
}
