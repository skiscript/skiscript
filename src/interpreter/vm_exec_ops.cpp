#include "vm_executor.h"

#include "typecheck_types.h"

namespace ski {
namespace vm_exec {

Executor::OpResult Executor::run_handler_defer_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::PushFailHandler:
            case Op::PushRecoverHandler: {
                handler_state handler;
                handler.kind = op == Op::PushFailHandler
                                   ? UnwindKind::Fail
                                   : UnwindKind::Recover;
                handler.target = ins.b;
                handler.stack_depth = stack_.size();
                handler.scope_depth =
                    context_.scopes.restore_stack.size();
                if (op == Op::PushRecoverHandler &&
                    (ins.flags & 1) != 0 && handler.scope_depth > 0)
                    --handler.scope_depth;
                handler.handler_body_depth = handler_body_depth_;
                handler.eval_handler_depth = context_.handler_depth;
                handler.capture = op == Op::PushFailHandler &&
                                  (ins.flags & 1) != 0;
                if (handler.capture)
                    ski_vm_eval_capture_begin(handler.snapshot);
                handlers_.push_back(handler);
                if (vm_stats_enabled &&
                    handlers_.size() > vm_stats.max_handler_depth)
                    vm_stats.max_handler_depth = handlers_.size();
                return OpResult::Continue;
            }

            case Op::PopHandler: {
                if (handlers_.empty()) {
                    yyerror("internal bytecode handler underflow");
                    return OpResult::Abort;
                }
                value_t *error = end_handler_capture(handlers_.back());
                freeval(error);
                handlers_.pop_back();
                return OpResult::Continue;
            }

            case Op::PopHandlers: {
                if (handlers_.size() < ins.a) {
                    yyerror("internal bytecode handler underflow");
                    return OpResult::Abort;
                }
                while (handlers_.size() > ins.a) {
                    value_t *error =
                        end_handler_capture(handlers_.back());
                    freeval(error);
                    handlers_.pop_back();
                }
                handler_body_depth_ = ins.flags;
                context_.handler_depth = saved_handler_depth_ + ins.flags;
                return OpResult::Continue;
            }

            case Op::CheckResult: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (value->type != T_result) {
                    push(value);
                    return OpResult::Continue;
                }
                struct result_value_t *result =
                    (struct result_value_t *)value;
                if (result->ok) {
                    value_t *inner = dupval(result->value);
                    freeval(value);
                    push(inner ? inner : newnull());
                    return OpResult::Continue;
                }
                value_t *error = dupval(result->error);
                freeval(value);
                if (!error)
                    error = newerrorval("fail", "");
                if (has_handler(UnwindKind::Fail))
                    throw_unwind(UnwindKind::Fail, error);
                ski_vm_eval_raise(error);
                return OpResult::Abort;
            }

            case Op::EnterHandlerBody:
                ++handler_body_depth_;
                ++context_.handler_depth;
                return OpResult::Continue;

            case Op::LeaveHandlerBody:
                if (handler_body_depth_ > 0)
                    --handler_body_depth_;
                if (context_.handler_depth > saved_handler_depth_)
                    --context_.handler_depth;
                return OpResult::Continue;

