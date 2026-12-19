#include "vm_executor.h"

#include "refvalue.h"

namespace ski {
namespace vm_exec {

Executor::OpResult Executor::run_member_read_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::GetIndex:
            case Op::GetField: {
                value_t *index = pop_checked();
                value_t *container = pop_checked();
                if (!index || !container) {
                    freeval(index);
                    freeval(container);
                    return OpResult::Abort;
                }
                value_t *result = ski_vm_read_member_value(
                    container, index, op == Op::GetField);
                freeval(container);
                freeval(index);
                return push_result(result);
            }

            case Op::GetIndexCached: {
                value_t *index = pop_checked();
                value_t *container = pop_checked();
                if (!index || !container) {
                    freeval(index);
                    freeval(container);
                    return OpResult::Abort;
                }
                ski::bc::IndexReadCacheEntry *cache = NULL;
                if (ins.b < proto().index_read_ic.size())
                    cache = &proto().index_read_ic[ins.b];
                value_t *result = read_index_cached(container, index, cache);
                freeval(container);
                freeval(index);
                return push_result(result);
            }

            case Op::GetIndexBaseCached: {
                if (ins.b >= proto().index_ops.size()) {
                    yyerror("invalid bytecode index descriptor");
                    return OpResult::Abort;
                }
                const ski::bc::IndexDesc &desc =
                    proto().index_ops[ins.b];
                if (desc.fields.size() != 1) {
                    yyerror("invalid bytecode index descriptor");
                    return OpResult::Abort;
                }
                struct symbol *base = index_base_symbol(desc);
                if (!base) {
                    yyerror("symbol not found %s",
                            desc.base_name.c_str());
                    return OpResult::Abort;
                }
                if (base->is_uninitialized) {
                    yyerror("parameter %s is used before it is "
                            "initialized",
                            desc.base_name.c_str());
                    return OpResult::Abort;
                }
                if (!base->val) {
                    if (desc.base_kind ==
                        ski::bc::IndexBaseKind::Param)
                        yyerror("parameter %s is used before it is "
                                "initialized",
                                desc.base_name.c_str());
                    else
                        yyerror("symbol not found %s",
                                desc.base_name.c_str());
                    return OpResult::Abort;
                }
                value_t *key = NULL;
                bool owns_key = false;
                if (desc.const_key != UINT32_MAX) {
                    if (desc.const_key >= proto().consts.size() ||
                        proto().consts[desc.const_key].kind !=
                            ski::bc::ConstantKind::Value ||
                        !proto().consts[desc.const_key].value) {
                        yyerror("invalid bytecode constant");
                        return OpResult::Abort;
                    }
                    key = proto().consts[desc.const_key].value.get();
                } else {
                    key = pop_checked();
                    if (!key)
                        return OpResult::Abort;
                    owns_key = true;
                }
                ski::bc::IndexReadCacheEntry *cache = NULL;
                if (desc.read_cache < proto().index_read_ic.size())
                    cache = &proto().index_read_ic[desc.read_cache];
                value_t *result = read_index_cached(base->val, key, cache);
                if (owns_key)
                    freeval(key);
                return push_result(result);
            }

            case Op::GetFieldName: {
                value_t *container = pop_checked();
                if (!container)
                    return OpResult::Abort;
                value_t *result = read_field_cached(
                    container, name_at(proto(), ins.b), member_cache(ins.b));
                freeval(container);
                return push_result(result);
            }

