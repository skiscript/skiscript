#include "vm_executor.h"

namespace ski {
namespace vm_exec {

VmFrameView Executor::make_frame_view(){
    VmFrameView view;
    view.proto = &proto_ptr_;
    view.pc = &pc_;
    view.scope_mark = &scope_mark_;
    view.frame_stack_base = &frame_stack_base_;
    view.errors_before = &errors_before_;
    view.saved_handler_depth = &saved_handler_depth_;
    view.handler_body_depth = &handler_body_depth_;
    view.context = &context_;
    view.diag_frames = &diag_frames_;
    view.name_scope_generation = &name_scope_generation_;
    view.param_pool_safe = &param_pool_safe_;
    view.slot_pool_safe = &slot_pool_safe_;
    view.direct_params = &direct_params_;
    view.direct_slots = &direct_slots_;
    view.frame_scope_pushed = &frame_scope_pushed_;
    view.block_scopes = &block_scopes_;
    view.skipped_scopes = &skipped_scopes_;
    view.current_def = &current_def_;
    view.name_cache = &name_cache_;
    view.param_symbols = &param_symbols_;
    view.param_values = &param_values_;
    view.slot_symbols = &slot_symbols_;
    view.slot_values = &slot_values_;
    view.slot_const = &slot_const_;
    view.open_upvalues = &open_upvalues_;
    view.iterators = &iterators_;
    view.defer_scopes = &defer_scopes_;
    view.handlers = &handlers_;
    view.saved_states = &saved_states_;
    view.name_cache_pool = &name_cache_pool_;
    view.param_symbols_pool = &param_symbols_pool_;
    view.param_values_pool = &param_values_pool_;
    view.slot_symbols_pool = &slot_symbols_pool_;
    view.slot_values_pool = &slot_values_pool_;
    return view;
}

void Executor::save_current_state(bool save_package, bool save_source){
    save_vm_frame(make_frame_view(), save_package, save_source);
}

void Executor::restore_state(SavedVmState state){
    restore_vm_frame(make_frame_view(), std::move(state));
}

void Executor::unwind_one_fast_frame(){
    if (saved_states_.empty())
        return;
    discard_handlers();
    run_all_defers();
    free_iterators();
    close_upvalues();
    while (stack_.size() > frame_stack_base_) {
        freeval(stack_.back());
        stack_.pop_back();
    }
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);
    while (diag_frames_ > 0) {
        diag_pop_call();
        --diag_frames_;
    }
    if (context_.vm_call_depth > 0)
        --context_.vm_call_depth;
    SavedVmState state = std::move(saved_states_.back());
    saved_states_.pop_back();
    restore_state(std::move(state));
}

void Executor::unwind_fast_frames(){
    while (!saved_states_.empty())
        unwind_one_fast_frame();
}

bool Executor::proto_can_frame(const Proto &proto){
    /* The compiler folds the opcode scan into a single flag. */
    return !proto.fast_frame_blocked;
}

bool Executor::frame_needs_scope(const Proto &proto){
    if (proto.is_generator || proto.uses_names || proto.has_closures ||
        proto.uses_handlers || proto.uses_defers || proto.uses_slots)
        return true;
    /* Pattern binding and iterators define symbols in the frame scope. */
    if (!proto.param_patterns.empty() || !proto.patterns.empty() ||
        !proto.iters.empty())
        return true;
    return !proto.params_direct;
}

void Executor::setup_frame_scopes(){
    const Proto &p = proto();
    /* Symbol-backed params/slots (pools disabled) also need the scope. */
    frame_scope_pushed_ =
        frame_needs_scope(p) || !direct_params_ ||
        (!p.slots.empty() && !direct_slots_);
    if (frame_scope_pushed_)
        ski_vm_eval_push_closure_scope(current_def_->closure);

    /* Blocks only need a runtime scope when their locals are not direct
     * slots (no name lookups, closures, handlers, patterns or iterators
     * can observe it). */
    const bool direct_frame = (direct_slots_ || p.slots.empty()) &&
                              direct_params_ && slot_pool_safe_;
    block_scopes_ = !(direct_frame && !p.uses_names &&
                      p.param_patterns.empty() && p.patterns.empty() &&
                      p.iters.empty());
    skipped_scopes_ = 0;
}

bool Executor::try_tail_call(value_t *callee, value_t **args, size_t argc){
    if (saved_states_.empty())
        return false;
    const std::string *caller_source =
        diag_intern_source(diag_current_source_name());
    for (const std::vector<defer_record> &scope : defer_scopes_)
        if (!scope.empty())
            return false;
    if (!handlers_.empty() || !iterators_.empty() ||
        handler_body_depth_ != 0)
        return false;

    std::shared_ptr<function_def> def;
    ProtoPtr proto;
    if (!fast_call_target(callee, args, argc, def, proto))
        return false;
    if (stack_.size() != frame_stack_base_)
        return false;

    function_code *code = def->code.get();
    /* Destructuring parameters are bound into slots after the frame is
     * reset below, so reuse the regular call path instead. */
    if (has_pattern_params(code))
        return false;
    const char *name = code->name.empty() ? "<anonymous>"
                                          : code->name.c_str();
    int line = g_error_line > 0 ? g_error_line : code->def_line;
    int column = g_error_line > 0 ? g_error_column : code->def_column;

    close_upvalues();
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);