            case Op::DeferPush: {
                if (ins.b >= proto().defer_protos.size() ||
                    defer_scopes_.empty()) {
                    yyerror("invalid bytecode defer descriptor");
                    return OpResult::Abort;
                }
                defer_record record;
                record.proto = proto().defer_protos[ins.b];
                if (ins.b < proto().defer_captures.size()) {
                    const std::vector<ski::bc::DeferCapture> &captures =
                        proto().defer_captures[ins.b];
                    record.upvalues.reserve(captures.size());
                    for (const ski::bc::DeferCapture &capture : captures) {
                        std::shared_ptr<struct upvalue_cell> cell =
                            capture_defer_cell(capture);
                        if (!cell)
                            return OpResult::Abort;
                        record.upvalues.push_back(std::move(cell));
                    }
                }
                defer_scopes_.back().push_back(std::move(record));
                ++context_.vm_defer_count;
                if (vm_stats_enabled &&
                    (uint64_t)context_.vm_defer_count >
                        vm_stats.max_defer_depth)
                    vm_stats.max_defer_depth = context_.vm_defer_count;
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_module_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::DeclarePackage: {
                if (ins.b >= proto().packages.size()) {
                    yyerror("invalid bytecode package descriptor");
                    return OpResult::Abort;
                }
                const ski::bc::PackageDesc &desc = proto().packages[ins.b];
                if (!desc.body) {
                    yyerror("invalid package body");
                    return OpResult::Abort;
                }

                int package_errors = context_.runtime_error_count;
                std::string error;
                if (package_is_loading())
                    ski_vm_eval_pushscope();
                else
                    ski_vm_eval_push_isolated_scope();

                std::string saved_package = diag_current_package_name();
                std::string package_name =
                    (saved_package.empty() || saved_package == "main")
                        ? desc.name
                        : saved_package;
                diag_set_package_name(package_name);
                value_t *body_ret = execute_proto(*desc.body);
                bool invalid_control =
                    body_ret && (body_ret->type == T_return ||
                                 body_ret->type == T_break ||
                                 body_ret->type == T_continue);
                if (invalid_control) {
                    yyerror("invalid control flow in package %s",
                            desc.name.c_str());
                }

                value_t *ns = NULL;
                if (context_.runtime_error_count == package_errors)
                    ns = package_build_namespace(current_scope().get(), error);
                ski_vm_eval_popscope();
                diag_set_package_name(saved_package);
                freeval(body_ret);

                if (!ns) {
                    if (context_.runtime_error_count == package_errors) {
                        yyerror("package %s: %s", desc.name.c_str(),
                                error.empty() ? "cannot build namespace"
                                              : error.c_str());
                    }
                    return OpResult::Abort;
                }
                if (!package_publish(desc.name.c_str(), ns, error)) {
                    yyerror("package %s: %s", desc.name.c_str(),
                            error.c_str());
                    freeval(ns);
                    return OpResult::Abort;
                }
                push(newnull());
                return OpResult::Continue;
            }

            case Op::Import: {
                if (ins.a >= proto().imports.size()) {
                    yyerror("invalid bytecode import descriptor");
                    return OpResult::Abort;
                }
                const ski::bc::ImportDesc &desc = proto().imports[ins.a];
                import_runtime::request request;
                request.path = desc.path;
                request.base = desc.base;
                request.alias = desc.alias;
                for (const ski::bc::ImportSelectionDesc &sel :
                     desc.selections) {
                    import_runtime::selection item;
                    item.name = sel.name;
                    item.alias = sel.alias;
                    item.slot = sel.slot == UINT32_MAX
                                    ? -1
                                    : static_cast<int32_t>(sel.slot);
                    request.selections.push_back(std::move(item));
                }

                import_runtime::result resolved;
                if (!import_runtime::prepare(request, package_import,
                                             resolved))
                    return OpResult::Abort;
                value_t *import_namespace = resolved.ns;

                if (!resolved.bindings.empty()) {
                    bool ok = true;
                    for (import_runtime::binding &bound : resolved.bindings) {
                        if (bound.slot >= 0 && direct_slots_ &&
                            (size_t)bound.slot < slot_values_.size()) {
                            freeval(slot_values_[(size_t)bound.slot]);
                            slot_values_[(size_t)bound.slot] = bound.value;
                            bound.value = nullptr;
                            if ((size_t)bound.slot < slot_const_.size())
                                slot_const_[(size_t)bound.slot] = 0;
                        } else if (isrepeated(bound.name.c_str())) {
                            yyerror("import name already exists: %s",
                                    bound.name.c_str());
                            freeval(bound.value);
                            bound.value = nullptr;
                            ok = false;
                            break;
                        } else if (!bound.type_only) {
                            struct symbol *sym = newsym(bound.name.c_str());
                            sym->val = bound.value;
                            bound.value = nullptr;
                            savesym(sym);
                            if (bound.slot >= 0 &&
                                (size_t)bound.slot < slot_symbols_.size())
                                slot_symbols_[(size_t)bound.slot] = sym;
                            invalidate_name_cache(bound.name.c_str());
                        } else {
                            freeval(bound.value);
                            bound.value = nullptr;
                        }
                    }
                    if (!ok) {
                        import_runtime::release(resolved);
                        diag_mark_script_failure();
                        return OpResult::Abort;
                    }
                    import_runtime::register_selection_aliases(resolved);
                    import_runtime::release(resolved);
                    push(newnull());
                    return OpResult::Continue;
                }

                const char *name = resolved.package_binding.c_str();
                if (direct_slots_ && ins.b != UINT32_MAX &&
                    ins.b < slot_values_.size()) {
                    freeval(slot_values_[ins.b]);
                    slot_values_[ins.b] = resolved.ns;
                    resolved.ns = nullptr;
                    if (ins.b < slot_const_.size())
                        slot_const_[ins.b] = 0;
                } else if (isrepeated(name)) {
                    struct symbol *existing = lookupsym(name);
                    bool same_namespace =
                        existing && existing->val && resolved.ns &&
                        existing->val->type == T_dict &&
                        resolved.ns->type == T_dict &&
                        ((struct dict_value_t *)existing->val)->payload ==
                            ((struct dict_value_t *)resolved.ns)->payload;
                    if (!same_namespace) {
                        yyerror("import name already exists: %s", name);
                        import_runtime::release(resolved);
                        return OpResult::Abort;
                    }
                } else {
                    struct symbol *sym = newsym(name);
                    sym->val = resolved.ns;
                    resolved.ns = nullptr;
                    savesym(sym);
                    if (ins.b != UINT32_MAX &&
                        ins.b < slot_symbols_.size())
                        slot_symbols_[ins.b] = sym;
                    invalidate_name_cache(name);
                }

                import_runtime::register_package_alias(request, resolved,
                                                       import_namespace);
                import_runtime::release(resolved);
                push(newnull());
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_type_decl_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::DeclareStruct: {
                if (ins.b >= proto().struct_decls.size()) {
                    yyerror("invalid bytecode struct declaration");
                    return OpResult::Abort;
                }
                const ski::bc::StructDeclMeta &meta =
                    proto().struct_decls[ins.b];
                std::vector<field_meta> fields;
                fields.reserve(meta.fields.size());
                for (const auto &field : meta.fields) {
                    field_meta declared;
                    declared.name = field.name;
                    declared.type = field.type;
                    declared.default_code = field.default_code;
                    fields.push_back(std::move(declared));
                }
                std::shared_ptr<scope_t> closure = current_scope();
                if (closure && closure->is_global)
                    closure.reset();
                std::string error;
                if (!declare_struct_meta(
                        meta.source.c_str(),
                        diag_current_package_name().c_str(),
                        meta.module.c_str(),
                        meta.name.c_str(), meta.exported,
                        meta.generic_params, meta.generic_defaults,
                        meta.generic_constraints, fields, closure, error))
                    return OpResult::Abort;
                push(newnull());
                return OpResult::Continue;
            }

            case Op::DeclareEnum: {
                if (ins.b >= proto().enum_decls.size()) {
                    yyerror("invalid bytecode enum declaration");
                    return OpResult::Abort;
                }
                const ski::bc::EnumDeclMeta &meta =
                    proto().enum_decls[ins.b];
                std::vector<variant_meta> variants;
                variants.reserve(meta.variants.size());
                for (const auto &variant : meta.variants) {
                    variant_meta declared;
                    declared.name = variant.name;
                    declared.fields.reserve(variant.fields.size());
                    for (const auto &field : variant.fields) {
                        field_meta field_meta_value;
                        field_meta_value.name = field.name;
                        field_meta_value.type = field.type;
                        field_meta_value.default_code =
                            field.default_code;
                        declared.fields.push_back(
                            std::move(field_meta_value));
                    }
                    variants.push_back(std::move(declared));
                }
                std::shared_ptr<scope_t> closure = current_scope();
                if (closure && closure->is_global)
                    closure.reset();
                std::string error;
                if (!declare_enum_meta(
                        meta.source.c_str(),
                        diag_current_package_name().c_str(),
                        meta.module.c_str(),
                        meta.name.c_str(), meta.exported,
                        meta.generic_params, meta.generic_defaults,
                        meta.generic_constraints, variants, closure, error))
                    return OpResult::Abort;
                push(newnull());
                return OpResult::Continue;
            }

            case Op::DeclareProtocol: {
                if (ins.b >= proto().protocol_decls.size()) {
                    yyerror("invalid bytecode proto declaration");
                    return OpResult::Abort;
                }
                const ski::bc::ProtocolDeclMeta &meta =
                    proto().protocol_decls[ins.b];
                std::vector<protocol_method_meta> methods;
                methods.reserve(meta.methods.size());
                for (const auto &method : meta.methods) {
                    protocol_method_meta method_meta;
                    method_meta.name = method.name;
                    method_meta.code = method.code;
                    method_meta.return_type = method.return_type;
                    method_meta.params.reserve(method.params.size());
                    for (const auto &param : method.params) {
                        protocol_param_meta param_meta;
                        param_meta.name = param.name;
                        param_meta.type = param.type;
                        param_meta.variadic = param.variadic;
                        param_meta.has_default = param.has_default;
                        param_meta.inout_receiver =
                            param.inout_receiver;
                        method_meta.params.push_back(
                            std::move(param_meta));
                    }
                    methods.push_back(std::move(method_meta));
                }
                std::shared_ptr<scope_t> closure = current_scope();
                if (closure && closure->is_global)
                    closure.reset();
                std::string error;
                if (!declare_protocol_meta(
                        meta.source.c_str(),
                        diag_current_package_name().c_str(),
                        meta.module.c_str(),
                        meta.name.c_str(), meta.exported, methods,
                        meta.generic_params, meta.generic_constraints,
                        closure, error, [this](const std::string &name) {
                            return capture_upvalue(name);
                        }))
                    return OpResult::Abort;
                push(newnull());
                return OpResult::Continue;
            }

            case Op::DeclareImpl: {
                if (ins.b >= proto().impl_decls.size()) {
                    yyerror("invalid bytecode impl declaration");
                    return OpResult::Abort;
                }
                const ski::bc::ImplDeclMeta &meta =
                    proto().impl_decls[ins.b];
                std::vector<std::pair<
                    std::string, std::shared_ptr<function_code>>>
                    methods;
                methods.reserve(meta.methods.size());
                for (const auto &method : meta.methods)
                    methods.emplace_back(method.name, method.code);
                std::shared_ptr<scope_t> closure = current_scope();
                if (closure && closure->is_global)
                    closure.reset();
                std::string error;
                if (!declare_impl_meta(
                        meta.source.c_str(),
                        diag_current_package_name().c_str(),
                        meta.type_name.c_str(), methods, closure,
                        error, [this](const std::string &name) {
                            return capture_upvalue(name);
                        }))
                    return OpResult::Abort;
                push(newnull());
                return OpResult::Continue;
            }

            case Op::NewStruct:
            case Op::NewEnum: {
                if (ins.b >= proto().constructs.size()) {
                    yyerror("invalid bytecode constructor");
                    return OpResult::Abort;
                }
                const ski::bc::ConstructDesc &desc =
                    proto().constructs[ins.b];
                std::vector<std::pair<std::string, value_t *>>
                    fields(desc.fields.size());
                for (size_t i = desc.fields.size(); i > 0; --i) {
                    value_t *value = pop_checked();
                    if (!value) {
                        for (auto &field : fields)
                            freeval(field.second);
                        return OpResult::Abort;
                    }
                    fields[i - 1] =
                        std::make_pair(desc.fields[i - 1], value);
                }
                std::vector<std::shared_ptr<const struct type_constraint>>
                    type_args =
                        ski::typecheck::resolve_runtime_type_args(desc.type_args);
                value_t *result =
                    op == Op::NewStruct
                        ? build_struct_value(desc.source.c_str(),
                                             desc.name.c_str(),
                                             fields, desc.spread,
                                             desc.is_ref, type_args)
                        : build_enum_value(desc.source.c_str(),
                                           desc.name.c_str(),
                                           desc.variant.c_str(),
                                           fields, desc.spread,
                                           type_args);
                if (!result)
                    return OpResult::Abort;
                attach_type_instance(result, type_args);
                push(result);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_pattern_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::MatchBegin: {
                if (stack_.empty()) {
                    yyerror("internal bytecode stack underflow");
                    return OpResult::Abort;
                }
                if (!match_exhaustive_desc(ins.b, stack_.back()))
                    return OpResult::Abort;
                return OpResult::Continue;
            }

            case Op::MatchTest: {
                value_t *subject = pop_checked();
                if (!subject)
                    return OpResult::Abort;
                std::vector<pattern_binding> bindings;
                bool matched =
                    match_pattern_proto(proto(), ins.b, subject, bindings);
                freeval(subject);
                if (context_.runtime_error_count != errors_before_) {
                    free_pattern_bindings(bindings);
                    return OpResult::Abort;
                }
                if (!matched) {
                    free_pattern_bindings(bindings);
                    push(newboolval(false));
                    return OpResult::Continue;
                }
                for (pattern_binding &binding : bindings) {
                    if (direct_slots_) {
                        value_t *value = binding.value;
                        binding.value = NULL;
                        if (!assign_pattern_slot_direct(
                                ins.b, binding.name, value, true)) {
                            freeval(value);
                            free_pattern_bindings(bindings);
                            return OpResult::Abort;
                        }
                        continue;
                    }
                    struct symbol *sym = newsym(binding.name.c_str());
                    sym->val = binding.value;
                    binding.value = NULL;
                    sym->is_const = true;
                    savesym(sym);
                    assign_pattern_slot(ins.b, binding.name, sym);
                }
                if (!direct_slots_) {
                    for (const pattern_binding &binding : bindings)
                        invalidate_name_cache(binding.name.c_str());
                }
                bindings.clear();
                push(newboolval(true));
                return OpResult::Continue;
            }

            case Op::MatchBind: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                std::vector<pattern_binding> bindings;
                bool matched =
                    match_pattern_proto(proto(), ins.b, value, bindings);
                if (context_.runtime_error_count != errors_before_) {
                    free_pattern_bindings(bindings);
                    freeval(value);
                    return OpResult::Abort;
                }
                if (!matched) {
                    free_pattern_bindings(bindings);
                    yyerror("destructuring pattern did not match %s",
                            typename_of(value));
                    freeval(value);
                    return OpResult::Abort;
                }
                for (pattern_binding &binding : bindings) {
                    if (isrepeated(binding.name.c_str())) {
                        yyerror("symbol repeated %s",
                                binding.name.c_str());
                        free_pattern_bindings(bindings);
                        freeval(value);
                        return OpResult::Abort;
                    }
                }
                for (pattern_binding &binding : bindings) {
                    if (direct_slots_) {
                        value_t *bound = binding.value;
                        binding.value = NULL;
                        if (!assign_pattern_slot_direct(
                                ins.b, binding.name, bound,
                                (ins.flags & 1) != 0)) {
                            freeval(bound);
                            free_pattern_bindings(bindings);
                            freeval(value);
                            return OpResult::Abort;
                        }
                        continue;
                    }
                    struct symbol *sym = newsym(binding.name.c_str());
                    sym->val = binding.value;
                    binding.value = NULL;
                    sym->is_const = (ins.flags & 1) != 0;
                    savesym(sym);
                    assign_pattern_slot(ins.b, binding.name, sym);
                }
                if (!direct_slots_) {
                    for (const pattern_binding &binding : bindings)
                        invalidate_name_cache(binding.name.c_str());
                }
                bindings.clear();
                freeval(value);
                push(newnull());
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_error_flow_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::Yield: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                value_t *result = fiber_yield_value(value);
                if (context_.control != EVAL_CONTROL_NONE ||
                    context_.runtime_error_count != errors_before_) {
                    freeval(result);
                    return OpResult::Abort;
                }
                push(result ? result : newnull());
                return OpResult::Continue;
            }

            case Op::Fail: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (context_.control != EVAL_CONTROL_NONE) {
                    freeval(value);
                    return OpResult::Abort;
                }
                raise_fail_value(value, "fail");
                return OpResult::Abort;
            }

            case Op::Pass: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (handler_body_depth_ <= 0) {
                    yyerror("pass outside error handler");
                    freeval(value);
                    return OpResult::Abort;
                }
                if (context_.control != EVAL_CONTROL_NONE) {
                    freeval(value);
                    return OpResult::Abort;
                }
                raise_fail_value(value, "fail");
                return OpResult::Abort;
            }