            case Op::GetFieldOrEnum: {
                if (ins.b >= proto().field_or_enum.size()) {
                    yyerror("invalid field-or-enum descriptor");
                    return OpResult::Abort;
                }
                const ski::bc::FieldOrEnumDesc &desc =
                    proto().field_or_enum[ins.b];
                value_t *result = NULL;
                struct symbol *base = lookupsym(desc.base.c_str());
                if (base) {
                    if (base->is_uninitialized) {
                        yyerror("parameter %s is used before it is "
                                "initialized",
                                desc.base.c_str());
                        return OpResult::Abort;
                    }
                    value_t *container = dupval(base->val);
                    if (!container)
                        return OpResult::Abort;
                    result = read_field_cached(container, desc.field.c_str(),
                                               NULL);
                    freeval(container);
                } else {
                    structtype_lookup_result lookup;
                    std::string error;
                    structtype_lookup_status status =
                        structtype_lookup_type_fallback(
                            desc.source.c_str(),
                            diag_current_source_name().c_str(),
                            diag_current_package_name().c_str(),
                            desc.base.c_str(), lookup, error);
                    if (status == STRUCTTYPE_LOOKUP_FOUND &&
                        lookup.kind == STRUCTTYPE_LOOKUP_ENUM) {
                        std::vector<std::pair<std::string, value_t *>> fields;
                        std::vector<bool> spread;
                        const std::vector<std::shared_ptr<
                            const struct type_constraint>>
                            type_args;
                        result = build_enum_value(
                            lookup.enumeration->source.c_str(),
                            lookup.enumeration->name.c_str(),
                            desc.field.c_str(), fields, spread, type_args);
                    } else if (status == STRUCTTYPE_LOOKUP_FOUND &&
                               lookup.kind == STRUCTTYPE_LOOKUP_STRUCT &&
                               desc.field == "new") {
                        result = structtype_constructor_value(
                            lookup.structure);
                        if (!result) {
                            yyerror("type %s has no constructor",
                                    desc.base.c_str());
                            return OpResult::Abort;
                        }
                    } else if (status == STRUCTTYPE_LOOKUP_AMBIGUOUS ||
                               status == STRUCTTYPE_LOOKUP_NOT_VISIBLE ||
                               status == STRUCTTYPE_LOOKUP_ERROR) {
                        yyerror("%s", error.c_str());
                    } else {
                        yyerror("symbol not found %s",
                                desc.base.c_str());
                    }
                }
                return push_result(result);
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_iter_op(Op op, const Instr &ins) {
        switch (op) {
            case Op::IterNew: {
                uint32_t desc_index = ins.a;
                if (desc_index >= proto().iters.size()) {
                    yyerror("invalid bytecode iterator");
                    return OpResult::Abort;
                }
                const ski::bc::IterDesc &desc = proto().iters[desc_index];
                value_t *iterable = pop_checked();
                if (!iterable)
                    return OpResult::Abort;
                if (!unwrap_ref_for_iteration(iterable))
                    return OpResult::Abort;

                if (iterators_.size() <= desc_index)
                    iterators_.resize(desc_index + 1);
                iterator_state &state = iterators_[desc_index];
                if (state.active) {
                    freeval(state.iterable);
                    state.iterable = NULL;
                    state.active = false;
                }
                state.key_sym = NULL;
                state.value_sym = NULL;
                state.direct = false;
                state.key_slot = UINT32_MAX;
                state.value_slot = UINT32_MAX;
                state.index = 0;
                state.count = 0;
                state.generator = false;
                state.two_vars = desc.two_vars;

                if (iterable->type == T_struct || iterable->type == T_enum) {
                    const type_def *def =
                        iterable->type == T_struct
                            ? static_cast<const type_def *>(
                                  ((struct struct_value_t *)iterable)->def)
                            : static_cast<const type_def *>(
                                  ((struct enum_value_t *)iterable)->def);
                    std::shared_ptr<function_def> method;
                    if (!def ||
                        !structtype_find_iter_method(def, method)) {
                        yyerror("type %s does not implement Iterable",
                                def ? def->name.c_str() : "value");
                        freeval(iterable);
                        return OpResult::Abort;
                    }
                    struct func_value_t function;
                    function.type = T_func;
                    function.def = method;
                    std::vector<value_t *> call_args;
                    call_args.push_back(iterable);
                    value_t *result = ski_vm_call_value_args(
                        (value_t *)&function, std::move(call_args));
                    if (!result || g_interrupted ||
                        context_.control != EVAL_CONTROL_NONE ||
                        context_.runtime_error_count != errors_before_) {
                        freeval(result);
                        return OpResult::Abort;
                    }
                    iterable = result;
                }

                if (fiber_is_generator(iterable)) {
                    if (desc.two_vars) {
                        yyerror("two-variable for-in requires dict, "
                                "got generator");
                        freeval(iterable);
                        return OpResult::Abort;
                    }
                    state.generator = true;
                    state.iterable = iterable;
                } else {
                    if (iterable->type == T_deque || iterable->type == T_heap ||
                        iterable->type == T_set) {
                        struct list_value_t *materialized = newlistval();
                        std::vector<value_t *> items;
                        if (iterable->type == T_deque)
                            deque_items_in_order(
                                ((struct deque_value_t *)iterable)
                                    ->payload.get(),
                                items);
                        else if (iterable->type == T_heap)
                            heap_items_level_order(
                                ((struct heap_value_t *)iterable)
                                    ->payload.get(),
                                items);
                        else
                            set_values_in_order(
                                ((struct set_value_t *)iterable)
                                    ->payload.get(),
                                items);
                        materialized->payload->items.reserve(items.size());
                        for (value_t *item : items)
                            materialized->payload->items.push_back(
                                dupval(item));
                        freeval(iterable);
                        iterable = (value_t *)materialized;
                    }

                    if (iterable->type == T_list)
                        state.count =
                            ((struct list_value_t *)iterable)
                                ->payload->items.size();
                    else if (iterable->type == T_dict)
                        state.count =
                            ((struct dict_value_t *)iterable)
                                ->payload->items.size();
                    else if (iterable->type == T_string)
                        state.count = string_length(
                            (struct string_value_t *)iterable);
                    else if (iterable->type == T_bytes)
                        state.count = ((struct bytes_value_t *)iterable)
                                          ->value.size();
                    else {
                        yyerror("cannot iterate %s", typename_of(iterable));
                        freeval(iterable);
                        return OpResult::Abort;
                    }

                    if (desc.two_vars && iterable->type != T_dict) {
                        yyerror("two-variable for-in requires dict, "
                                "got %s", typename_of(iterable));
                        freeval(iterable);
                        return OpResult::Abort;
                    }
                    if (desc.two_vars &&
                        desc.key_name == desc.value_name) {
                        yyerror("loop variable repeated: %s",
                                desc.key_name.c_str());
                        freeval(iterable);
                        return OpResult::Abort;
                    }

                    state.iterable = iterable;
                }

                state.direct = direct_slots_;
                if (direct_slots_) {
                    state.key_slot = desc.key_slot;
                    state.value_slot = desc.value_slot;
                    if (state.key_slot < slot_values_.size()) {
                        freeval(slot_values_[state.key_slot]);
                        slot_values_[state.key_slot] = NULL;
                    }
                    if (desc.two_vars &&
                        state.value_slot < slot_values_.size()) {
                        freeval(slot_values_[state.value_slot]);
                        slot_values_[state.value_slot] = NULL;
                    }
                } else {
                    struct symbol *key_sym = newsym(desc.key_name.c_str());
                    key_sym->val = NULL;
                    savesym(key_sym);
                    state.key_sym = key_sym;
                    if (desc.key_slot != UINT32_MAX &&
                        desc.key_slot < slot_symbols_.size())
                        slot_symbols_[desc.key_slot] = key_sym;
                    if (desc.two_vars) {
                        struct symbol *value_sym =
                            newsym(desc.value_name.c_str());
                        value_sym->val = NULL;
                        savesym(value_sym);
                        state.value_sym = value_sym;
                        if (desc.value_slot != UINT32_MAX &&
                            desc.value_slot < slot_symbols_.size())
                            slot_symbols_[desc.value_slot] = value_sym;
                    }
                }
                state.active = true;
                if (vm_stats_enabled &&
                    iterators_.size() > vm_stats.max_iterator_depth)
                    vm_stats.max_iterator_depth = iterators_.size();
                invalidate_name_cache(desc.key_name.c_str());
                if (desc.two_vars)
                    invalidate_name_cache(desc.value_name.c_str());
                return OpResult::Continue;
            }

            case Op::IterNext: {
                uint32_t desc_index = ins.a;
                if (desc_index >= iterators_.size()) {
                    yyerror("invalid bytecode iterator");
                    return OpResult::Abort;
                }
                iterator_state &state = iterators_[desc_index];
                if (!state.active || (!state.direct && !state.key_sym)) {
                    pc_ = ins.b;
                    return OpResult::Continue;
                }

                if (state.generator) {
                    generator_ptr generator;
                    if (!get_generator_value(state.iterable, generator))
                        return OpResult::Abort;
                    value_t *item = NULL;
                    bool done = false;
                    if (!generator_next_value(generator, NULL, item, done)) {
                        freeval(item);
                        return OpResult::Abort;
                    }
                    if (done) {
                        freeval(item);
                        pc_ = ins.b;
                        return OpResult::Continue;
                    }
                    if (state.direct) {
                        if (state.key_slot < slot_values_.size()) {
                            freeval(slot_values_[state.key_slot]);
                            slot_values_[state.key_slot] = item;
                        } else {
                            freeval(item);
                        }
                    } else {
                        freeval(state.key_sym->val);
                        state.key_sym->val = item;
                    }
                    ++state.index;
                    return OpResult::Continue;
                }

                if (state.index >= state.count) {
                    pc_ = ins.b;
                    return OpResult::Continue;
                }

                value_t *item = NULL;
                value_t *second = NULL;
                size_t index = state.index;
                if (state.iterable->type == T_list) {
                    item = dupval(((struct list_value_t *)state.iterable)
                                      ->payload->items[index]);
                } else if (state.iterable->type == T_dict) {
                    struct dict_value_t *dict =
                        (struct dict_value_t *)state.iterable;
                    if (state.two_vars) {
                        item = dupval(dict->payload->items[index].first);
                        second =
                            dupval(dict->payload->items[index].second);
                    } else {
                        struct list_value_t *pair = newtupleval();
                        pair->payload->items.push_back(
                            dupval(dict->payload->items[index].first));
                        pair->payload->items.push_back(
                            dupval(dict->payload->items[index].second));
                        item = (value_t *)pair;
                    }
                } else if (state.iterable->type == T_string) {
                    unsigned int codepoint = 0;
                    if (!string_codepoint_at(
                            (struct string_value_t *)state.iterable, index,
                            codepoint)) {
                        yyerror("invalid UTF-8 string iteration");
                        return OpResult::Abort;
                    }
                    item = newcharval(codepoint);
                } else {
                    item = newbyteval(
                        (unsigned char)((struct bytes_value_t *)state.iterable)
                            ->value[index]);
                }

                if (state.direct) {
                    if (state.key_slot < slot_values_.size()) {
                        freeval(slot_values_[state.key_slot]);
                        slot_values_[state.key_slot] = item;
                    } else {
                        freeval(item);
                    }
                    if (state.two_vars &&
                        state.value_slot < slot_values_.size()) {
                        freeval(slot_values_[state.value_slot]);
                        slot_values_[state.value_slot] = second;
                    } else {
                        freeval(second);
                    }
                } else {
                    freeval(state.key_sym->val);
                    state.key_sym->val = item;
                    if (state.two_vars && state.value_sym) {
                        freeval(state.value_sym->val);
                        state.value_sym->val = second;
                    } else {
                        freeval(second);
                    }
                }
                ++state.index;
                return OpResult::Continue;
            }

            case Op::IterEnd: {
                uint32_t desc_index = ins.a;
                if (desc_index < iterators_.size()) {
                    iterator_state &state = iterators_[desc_index];
                    freeval(state.iterable);
                    state.iterable = NULL;
                    state.active = false;
                    state.direct = false;
                    state.key_slot = UINT32_MAX;
                    state.value_slot = UINT32_MAX;
                    state.key_sym = NULL;
                    state.value_sym = NULL;
                }
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }


} // namespace vm_exec
} // namespace ski