    current_private_package = &code->package;
    current_def_ = std::move(def);
    proto_ptr_ = proto.get();
    if (!code->package.empty())
        diag_set_package_name(code->package);
    if (!code->source.empty())
        diag_set_source_name(code->source);
    param_pool_safe_ = proto->params_direct &&
                       !proto->has_closures && !proto->uses_defers &&
                       vm_param_pool_enabled();
    direct_params_ = proto->params_direct &&
                     vm_param_pool_enabled();
    direct_slots_ = !proto->slots.empty() &&
                    proto->slots_direct_safe &&
                    vm_slot_pool_enabled();
    slot_pool_safe_ = proto->params_direct &&
                      !proto->has_closures && !proto->uses_defers &&
                      !proto->uses_handlers &&
                      vm_slot_pool_enabled();
    pc_ = 0;
    errors_before_ = context_.runtime_error_count;
    handler_body_depth_ = 0;
    context_.handler_depth = 0;
    if (proto->uses_names)
        name_cache_.assign(proto->consts.size(), NameCacheSlot{});
    else
        name_cache_.clear();
    name_scope_generation_ = 0;
    param_symbols_.clear();
    param_symbols_.reserve((size_t)code->nparams);
    slot_symbols_.clear();
    if (direct_slots_) {
        slot_values_.assign(proto->slots.size(), NULL);
        slot_const_.assign(proto->slots.size(), 0);
    } else
        slot_symbols_.assign(proto->slots.size(), NULL);
    handlers_.clear();
    iterators_.clear();
    defer_scopes_.clear();
    if (proto->uses_defers)
        defer_scopes_.emplace_back();

    setup_frame_scopes();
    /* The tail call reuses this frame: replace its type environment. */
    type_env_truncate(saved_states_.back().type_env_depth);
    type_env_push(code->is_method && argc > 0 ? args[0] : nullptr, code,
                  nullptr, &current_def_->type_env);
    if (!bind_fast_arguments(code, args, argc))
        return false;
    if (diag_frames_ < 64) {
        diag_push_call(name, caller_source, line, column);
        ++diag_frames_;
    }
    return true;
}

void Executor::free_iterators(){
    for (iterator_state &state : iterators_) {
        freeval(state.iterable);
        state.iterable = NULL;
    }
    iterators_.clear();
}