            case Op::Recover: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (!has_handler(UnwindKind::Recover)) {
                    yyerror("recover outside error handler");
                    freeval(value);
                    return OpResult::Abort;
                }
                throw_unwind(UnwindKind::Recover, value);
                return OpResult::Abort;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_switch_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::IsType: {
                const Constant *c = constant_at(proto(), ins.b);
                if (!c || c->kind != ConstantKind::Type) {
                    yyerror("invalid bytecode type constant");
                    return OpResult::Abort;
                }
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (!validate_type_constraint(c->type)) {
                    freeval(value);
                    return OpResult::Abort;
                }
                struct type_constraint runtime_resolved;
                const type_constraint *effective =
                    ski::typecheck::resolve_runtime_constraint(c->type,
                                                               runtime_resolved);
                bool matched =
                    type_constraint_matches(effective, value, true);
                freeval(value);
                push(newboolval(matched));
                return OpResult::Continue;
            }

            case Op::CheckType: {
                const Constant *c = constant_at(proto(), ins.b);
                if (!c || c->kind != ConstantKind::Type) {
                    yyerror("invalid bytecode type constant");
                    return OpResult::Abort;
                }
                if (stack_.empty() || !stack_.back())
                    return OpResult::Abort;
                if (!validate_type_constraint(c->type))
                    return OpResult::Abort;
                if (c->type->detail) {
                    type_detail_validate_fn validate =
                        type_detail_validator();
                    if (validate &&
                        !validate(c->type->detail, stack_.back()))
                        return OpResult::Abort;
                }
                return OpResult::Continue;
            }