value_t *Executor::fast_frame_return(value_t *value, bool &completed){
    completed = false;
    if (is_control(value)) {
        freeval(value);
        return abort_control(value);
    }
    if (context_.runtime_error_count != errors_before_ ||
        context_.control != EVAL_CONTROL_NONE) {
        freeval(value);
        return abort_error();
    }
    if (value && current_def_ && current_def_->code) {
        value = coerce_return_ref(current_def_->code->ret_type.get(), value);
        if (!value)
            return abort_error();
    }
    if (value && value->type != T_null && current_def_ && current_def_->code &&
        current_def_->code->ret_type &&
        (current_def_->code->ret_type->kind == TYPE_BYTE ||
         current_def_->code->ret_type->kind == TYPE_INT ||
         current_def_->code->ret_type->kind == TYPE_CHAR ||
         current_def_->code->ret_type->kind == TYPE_FLOAT ||
         current_def_->code->ret_type->kind == TYPE_VAR)) {
        value = coerce_store_value(current_def_->code->ret_type.get(), NULL,
                                   value);
        if (!value)
            return abort_error();
    }
    discard_handlers();
    run_all_defers();
    free_iterators();
    if (context_.runtime_error_count != errors_before_ ||
        context_.control != EVAL_CONTROL_NONE) {
        freeval(value);
        return abort_error();
    }
    close_upvalues();
    while (stack_.size() > frame_stack_base_) {
        freeval(stack_.back());
        stack_.pop_back();
    }
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);
    while (diag_frames_ > 0) {
        diag_pop_call();
        --diag_frames_;
    }
    if (context_.vm_call_depth > 0)
        --context_.vm_call_depth;
    if (context_.runtime_error_count != errors_before_ ||
        context_.control != EVAL_CONTROL_NONE) {
        freeval(value);
        return abort_error();
    }
    SavedVmState state = std::move(saved_states_.back());
    saved_states_.pop_back();
    restore_state(std::move(state));
    push(value);
    completed = true;
    return NULL;
}

bool match_exhaustive(const Proto &proto, uint32_t arms_index,
                      value_t *subject) {
    if (!subject || subject->type != T_enum)
        return true;
    if (arms_index >= proto.match_arms.size())
        return false;
    struct enum_value_t *instance = (struct enum_value_t *)subject;
    enum_def *def = instance->def;
    if (!def || def->variants.empty())
        return true;

    std::vector<bool> covered(def->variants.size(), false);
    for (const ski::bc::MatchArmDesc &arm : proto.match_arms[arms_index]) {
        if (arm.pattern == UINT32_MAX)
            return true;
        if (arm.has_guard)
            continue;
        if (Executor::pattern_covers_all_desc(proto, def, subject,
                                             arm.pattern))
            return true;
        Executor::collect_enum_variants_desc(proto, def, arm.pattern,
                                            covered);
    }

    std::string missing;
    for (size_t i = 0; i < def->variants.size(); ++i) {
        if (covered[i])
            continue;
        if (!missing.empty())
            missing += ", ";
        missing += def->name + "." + def->variants[i].name;
    }
    if (missing.empty())
        return true;

    yyerror("match is not exhaustive: missing %s", missing.c_str());
    return false;
}

bool Executor::match_exhaustive_desc(uint32_t arms_index, value_t *subject){
    return match_exhaustive(proto(), arms_index, subject);
}


bool Executor::has_handler(UnwindKind kind) const{
    for (const handler_state &handler : handlers_) {
        if (handler.kind == kind)
            return true;
    }
    return false;
}

value_t *Executor::end_handler_capture(handler_state &handler){
    if (!handler.capture)
        return NULL;
    handler.capture = false;
    eval_capture_result result = ski_vm_eval_capture_end(handler.snapshot);
    return result.error;
}

void Executor::discard_handlers(){
    while (!handlers_.empty()) {
        value_t *error = end_handler_capture(handlers_.back());
        freeval(error);
        handlers_.pop_back();
    }
    handler_body_depth_ = 0;
    context_.handler_depth = saved_handler_depth_;
}

value_t *Executor::run_defer(const defer_record &record){
    if (!record.proto) {
        yyerror("invalid defer");
        return NULL;
    }
    std::shared_ptr<function_def> def =
        std::make_shared<function_def>();
    def->upvalues = record.upvalues;
    Executor executor(*record.proto, std::move(def));
    return executor.run();
}

void Executor::run_defer_scope(std::vector<defer_record> &records){
    if (records.empty())
        return;

    int pending = static_cast<int>(records.size());
    if (context_.vm_defer_count >= pending)
        context_.vm_defer_count -= pending;
    else
        context_.vm_defer_count = 0;

    std::vector<defer_record> defers = std::move(records);
    records.clear();

    eval_control_kind saved_control = context_.control;
    value_t *saved_value = context_.control_value;
    context_.control = EVAL_CONTROL_NONE;
    context_.control_value = NULL;

    bool saved_capture = context_.capture_errors;
    if (saved_control != EVAL_CONTROL_NONE)
        context_.capture_errors = false;

    eval_control_kind pending_control = EVAL_CONTROL_NONE;
    value_t *pending_value = NULL;

    for (size_t i = defers.size(); i > 0; --i) {
        value_t *result = run_defer(defers[i - 1]);
        if (is_control(result)) {
            freeval(result);
            yyerror("defer expression cannot return, break, or continue");
            continue;
        }
        freeval(result);
        if (context_.control == EVAL_CONTROL_NONE)
            continue;

        if (pending_control != EVAL_CONTROL_NONE ||
            (saved_control != EVAL_CONTROL_NONE &&
             saved_control != EVAL_CONTROL_CLOSE)) {
            if (context_.control == EVAL_CONTROL_FAIL) {
                yyerror("error in defer: %s",
                        error_message_of(context_.control_value).c_str());
            } else {
                yyerror("error in defer: recover outside error handler");
            }
            freeval(context_.control_value);
            context_.control_value = NULL;
            context_.control = EVAL_CONTROL_NONE;
            continue;
        }

        pending_control = context_.control;
        pending_value = context_.control_value;
        context_.control = EVAL_CONTROL_NONE;
        context_.control_value = NULL;
        context_.capture_errors = false;
    }

    if (saved_control == EVAL_CONTROL_CLOSE &&
        pending_control == EVAL_CONTROL_FAIL) {
        freeval(saved_value);
        context_.control = pending_control;
        context_.control_value = pending_value;
    } else if (saved_control != EVAL_CONTROL_NONE) {
        freeval(pending_value);
        context_.control = saved_control;
        context_.control_value = saved_value;
    } else if (pending_control != EVAL_CONTROL_NONE) {
        context_.control = pending_control;
        context_.control_value = pending_value;
    }

    context_.capture_errors = saved_capture;
}

void Executor::run_all_defers(){
    while (!defer_scopes_.empty()) {
        run_defer_scope(defer_scopes_.back());
        defer_scopes_.pop_back();
    }
}

void Executor::pop_scopes_with_defers(size_t mark){
    while (context_.scopes.restore_stack.size() > mark) {
        if (defer_scopes_.size() > 1) {
            run_defer_scope(defer_scopes_.back());
            defer_scopes_.pop_back();
        }
        close_scope_upvalues(topscope());
        ski_vm_eval_popscope();
    }
}

bool Executor::dispatch_unwind(vm_unwind &unwind){
    for (size_t i = handlers_.size(); i > 0; --i) {
        if (handlers_[i - 1].kind != unwind.kind)
            continue;

        handler_state handler = handlers_[i - 1];
        for (size_t j = handlers_.size(); j > i; --j) {
            value_t *error = end_handler_capture(handlers_[j - 1]);
            freeval(error);
        }
        value_t *captured = end_handler_capture(handlers_[i - 1]);
        if (!unwind.value)
            unwind.value = captured;
        else
            freeval(captured);
        handlers_.resize(i - 1);

        while (stack_.size() > handler.stack_depth) {
            freeval(stack_.back());
            stack_.pop_back();
        }
        pop_scopes_with_defers(handler.scope_depth);

        handler_body_depth_ = handler.handler_body_depth;
        context_.handler_depth = handler.eval_handler_depth;

        value_t *value = unwind.value;
        if (!value)
            value = newerrorval("runtime", "runtime error");
        push(value);
        pc_ = handler.target;
        return true;
    }

    freeval(unwind.value);
    unwind.value = NULL;
    return false;
}

void Executor::raise_fail_value(value_t *value, const char *kind){
    value_t *error = normalize_error(value, kind);
    eval_annotate_error(error);
    if (has_handler(UnwindKind::Fail))
        throw_unwind(UnwindKind::Fail, error);
    ski_vm_eval_raise(error);
}

value_t *Executor::abort_control(value_t *control){
    unwind_fast_frames();
    discard_handlers();
    run_all_defers();
    close_upvalues();
    free_stack(stack_);
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);
    return control;
}