            case Op::SwitchCheck: {
                if (stack_.empty()) {
                    yyerror("internal bytecode stack underflow");
                    return OpResult::Abort;
                }
                value_t *subject = stack_.back();
                if (!ski_vm_switch_value_supported(subject)) {
                    yyerror("switch does not support %s",
                            typename_of(subject));
                    return OpResult::Abort;
                }
                return OpResult::Continue;
            }

            case Op::CaseMatch: {
                value_t *values = pop_checked();
                if (!values)
                    return OpResult::Abort;
                if (stack_.empty()) {
                    freeval(values);
                    yyerror("internal bytecode stack underflow");
                    return OpResult::Abort;
                }
                value_t *subject = stack_.back();
                if (values->type != T_list) {
                    yyerror("switch case values must be a list");
                    freeval(values);
                    return OpResult::Abort;
                }
                struct list_value_t *list = (struct list_value_t *)values;
                for (value_t *item : list->payload->items) {
                    if (!ski_vm_switch_value_supported(item)) {
                        yyerror("switch does not support %s case value",
                                typename_of(item));
                        freeval(values);
                        return OpResult::Abort;
                    }
                }
                bool matched = false;
                for (value_t *item : list->payload->items) {
                    if (value_equals(subject, item)) {
                        matched = true;
                        break;
                    }
                }
                freeval(values);
                push(newboolval(matched));
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_function_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::Closure: {
                const Constant *c = constant_at(proto(), ins.b);
                if (!c || c->kind != ConstantKind::Function ||
                    !c->function) {
                    yyerror("invalid bytecode function");
                    return OpResult::Abort;
                }
                if (!ski_vm_validate_function_params(
                        c->function->name.c_str(), c->function->sl))
                    return OpResult::Abort;
                std::shared_ptr<scope_t> closure = current_scope();
                if (closure && closure->is_global)
                    closure.reset();
                std::vector<std::shared_ptr<struct upvalue_cell>> upvalues;
                upvalues.reserve(c->function->upvalues.size());
                for (std::size_t i = 0; i < c->function->upvalues.size();
                     ++i) {
                    const std::string &name = c->function->upvalues[i];
                    const uint32_t slot =
                        i < c->function->upvalue_slots.size()
                            ? c->function->upvalue_slots[i]
                            : UINT32_MAX;
                    if (slot != UINT32_MAX && direct_slots_ &&
                        slot < slot_values_.size() &&
                        slot < proto().slots.size()) {
                        const ski::bc::SlotDesc &desc = proto().slots[slot];
                        const bool is_const =
                            desc.is_const ||
                            (slot < slot_const_.size() && slot_const_[slot]);
                        upvalues.push_back(open_cell(
                            &slot_values_[slot], &desc.type, name, is_const));
                    } else if (slot != UINT32_MAX && !direct_slots_ &&
                               slot < slot_symbols_.size() &&
                               slot_symbols_[slot]) {
                        struct symbol *sym = slot_symbols_[slot];
                        upvalues.push_back(open_cell(
                            &sym->val, &sym->type, name, sym->is_const));
                    } else {
                        upvalues.push_back(capture_upvalue(name));
                    }
                }
                value_t *function =
                    newfuncval(c->function, closure, std::move(upvalues));
                type_env_capture(
                    ((struct func_value_t *)function)->def.get());
                push(function);
                return OpResult::Continue;
            }

            case Op::BindFunc: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                const char *name = name_at(proto(), ins.b);
                if (isrepeated(name)) {
                    yyerror("symbol repeated %s", name);
                    freeval(value);
                    return OpResult::Abort;
                }
                struct symbol *sym = newsym(name);
                sym->val = value;
                sym->exported = (ins.flags & 1) != 0;
                savesym(sym);
                invalidate_name_cache(name);
                push(newnull());
                return OpResult::Continue;
            }

            case Op::BindTypeArgs: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (ins.b < proto().call_descs.size()) {
                    const ski::bc::CallDesc &desc =
                        proto().call_descs[ins.b];
                    if (!desc.type_args.empty()) {
                        if (value->type == T_func)
                            ((struct func_value_t *)value)->type_args =
                                desc.type_args;
                        else if (value->type == T_method)
                            ((struct method_value_t *)value)->type_args =
                                desc.type_args;
                    }
                }
                push(value);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }


} // namespace vm_exec
} // namespace ski