value_t *Executor::abort_error(){
    while (true) {
        if (context_.control != EVAL_CONTROL_CLOSE) {
            if (context_.control == EVAL_CONTROL_FAIL &&
                has_handler(UnwindKind::Fail)) {
                value_t *error =
                    ski_vm_take_eval_control(EVAL_CONTROL_FAIL);
                if (!error)
                    error = newerrorval("fail", "");
                throw_unwind(UnwindKind::Fail, error);
            }
            if (context_.control == EVAL_CONTROL_RECOVER &&
                has_handler(UnwindKind::Recover)) {
                value_t *value =
                    ski_vm_take_eval_control(EVAL_CONTROL_RECOVER);
                throw_unwind(UnwindKind::Recover, value);
            }
            if (context_.control == EVAL_CONTROL_NONE &&
                has_handler(UnwindKind::Fail)) {
                value_t *error = eval_build_error(
                    context_.has_captured_error
                        ? context_.captured_error
                        : std::string("runtime error"),
                    context_.captured_source, context_.captured_line,
                    context_.captured_column, context_.captured_trace);
                throw_unwind(UnwindKind::Fail, error);
            }
        }
        if (saved_states_.empty())
            break;
        unwind_one_fast_frame();
    }

    discard_handlers();
    run_all_defers();
    close_upvalues();
    free_stack(stack_);
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);
    return NULL;
}

value_t *Executor::finish(){
    unwind_fast_frames();
    value_t *result = NULL;
    if (!stack_.empty()) {
        result = stack_.back();
        stack_.pop_back();
    }
    discard_handlers();
    run_all_defers();
    close_upvalues();
    free_stack(stack_);
    recycle_params();
    recycle_slots();
    pop_scopes_to(scope_mark_);

    if (context_.control != EVAL_CONTROL_NONE) {
        freeval(result);
        return NULL;
    }
    if (context_.runtime_error_count != errors_before_) {
        freeval(result);
        return NULL;
    }
    return result ? result : newnull();
}

bool Executor::compare_result(int op, int cmp){
    switch (op) {
        case 1: return cmp > 0;
        case 2: return cmp < 0;
        case 3: return cmp != 0;
        case 4: return cmp == 0;
        case 5: return cmp >= 0;
        case 6: return cmp <= 0;
        default: return false;
    }
}


Executor::~Executor() {
    if (gc_roots_registered_)
        gc_roots_pop(context_.scopes, gc_root_mark_);
    if (!saved_states_.empty())
        unwind_fast_frames();
    free_stack(stack_);
    close_upvalues();
    for (value_t *value : param_values_)
        freeval(value);
    param_values_.clear();
    for (value_t *value : slot_values_)
        freeval(value);
    slot_values_.clear();
    for (iterator_state &state : iterators_) {
        freeval(state.iterable);
        state.iterable = NULL;
    }
    while (!handlers_.empty()) {
        value_t *error = end_handler_capture(handlers_.back());
        freeval(error);
        handlers_.pop_back();
    }
    for (std::vector<defer_record> &scope : defer_scopes_) {
        if (context_.vm_defer_count >= (int)scope.size())
            context_.vm_defer_count -= (int)scope.size();
        else
            context_.vm_defer_count = 0;
    }
    defer_scopes_.clear();
    for (struct symbol *sym : param_symbol_pool_)
        std::free(sym);
    param_symbol_pool_.clear();
    for (struct symbol *sym : slot_symbol_pool_)
        std::free(sym);
    slot_symbol_pool_.clear();
    context_.handler_depth = saved_handler_depth_;
}

} // namespace vm_exec
} // namespace ski

bool ski_vm_match_exhaustive(const ski::bc::Proto &proto,
                             uint32_t arms_index, value_t *subject) {
    return ski::vm_exec::match_exhaustive(proto, arms_index, subject);
}

bool ski_vm_match_pattern(const ski::bc::Proto &proto,
                          uint32_t pattern_index, value_t *subject,
                          std::vector<pattern_binding> &bindings) {
    return ski::vm_exec::Executor::match_pattern_proto(
        proto, pattern_index, subject, bindings);
}
