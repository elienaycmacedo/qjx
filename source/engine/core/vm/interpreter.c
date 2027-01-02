/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
#ifdef ENABLE_DUMPS // JS_DUMP_BYTECODE_*
static void dump_single_byte_code(JSContext *ctx, const uint8_t *pc,
                                  JSFunctionBytecode *b, int start_pos);
static void print_func_name(JSFunctionBytecode *b);
#endif

static bool needs_backtrace(JSValue exc)
{
    return can_store_error_stack(exc) || can_add_backtrace(exc);
}

/* argv[] is modified if (flags & JS_CALL_FLAG_COPY_ARGV) = 0. */
static JSValue js_function_call(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv);

/* Proper tail calls. A strict function that calls another one in tail position
   does not do it: it leaves the function, its 'this' and its arguments in
   rt->tail_call and returns JS_TAIL_CALL, which is an exception for the quick
   test of the callers of js_call_frame(). Whoever called it then does the
   call, with the frame already gone. JS_CallInternal() hides all of this.

   It costs more than an ordinary call and the backtraces lose the function, so
   it is done only when some stack is already in use (rt->tail_limit): a loop of
   tail calls soon gets there, and from then on needs no more. */
#define JS_TAIL_CALL JS_MKVAL(JS_TAG_EXCEPTION, 1)

static inline bool js_is_tail_call(JSValueConst val)
{
    return unlikely(JS_IsException(val)) && JS_VALUE_GET_INT(val) == 1;
}

/* true if a call in tail position can be done by the caller. Goes through
   Function.prototype.call(): *pskip says how many times */
static bool js_tail_callable(JSValueConst func, JSValueConst this_val,
                             int argc, JSValue *argv, int *pskip)
{
    JSObject *p;
    int skip = 0;

    for (;;) {
        if (JS_VALUE_GET_TAG(func) != JS_TAG_OBJECT)
            return false;
        p = JS_VALUE_GET_OBJ(func);
        if (p->class_id == JS_CLASS_BYTECODE_FUNCTION) {
            *pskip = skip;
            return true;
        }
        if (p->class_id != JS_CLASS_C_FUNCTION ||
            p->u.cfunc.c_function.generic != js_function_call)
            return false;
        func = this_val;
        this_val = skip < argc ? argv[skip] : JS_UNDEFINED;
        skip++;
    }
}

/* Takes ownership of the values and returns true if the call can be left to the
   caller. The list of the function, 'this' and the arguments loses its first
   element for each Function.prototype.call() */
static no_inline bool js_set_tail_call(JSContext *ctx, JSValue func, JSValue this_val,
                                       int argc, JSValue *argv)
{
    JSTailCall *t = &ctx->rt->tail_call;
    JSValue *tab, val;
    int i, count, skip;

    if (!js_tail_callable(func, this_val, argc, argv, &skip))
        return false;
    count = max_int(argc + 2 - skip, 2);
    if (count > t->size) {
        tab = js_realloc_rt(ctx->rt, t->tab, sizeof(tab[0]) * max_int(count, 8));
        if (!tab)
            return false;
        t->tab = tab;
        t->size = max_int(count, 8);
    }
    for (i = 0; i < count + skip; i++) {
        val = i == 0 ? func : i == 1 ? this_val :
            i - 2 < argc ? argv[i - 2] : JS_UNDEFINED;
        if (i < skip)
            JS_FreeValue(ctx, val);
        else
            t->tab[i - skip] = val;
    }
    t->count = count;
    return true;
}

/* For each comparison opcode, which outcomes of comparing two ints make it true: bit 0 when the
   first is less, bit 1 when they are equal, bit 2 when it is greater. Indexed by opcode - OP_lt. */
static const uint8_t js_cmp_int_mask[OP_strict_neq - OP_lt + 1] = {
    [OP_lt - OP_lt] = 1, [OP_lte - OP_lt] = 3, [OP_gt - OP_lt] = 4, [OP_gte - OP_lt] = 6,
    [OP_eq - OP_lt] = 2, [OP_neq - OP_lt] = 5, [OP_strict_eq - OP_lt] = 2, [OP_strict_neq - OP_lt] = 5,
};

/* the result of comparison opcode cmp on doubles */
static inline bool js_cmp_double(int cmp, double a, double b)
{
    switch(cmp) {
    case OP_lt: return a < b;
    case OP_lte: return a <= b;
    case OP_gt: return a > b;
    case OP_gte: return a >= b;
    case OP_eq: case OP_strict_eq: return a == b;
    default: return a != b;
    }
}

/* comparison opcode cmp on sp[-2] and sp[-1], which it frees: the result, or -1 on an
   exception (both are then freed too) */
static no_inline int js_cmp_slow(JSContext *ctx, JSValue *sp, int cmp)
{
    int ret;

    switch(cmp) {
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
        ret = js_relational_slow(ctx, sp, cmp);
        break;
    case OP_eq: case OP_neq:
        ret = js_eq_slow(ctx, sp, cmp == OP_neq);
        break;
    default:
        ret = js_strict_eq_slow(ctx, sp, cmp == OP_strict_neq);
        break;
    }
    if (ret)
        return -1;
    return JS_VALUE_GET_INT(sp[-2]);
}

/* whether v is a number, int or float64, and its value as a double */
static inline bool js_value_is_number(JSValueConst v)
{
    int tag = JS_VALUE_GET_NORM_TAG(v);
    return tag == JS_TAG_INT || tag == JS_TAG_FLOAT64;
}

static inline double js_number_to_double(JSValueConst v)
{
    /* the float test first, as a branch: written as a select, the compiler computes
       both conversions and the comparisons that use this run about 3x slower */
    if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(v)))
        return JS_VALUE_GET_FLOAT64(v);
    return JS_VALUE_GET_INT(v);
}

static JSValue js_call_frame(JSContext *caller_ctx, JSValueConst func_obj,
                             JSValueConst this_obj, JSValueConst new_target,
                             int argc, JSValueConst *argv, int flags);

/* the same for f(...args), with the function, 'this' and the array in tab[].
   JS_UNDEFINED if it cannot be done */
static no_inline JSValue js_set_tail_apply(JSContext *ctx, JSValue *tab)
{
    JSValue *args;
    uint32_t len, i;
    int skip;
    bool ok;

    if (!js_tail_callable(tab[0], tab[1], 0, NULL, &skip) || skip != 0)
        return JS_UNDEFINED;
    args = build_arg_list(ctx, &len, tab[2]);
    if (!args)
        return JS_EXCEPTION;
    ok = js_set_tail_call(ctx, tab[0], tab[1], len, args);
    if (!ok) {
        for (i = 0; i < len; i++)
            JS_FreeValue(ctx, args[i]);
    }
    js_free(ctx, args);
    if (!ok)
        return JS_UNDEFINED;
    JS_FreeValue(ctx, tab[2]);
    return JS_TAIL_CALL;
}

static no_inline JSValue js_do_tail_call(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSTailCall cur, spare = { 0 };
    JSValue ret;
    int i;

    do {
        /* the function uses its arguments while it prepares the next call */
        cur = rt->tail_call;
        rt->tail_call = spare;
        ret = js_call_frame(ctx, cur.tab[0], cur.tab[1], JS_UNDEFINED,
                               cur.count - 2, vc(cur.tab + 2), 0);
        for (i = 0; i < cur.count; i++)
            JS_FreeValue(ctx, cur.tab[i]);
        spare = cur;
    } while (js_is_tail_call(ret));
    /* keep one buffer for the next time */
    if (rt->tail_call.tab)
        js_free_rt(rt, spare.tab);
    else
        rt->tail_call = spare;
    return ret;
}

static inline JSValue JS_CallInternal(JSContext *ctx, JSValueConst func_obj,
                                      JSValueConst this_obj, JSValueConst new_target,
                                      int argc, JSValueConst *argv, int flags)
{
    JSValue ret = js_call_frame(ctx, func_obj, this_obj, new_target, argc, argv, flags);
    if (js_is_tail_call(ret))
        ret = js_do_tail_call(ctx);
    return ret;
}

/* The interpreter is a chain of tail calls: each opcode has a handler that ends by
   jumping to the handler of the next opcode, so the stack pointer, the program counter
   and the frame stay in registers from one opcode to the next. A handler receives pc
   just past its opcode. */
typedef struct JSInterpFrame {
    JSContext *caller_ctx;
    JSValueConst func_obj;
    JSValueConst this_obj;
    JSValueConst new_target;
    int argc;
    JSValueConst *argv;
    int flags;
    JSFunctionBytecode *b;
    JSStackFrame *sf;
    JSValue *local_buf;
    JSValue *stack_buf;
    JSValue *arg_buf;
    JSVarRef **var_refs;
    bool throwing;
#ifdef WIRCH_JIT
    JSValue *jit_sp; /* where the machine code leaves the stack pointer (core/vm/jit.c) */
#endif
} JSInterpFrame;

#define JS_OP_FN(name) JSValue __attribute__((preserve_none)) name(JSContext *ctx, JSValue *sp, uint8_t *pc, JSInterpFrame *f, JSValue *var_buf)
typedef JS_OP_FN((*JSOpHandler));
static JS_OP_FN(js_op_step);
static const JSOpHandler js_op_table[256];
#ifdef WIRCH_JIT
static uint8_t *js_jit_call(JSContext *ctx, JSInterpFrame *f, JSValue *var_buf);
static no_inline JSValue js_op_finish(JSContext *ctx, JSValue *sp, JSInterpFrame *f, JSValue ret_val);
static JS_OP_FN(jsop_jit_osr);
/* type feedback: an operator that found other values than two small integers */
static no_inline void js_jit_note_num(JSRuntime *rt, JSFunctionBytecode *b, const uint8_t *pc,
                                      JSValueConst a, JSValueConst c);
#define JS_JIT_NOTE(pcp, a, c) (unlikely(ctx->rt->jit_mode) ? js_jit_note_num(ctx->rt, f->b, (pcp), (a), (c)) : (void)0)
#else
#define JS_JIT_NOTE(pcp, a, c) ((void)0)
#endif

#ifdef ENABLE_DUMPS // JS_DUMP_BYTECODE_STEP
#define DUMP_BYTECODE_OR_DONT(pc) \
    if (check_dump_flag(ctx->rt, JS_DUMP_BYTECODE_STEP)) dump_single_byte_code(ctx, pc - 1, b, 0);
#else
#define DUMP_BYTECODE_OR_DONT(pc)
#endif
/* the opcode was read by the handler that jumped here: pc is just past it */
#define SWITCH(pc)      DUMP_BYTECODE_OR_DONT(pc) switch (opcode = (pc)[-1])
#define CASE(op)        case op
#define DEFAULT         default
#define JS_DISPATCH()   __attribute__((musttail)) return js_op_table[*pc](ctx, sp, pc + 1, f, var_buf)
#define BREAK           JS_DISPATCH()

static JSValue js_call_frame(JSContext *caller_ctx, JSValueConst func_obj,
                             JSValueConst this_obj, JSValueConst new_target,
                             int argc, JSValueConst *argv, int flags)
{
    JSRuntime *rt = caller_ctx->rt;
    JSContext *ctx;
    JSObject *p;
    JSFunctionBytecode *b;
    JSStackFrame sf_s, *sf = &sf_s;
    uint8_t *pc;
    int opcode, arg_allocated_size, i;
    JSValue *local_buf, *stack_buf, *var_buf, *arg_buf, *sp, ret_val, *pval;
    JSVarRef **var_refs;
    size_t alloca_size;
    bool throwing = false;
    JSInterpFrame fr;


    if (js_poll_interrupts(caller_ctx))
        return JS_EXCEPTION;
    if (unlikely(JS_VALUE_GET_TAG(func_obj) != JS_TAG_OBJECT)) {
        if (flags & JS_CALL_FLAG_GENERATOR) {
            JSAsyncFunctionState *s = JS_VALUE_GET_PTR(func_obj);
            /* func_obj get contains a pointer to JSFuncAsyncState */
            /* the stack frame is already allocated */
            sf = &s->frame;
            p = JS_VALUE_GET_OBJ(sf->cur_func);
            b = p->u.func.function_bytecode;
            ctx = b->realm;
            var_refs = p->u.func.var_refs;
            local_buf = arg_buf = sf->arg_buf;
            var_buf = sf->var_buf;
            stack_buf = sf->var_buf + b->var_count;
            sp = sf->cur_sp;
            sf->cur_sp = NULL; /* cur_sp is NULL if the function is running */
            pc = sf->cur_pc;
            sf->prev_frame = rt->current_stack_frame;
            rt->current_stack_frame = sf;
            throwing = s->throw_flag;
            goto run;
        } else {
            goto not_a_function;
        }
    }
    p = JS_VALUE_GET_OBJ(func_obj);
    if (unlikely(p->class_id != JS_CLASS_BYTECODE_FUNCTION)) {
        JSClassCall *call_func;
        call_func = rt->class_array[p->class_id].call;
        if (!call_func) {
        not_a_function:
            return js_throw_not_function(caller_ctx, func_obj);
        }
        return call_func(caller_ctx, func_obj, this_obj, argc,
                         argv, flags);
    }
    b = p->u.func.function_bytecode;

    if (unlikely(argc < b->arg_count || (flags & JS_CALL_FLAG_COPY_ARGV))) {
        arg_allocated_size = b->arg_count;
    } else {
        arg_allocated_size = 0;
    }

    alloca_size = sizeof(JSValue) * (arg_allocated_size + b->var_count +
                                     b->stack_size) +
        sizeof(JSVarRef *) * b->var_ref_count;
    if (js_check_stack_overflow(rt, alloca_size))
        return JS_ThrowStackOverflow(caller_ctx);

    sf->is_strict_mode = b->is_strict_mode;
    sf->is_constructor = (flags & JS_CALL_FLAG_CONSTRUCTOR) != 0;
    arg_buf = (JSValue *)argv;
    sf->arg_count = argc;
    sf->argc = argc;
    sf->argv = argv;
    sf->cur_func = unsafe_unconst(func_obj);
    var_refs = p->u.func.var_refs;

    local_buf = alloca(alloca_size);
    if (unlikely(arg_allocated_size)) {
        int n = min_int(argc, b->arg_count);
        arg_buf = local_buf;
        for(i = 0; i < n; i++)
            arg_buf[i] = js_dup(argv[i]);
        for(; i < b->arg_count; i++)
            arg_buf[i] = JS_UNDEFINED;
        sf->arg_count = b->arg_count;
    }
    var_buf = local_buf + arg_allocated_size;
    sf->var_buf = var_buf;
    sf->arg_buf = arg_buf;

    for(i = 0; i < b->var_count; i++)
        var_buf[i] = JS_UNDEFINED;

    stack_buf = var_buf + b->var_count;
    sf->var_refs = (JSVarRef **)(stack_buf + b->stack_size);
    sf->var_ref_count = b->var_ref_count;
    for(i = 0; i < b->var_ref_count; i++)
        sf->var_refs[i] = NULL;
    /* ordinary C-stack frame: not owned by a coroutine GC object */
    sf->cur_gc_obj = NULL;
    sp = stack_buf;
    pc = b->byte_code_buf;
    /* sf->cur_pc must we set to pc before any recursive calls to JS_CallInternal. */
    sf->cur_pc = NULL;
    sf->prev_frame = rt->current_stack_frame;
    rt->current_stack_frame = sf;
    ctx = b->realm; /* set the current realm */

#ifdef ENABLE_DUMPS // JS_DUMP_BYTECODE_STEP
    if (check_dump_flag(ctx->rt, JS_DUMP_BYTECODE_STEP))
        print_func_name(b);
#endif

 run:
    fr.caller_ctx = caller_ctx;
    fr.func_obj = func_obj;
    fr.this_obj = this_obj;
    fr.new_target = new_target;
    fr.argc = argc;
    fr.argv = argv;
    fr.flags = flags;
    fr.b = b;
    fr.sf = sf;
    fr.local_buf = local_buf;
    fr.stack_buf = stack_buf;
    fr.arg_buf = arg_buf;
    fr.var_refs = var_refs;
    fr.throwing = throwing;
    if (throwing)
        return js_op_step(ctx, sp, pc, &fr, var_buf);
#ifdef WIRCH_JIT
    if (unlikely(rt->jit_mode) && pc == b->byte_code_buf) {
        uint8_t *jit_pc = js_jit_call(ctx, &fr, var_buf);
        if (jit_pc) {
            if (unlikely(fr.throwing))
                return js_op_step(ctx, fr.jit_sp, jit_pc, &fr, var_buf);
            if (likely(*jit_pc == OP_return))
                return js_op_finish(ctx, fr.jit_sp - 1, &fr, fr.jit_sp[-1]);
            if (*jit_pc == OP_return_undef)
                return js_op_finish(ctx, fr.jit_sp, &fr, JS_UNDEFINED);
            return js_op_table[*jit_pc](ctx, fr.jit_sp, jit_pc + 1, &fr, var_buf);
        }
    }
#endif
    return js_op_table[*pc](ctx, sp, pc + 1, &fr, var_buf);
}

/* an exception in a handler: js_op_step unwinds to the nearest catch, or returns */
#define JS_THROW() do { f->throwing = true; __attribute__((musttail)) return js_op_step(ctx, sp, pc, f, var_buf); } while (0)

/* the handlers free values through these: the call to the slow path keeps
   every register, so a handler that frees a value on its fast path does not
   have to save the interpreter state around the call */
static void __attribute__((noinline, preserve_most)) jsop_free_slow(JSRuntime *rt, JSValue v)
{
    js_free_value_rt(rt, v);
}

static inline __attribute__((always_inline)) void jsop_free(JSContext *ctx, JSValue v)
{
    if (JS_VALUE_HAS_REF_COUNT(v)) {
        void *p = JS_VALUE_GET_PTR(v);
        if (unlikely(JS_REF_COUNT_DEC(p) <= 0))
            jsop_free_slow(ctx->rt, v);
    }
}

static inline __attribute__((always_inline)) void jsop_set_value(JSContext *ctx, JSValue *pval, JSValue new_val)
{
    JSValue old_val = *pval;
    *pval = new_val;
    jsop_free(ctx, old_val);
}

/* the inline cache probe of the fast handlers: a hit in the site's own slot,
   or, for reads, in its prototype cache; never a lookup */
static inline __attribute__((always_inline)) JSShapeProperty *
jsop_ic_probe(JSContext *ctx, JSFunctionBytecode *b, const uint8_t *pc,
              JSProperty **ppr, JSObject *p, JSAtom atom, bool proto)
{
    JSShape *sh = p->shape;
    size_t off = pc - b->byte_code_buf;
    unsigned g;

    if (unlikely(!b->ic))
        return NULL;
    g = b->ic[off];
    if (likely(g - 1 < (unsigned)sh->prop_count)) {
        JSShapeProperty *pr = &get_shape_prop(sh)[g - 1];
        if (likely(pr->atom == atom)) {
            *ppr = &p->prop[g - 1];
            return pr;
        }
        return NULL;
    }
    if (proto && g == 255) {
        JSPropIC *e = pic_get(b, off);
        if (e && (e = pic_find(e, sh)) && !e->to &&
            e->epoch == ctx->rt->proto_epoch) {
            JSObject *h = e->holder;
            *ppr = &h->prop[e->idx];
            return &get_shape_prop(h->shape)[e->idx];
        }
    }
    return NULL;
}

#define JS_FULL(name) do { __attribute__((musttail)) return name##_full(ctx, sp, pc, f, var_buf); } while (0)

static __attribute__((noinline)) JS_OP_FN(jsop_put_field_full);

/* put_field, get_field and get_field2 when the property is not a plain data
   property or the value is not an object: the generic path, with no probe */
static __attribute__((noinline)) JS_OP_FN(jsop_put_field_slow)
{
    JSFunctionBytecode *b = f->b;
    JSAtom atom = get_u32(pc);
    JSValue obj = sp[-2];
    int ret;

    pc += 4;
    f->sf->cur_pc = pc;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_OBJECT)
        ret = put_field_slow(ctx, b, pc, obj, atom, sp[-1]);
    else
        ret = JS_SetPropertyInternal2(ctx, obj, atom, sp[-1], obj,
                                      JS_PROP_THROW_STRICT);
    jsop_free(ctx, obj);
    sp -= 2;
    if (unlikely(ret < 0))
        JS_THROW();
    BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_field_slow)
{
    JSAtom atom = get_u32(pc);
    JSValue val;

    pc += 4;
    f->sf->cur_pc = pc;
    val = JS_GetPropertyInternal(ctx, sp[-1], atom, sp[-1], false);
    if (unlikely(JS_IsException(val)))
        JS_THROW();
    jsop_free(ctx, sp[-1]);
    sp[-1] = val;
    BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_field2_slow)
{
    JSAtom atom = get_u32(pc);
    JSValue val;

    pc += 4;
    f->sf->cur_pc = pc;
    val = JS_GetPropertyInternal(ctx, sp[-1], atom, sp[-1], false);
    if (unlikely(JS_IsException(val)))
        JS_THROW();
    *sp++ = val;
    BREAK;
}


/* put_field when the site's cache has the addition for the object's shape */
static __attribute__((noinline)) JS_OP_FN(jsop_put_field_add)
{
    JSFunctionBytecode *b = f->b;
    JSValue obj = sp[-2];
    JSObject *p = JS_VALUE_GET_OBJ(obj);
    JSPropIC *e = pic_find(pic_get(b, pc + 4 - b->byte_code_buf), p->shape);

    if (likely(pic_add(ctx, p, e, sp[-1]))) {
        jsop_free(ctx, obj);
        sp -= 2;
        pc += 4;
        BREAK;
    }
    JS_FULL(jsop_put_field);
}

/* the branches jump here when the interrupt counter runs out: pc is already
   the target of the branch */
static __attribute__((noinline)) JS_OP_FN(jsop_poll)
{
    if (__js_poll_interrupts(ctx))
        JS_THROW();
#ifdef WIRCH_JIT
    if (unlikely(ctx->rt->jit_mode) && f->b->func_kind == JS_FUNC_NORMAL)
        __attribute__((musttail)) return jsop_jit_osr(ctx, sp, pc, f, var_buf);
#endif
    BREAK;
}

static JS_OP_FN(jsop_push_i32)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_int32(get_u32(pc));
        pc += 4;
        BREAK;
}

static JS_OP_FN(jsop_push_bigint_i32)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = __JS_NewShortBigInt(ctx, (int)get_u32(pc));
        pc += 4;
        BREAK;
}

static JS_OP_FN(jsop_push_const)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(b->cpool[get_u32(pc)]);
        pc += 4;
        BREAK;
}

static JS_OP_FN(jsop_push_minus1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_int32(opcode - OP_push_0);
        BREAK;
}

static JS_OP_FN(jsop_push_i8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_int32(get_i8(pc));
        pc += 1;
        BREAK;
}

static JS_OP_FN(jsop_push_i16)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_int32(get_i16(pc));
        pc += 2;
        BREAK;
}

static JS_OP_FN(jsop_push_const8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(b->cpool[*pc++]);
        BREAK;
}

static JS_OP_FN(jsop_fclosure8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_closure(ctx, js_dup(b->cpool[*pc++]), var_refs, sf);
        if (unlikely(JS_IsException(sp[-1])))
            JS_THROW();
        BREAK;
}

static JS_OP_FN(jsop_push_empty_string)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_empty_string(rt);
        BREAK;
}

static JS_OP_FN(jsop_get_length)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val, obj;
            JSAtom atom;
            JSObject *p;
            JSProperty *pr;
            JSShapeProperty *prs;

            atom = JS_ATOM_length;

            obj = sp[-1];
            if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
                p = JS_VALUE_GET_OBJ(obj);
                for(;;) {
                    prs = find_own_property(&pr, p, atom);
                    if (prs) {
                        /* found */
                        if (unlikely(prs->flags & JS_PROP_TMASK))
                            goto get_length_slow_path;
                        val = js_dup(pr->u.value);
                        break;
                    }
                    if (unlikely(p->is_exotic)) {
                        obj = JS_MKPTR(JS_TAG_OBJECT, p);
                        goto get_length_slow_path;
                    }
                    p = p->shape->proto;
                    if (!p) {
                        val = JS_UNDEFINED;
                        break;
                    }
                }
            } else {
            get_length_slow_path:
                sf->cur_pc = pc;
                val = JS_GetPropertyInternal(ctx, obj, atom, sp[-1], false);
                if (unlikely(JS_IsException(val)))
                    JS_THROW();
            }
            jsop_free(ctx, sp[-1]);
            sp[-1] = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_push_atom_value)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_AtomToValue(ctx, get_u32(pc));
        pc += 4;
        BREAK;
}

static JS_OP_FN(jsop_undefined)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_UNDEFINED;
        BREAK;
}

static JS_OP_FN(jsop_null)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_NULL;
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_push_this_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        /* OP_push_this is only called at the start of a function */
        {
            JSValue val;
            if (!b->is_strict_mode) {
                uint32_t tag = JS_VALUE_GET_TAG(this_obj);
                if (likely(tag == JS_TAG_OBJECT))
                    goto normal_this;
                if (tag == JS_TAG_NULL || tag == JS_TAG_UNDEFINED) {
                    val = js_dup(ctx->global_obj);
                } else {
                    val = JS_ToObject(ctx, this_obj);
                    if (JS_IsException(val))
                        JS_THROW();
                }
            } else {
            normal_this:
                val = js_dup(this_obj);
            }
            *sp++ = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_push_this)
{
    JSValueConst this_obj = f->this_obj;

    if (likely(JS_VALUE_GET_TAG(this_obj) == JS_TAG_OBJECT || f->b->is_strict_mode)) {
        *sp++ = js_dup(this_obj);
        BREAK;
    }
    JS_FULL(jsop_push_this);
}

static JS_OP_FN(jsop_push_false)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_FALSE;
        BREAK;
}

static JS_OP_FN(jsop_push_true)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_TRUE;
        BREAK;
}

static JS_OP_FN(jsop_object)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = JS_NewObject(ctx);
        if (unlikely(JS_IsException(sp[-1])))
            JS_THROW();
        BREAK;
}

static JS_OP_FN(jsop_special_object)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int arg = *pc++;
            switch(arg) {
            case OP_SPECIAL_OBJECT_ARGUMENTS:
                *sp++ = js_build_arguments(ctx, argc, argv);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS:
                *sp++ = js_build_mapped_arguments(ctx, argc, argv,
                                                  sf, min_int(argc, b->arg_count));
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_THIS_FUNC:
                *sp++ = js_dup(sf->cur_func);
                break;
            case OP_SPECIAL_OBJECT_NEW_TARGET:
                *sp++ = js_dup(new_target);
                break;
            case OP_SPECIAL_OBJECT_HOME_OBJECT:
                {
                    JSObject *p1;
                    p1 = p->u.func.home_object;
                    if (unlikely(!p1))
                        *sp++ = JS_UNDEFINED;
                    else
                        *sp++ = js_dup(JS_MKPTR(JS_TAG_OBJECT, p1));
                }
                break;
            case OP_SPECIAL_OBJECT_VAR_OBJECT:
                *sp++ = JS_NewObjectProto(ctx, JS_NULL);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_STRICT:
            case OP_SPECIAL_OBJECT_SLOPPY:
                sf->is_strict_mode = arg == OP_SPECIAL_OBJECT_STRICT;
                *sp++ = JS_UNDEFINED;
                break;
            case OP_SPECIAL_OBJECT_IMPORT_META:
                *sp++ = js_import_meta(ctx);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_NULL_PROTO:
                *sp++ = JS_NewObjectProtoClass(ctx, JS_NULL, JS_CLASS_OBJECT);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_DECORATORS:
                *sp++ = js_ts_decorators(ctx);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            case OP_SPECIAL_OBJECT_TS_DECORATE:
                *sp++ = JS_NewCFunction(ctx, js_ts_legacy_decorate, "__decorate", 6);
                if (unlikely(JS_IsException(sp[-1])))
                    JS_THROW();
                break;
            default:
                abort();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_rest)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int i, n, first = get_u16(pc);
            pc += 2;
            i = min_int(first, argc);
            n = argc - i;
            *sp++ = js_create_array(ctx, n, n ? &argv[i] : NULL);
            if (unlikely(JS_IsException(sp[-1])))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_drop)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_free(ctx, sp[-1]);
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_nip)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_free(ctx, sp[-2]);
        sp[-2] = sp[-1];
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_nip1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_free(ctx, sp[-3]);
        sp[-3] = sp[-2];
        sp[-2] = sp[-1];
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_dup)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = js_dup(sp[-1]);
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_dup2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = js_dup(sp[-2]);
        sp[1] = js_dup(sp[-1]);
        sp += 2;
        BREAK;
}

static JS_OP_FN(jsop_dup3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = js_dup(sp[-3]);
        sp[1] = js_dup(sp[-2]);
        sp[2] = js_dup(sp[-1]);
        sp += 3;
        BREAK;
}

static JS_OP_FN(jsop_dup1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = sp[-1];
        sp[-1] = js_dup(sp[-2]);
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_insert2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = sp[-1];
        sp[-1] = sp[-2];
        sp[-2] = js_dup(sp[0]);
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_insert3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = sp[-1];
        sp[-1] = sp[-2];
        sp[-2] = sp[-3];
        sp[-3] = js_dup(sp[0]);
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_insert4)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = sp[-1];
        sp[-1] = sp[-2];
        sp[-2] = sp[-3];
        sp[-3] = sp[-4];
        sp[-4] = js_dup(sp[0]);
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_perm3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_rot3l)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-3];
            sp[-3] = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_rot4l)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-4];
            sp[-4] = sp[-3];
            sp[-3] = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_rot5l)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-5];
            sp[-5] = sp[-4];
            sp[-4] = sp[-3];
            sp[-3] = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_rot3r)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_perm4)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = sp[-4];
            sp[-4] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_perm5)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = sp[-4];
            sp[-4] = sp[-5];
            sp[-5] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_swap)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp;
            tmp = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = tmp;
        }
        BREAK;
}

static JS_OP_FN(jsop_swap2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue tmp1, tmp2;
            tmp1 = sp[-4];
            tmp2 = sp[-3];
            sp[-4] = sp[-2];
            sp[-3] = sp[-1];
            sp[-2] = tmp1;
            sp[-1] = tmp2;
        }
        BREAK;
}

static JS_OP_FN(jsop_fclosure)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue bfunc = js_dup(b->cpool[get_u32(pc)]);
            pc += 4;
            *sp++ = js_closure(ctx, bfunc, var_refs, sf);
            if (unlikely(JS_IsException(sp[-1])))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_apply_arguments)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            /* x.apply(y, arguments) where the function uses arguments only there: the
               object is made only when apply is not Function.prototype.apply */
            uint32_t v = get_u32(pc);
            int idx = v & 0xffff;
            bool mapped = v >> 16;
            pc += 4;
            sf->cur_pc = pc;
            if (likely(JS_IsUndefined(var_buf[idx]) &&
                       JS_IsCFunction(ctx, sp[-2], (JSCFunction *)js_function_apply, 0) &&
                       JS_IsFunction(ctx, sp[-3]))) {
                JSValueConst *vals = vc(argv);
                JSValue tmp[16];
                if (mapped && arg_buf != argv) {
                    /* the parameters were copied: their current values are in arg_buf */
                    if (argc > countof(tmp))
                        goto apply_arguments_object;
                    for(i = 0; i < argc; i++)
                        tmp[i] = i < b->arg_count ? arg_buf[i] : argv[i];
                    vals = vc(tmp);
                }
                ret_val = JS_Call(ctx, sp[-3], sp[-1], argc, vals);
            } else {
            apply_arguments_object:
                if (JS_IsUndefined(var_buf[idx])) {
                    JSValue args;
                    if (mapped)
                        args = js_build_mapped_arguments(ctx, argc, vc(argv), sf,
                                                         min_int(argc, b->arg_count));
                    else
                        args = js_build_arguments(ctx, argc, vc(argv));
                    if (unlikely(JS_IsException(args)))
                        JS_THROW();
                    var_buf[idx] = args;
                }
                {
                    /* not pushed: the stack has room for 3 values only */
                    JSValue call_args[2] = { sp[-1], var_buf[idx] };
                    ret_val = JS_CallInternal(ctx, sp[-2], sp[-3], JS_UNDEFINED, 2,
                                              vc(call_args), 0);
                }
            }
            if (unlikely(JS_IsException(ret_val)))
                JS_THROW();
            jsop_free(ctx, sp[-3]);
            jsop_free(ctx, sp[-2]);
            jsop_free(ctx, sp[-1]);
            sp -= 3;
            *sp++ = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_check_brand)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            sf->cur_pc = pc;
            ret = JS_CheckBrand(ctx, sp[-2], sp[-1]);
            if (ret < 0)
                JS_THROW();
            if (!ret) {
                js_throw_private(ctx, "Cannot access private method or acessor");
                JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_add_brand)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        if (JS_AddBrand(ctx, sp[-2], sp[-1]) < 0)
            JS_THROW();
        jsop_free(ctx, sp[-2]);
        jsop_free(ctx, sp[-1]);
        sp -= 2;
        BREAK;
}

static JS_OP_FN(jsop_throw)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        JS_Throw(ctx, *--sp);
        JS_THROW();
}

static JS_OP_FN(jsop_throw_error)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

#define JS_THROW_VAR_RO             0
#define JS_THROW_VAR_REDECL         1
#define JS_THROW_VAR_UNINITIALIZED  2
#define JS_THROW_ERROR_DELETE_SUPER   3
#define JS_THROW_ERROR_ITERATOR_THROW 4
#define JS_THROW_ERROR_CALL_TARGET    5
#define JS_THROW_ERROR_PRIVATE_GETTER 6
        {
            JSAtom atom;
            int type;
            atom = get_u32(pc);
            type = pc[4];
            pc += 5;
            if (type == JS_THROW_VAR_RO)
                JS_ThrowTypeErrorReadOnly(ctx, JS_PROP_THROW, atom);
            else
            if (type == JS_THROW_VAR_REDECL)
                JS_ThrowSyntaxErrorVarRedeclaration(ctx, atom);
            else
            if (type == JS_THROW_VAR_UNINITIALIZED)
                JS_ThrowReferenceErrorUninitialized(ctx, atom);
            else
            if (type == JS_THROW_ERROR_DELETE_SUPER)
                JS_ThrowReferenceError(ctx, "Cannot delete a super property");
            else
            if (type == JS_THROW_ERROR_ITERATOR_THROW)
                JS_ThrowTypeError(ctx, "The iterator, to which yield* delegated iteration, does not have a 'throw' method.");
            else
            if (type == JS_THROW_ERROR_PRIVATE_GETTER)
                JS_ThrowTypeError(ctx, "Trying to access an undefined private getter");
            else
            if (type == JS_THROW_ERROR_CALL_TARGET)
                JS_ThrowReferenceError(ctx, "Left side of assignment is not a reference.");
            else
                JS_ThrowInternalError(ctx, "invalid throw var type %d", type);
        }
        JS_THROW();
}

static JS_OP_FN(jsop_apply_eval)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int scope_idx;
            uint32_t len;
            JSValue *tab;
            JSValue obj;

            scope_idx = eval_scope_operand_decode(get_u16(pc));
            pc += 2;
            sf->cur_pc = pc;
            tab = build_arg_list(ctx, &len, sp[-1]);
            if (!tab)
                JS_THROW();
            if (js_same_value(ctx, sp[-2], ctx->eval_obj)) {
                if (len >= 1)
                    obj = tab[0];
                else
                    obj = JS_UNDEFINED;
                ret_val = JS_EvalObject(ctx, JS_UNDEFINED, obj,
                                        JS_EVAL_TYPE_DIRECT, scope_idx);
            } else {
                ret_val = JS_Call(ctx, sp[-2], JS_UNDEFINED, len, vc(tab));
            }
            free_arg_list(ctx, tab, len);
            if (unlikely(JS_IsException(ret_val)))
                JS_THROW();
            jsop_free(ctx, sp[-2]);
            jsop_free(ctx, sp[-1]);
            sp -= 2;
            *sp++ = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_regexp)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            sp[-2] = js_regexp_constructor_internal(ctx, JS_UNDEFINED,
                                                    sp[-2], sp[-1]);
            sp--;
            if (JS_IsException(sp[-1]))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_get_super)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue proto;
            proto = JS_GetPrototype(ctx, sp[-1]);
            if (JS_IsException(proto))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp[-1] = proto;
        }
        BREAK;
}

static JS_OP_FN(jsop_import)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;
            sf->cur_pc = pc;
            val = js_dynamic_import(ctx, sp[-2], sp[-1], *pc++);
            if (JS_IsException(val))
                JS_THROW();
            jsop_free(ctx, sp[-2]);
            jsop_free(ctx, sp[-1]);
            sp--;
            sp[-1] = val;
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_var_undef_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;
            JSAtom atom;
            atom = get_u32(pc);
            pc += 4;
            sf->cur_pc = pc;

            if (likely(b->ic) &&
                get_global_var_ic(ctx, b->ic + (pc - b->byte_code_buf), atom, &val)) {
                *sp++ = val;
                BREAK;
            }
            val = JS_GetGlobalVar(ctx, atom, opcode - OP_get_var_undef);
            if (unlikely(JS_IsException(val)))
                JS_THROW();
            *sp++ = val;
            get_global_var_ic_record(ctx, b, pc, atom);
        }
        BREAK;
}

static JS_OP_FN(jsop_get_var_undef)
{
    JSFunctionBytecode *b = f->b;
    JSValue val;

    if (likely(b->ic) &&
        get_global_var_ic(ctx, b->ic + (pc + 4 - b->byte_code_buf), get_u32(pc), &val)) {
        *sp++ = val;
        pc += 4;
        BREAK;
    }
    JS_FULL(jsop_get_var_undef);
}

static __attribute__((noinline)) JS_OP_FN(jsop_put_var_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSAtom atom;
            atom = get_u32(pc);
            pc += 4;
            sf->cur_pc = pc;

            if (unlikely(rt->lhs_frame == sf) && rt->lhs_atom == atom &&
                opcode == OP_put_var) {
                rt->lhs_frame = NULL;
                JS_ThrowReferenceErrorNotDefined(ctx, atom);
                JS_THROW();
            }
            ret = JS_SetGlobalVar(ctx, atom, sp[-1], opcode - OP_put_var);
            sp--;
            if (unlikely(ret < 0))
                JS_THROW();
            if (opcode == OP_put_var)
                get_global_var_ic_record(ctx, b, pc, atom);
        }
        BREAK;
}

static JS_OP_FN(jsop_put_var)
{
    /* a plain write to a writable data property of the global object that no
       lexical variable hides, at a site whose cache knows its slot */
    JSFunctionBytecode *b = f->b;

    if (likely(b->ic && pc[-1] == OP_put_var && ctx->rt->lhs_frame != f->sf)) {
        uint32_t off = pc + 4 - b->byte_code_buf;
        unsigned g = b->ic[off];
        JSAtom atom = get_u32(pc);
        JSObject *p = JS_VALUE_GET_OBJ(ctx->global_obj);
        JSShape *sh = p->shape;
        JSObject *lex = JS_VALUE_GET_OBJ(ctx->global_var_obj);
        JSProperty *pr;
        if (g == 0) {
            /* a global lexical variable: a let that is initialized */
            JSShape *lsh = lex->shape;
            g = global_lex_ic(b->ic + off);
            if (g - 1 < (unsigned)lsh->prop_count) {
                JSShapeProperty *prs = &get_shape_prop(lsh)[g - 1];
                if (prs->atom == atom && (prs->flags & JS_PROP_WRITABLE) &&
                    !JS_IsUninitialized(lex->prop[g - 1].u.value)) {
                    jsop_set_value(ctx, &lex->prop[g - 1].u.value, sp[-1]);
                    sp--;
                    pc += 4;
                    BREAK;
                }
            }
        } else if (g - 1 < (unsigned)sh->prop_count) {
            JSShapeProperty *prs = &get_shape_prop(sh)[g - 1];
            if (prs->atom == atom &&
                (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) == JS_PROP_WRITABLE &&
                (lex->shape->prop_count == 0 || !find_own_property(&pr, lex, atom))) {
                jsop_set_value(ctx, &p->prop[g - 1].u.value, sp[-1]);
                sp--;
                pc += 4;
                BREAK;
            }
        }
    }
    JS_FULL(jsop_put_var);
}

static JS_OP_FN(jsop_check_define_var)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            int flags;
            atom = get_u32(pc);
            flags = pc[4];
            pc += 5;
            if (flags == CHECK_LHS_GLOBAL_VAR) {
                int ret;
                sf->cur_pc = pc;
                ret = JS_CheckGlobalVar(ctx, atom);
                if (ret < 0)
                    JS_THROW();
                if (!ret) {
                    rt->lhs_frame = sf;
                    rt->lhs_atom = atom;
                } else if (rt->lhs_frame == sf && rt->lhs_atom == atom) {
                    rt->lhs_frame = NULL;
                }
                BREAK;
            }
            if (JS_CheckDefineGlobalVar(ctx, atom, flags))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_var)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            int flags;
            atom = get_u32(pc);
            flags = pc[4];
            pc += 5;
            if (JS_DefineGlobalVar(ctx, atom, flags))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_func)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            int flags;
            atom = get_u32(pc);
            flags = pc[4];
            pc += 5;
            if (JS_DefineGlobalFunction(ctx, atom, sp[-1], flags))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_loc)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            sp[0] = js_dup(var_buf[idx]);
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_loc)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, &var_buf[idx], sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_set_loc)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, &var_buf[idx], js_dup(sp[-1]));
        }
        BREAK;
}

static JS_OP_FN(jsop_get_arg)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            sp[0] = js_dup(arg_buf[idx]);
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_arg)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, &arg_buf[idx], sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_set_arg)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, &arg_buf[idx], js_dup(sp[-1]));
        }
        BREAK;
}

static JS_OP_FN(jsop_get_loc8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[*pc++]); BREAK;
}

static JS_OP_FN(jsop_put_loc8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[*pc++], *--sp); BREAK;
}

static JS_OP_FN(jsop_set_loc8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[*pc++], js_dup(sp[-1])); BREAK;

    // Observation: get_loc0 and get_loc1 are individually very
    // frequent opcodes _and_ they are very often paired together,
    // making them ideal candidates for opcode fusion.
}

static JS_OP_FN(jsop_get_loc0_loc1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[0]);
        *sp++ = js_dup(var_buf[1]);
        BREAK;
}

static JS_OP_FN(jsop_get_loc0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[0]); BREAK;
}

static JS_OP_FN(jsop_get_loc1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[1]); BREAK;
}

static JS_OP_FN(jsop_get_loc2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[2]); BREAK;
}

static JS_OP_FN(jsop_get_loc3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(var_buf[3]); BREAK;
}

static JS_OP_FN(jsop_put_loc0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[0], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_loc1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[1], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_loc2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[2], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_loc3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[3], *--sp); BREAK;
}

static JS_OP_FN(jsop_set_loc0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[0], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_loc1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[1], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_loc2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[2], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_loc3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &var_buf[3], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_get_arg0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(arg_buf[0]); BREAK;
}

static JS_OP_FN(jsop_get_arg1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(arg_buf[1]); BREAK;
}

static JS_OP_FN(jsop_get_arg2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(arg_buf[2]); BREAK;
}

static JS_OP_FN(jsop_get_arg3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(arg_buf[3]); BREAK;
}

static JS_OP_FN(jsop_put_arg0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[0], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_arg1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[1], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_arg2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[2], *--sp); BREAK;
}

static JS_OP_FN(jsop_put_arg3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[3], *--sp); BREAK;
}

static JS_OP_FN(jsop_set_arg0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[0], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_arg1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[1], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_arg2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[2], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_arg3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, &arg_buf[3], js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_get_var_ref0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(*var_refs[0]->pvalue); BREAK;
}

static JS_OP_FN(jsop_get_var_ref1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(*var_refs[1]->pvalue); BREAK;
}

static JS_OP_FN(jsop_get_var_ref2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(*var_refs[2]->pvalue); BREAK;
}

static JS_OP_FN(jsop_get_var_ref3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        *sp++ = js_dup(*var_refs[3]->pvalue); BREAK;
}

static JS_OP_FN(jsop_put_var_ref0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[0]->pvalue, *--sp); BREAK;
}

static JS_OP_FN(jsop_put_var_ref1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[1]->pvalue, *--sp); BREAK;
}

static JS_OP_FN(jsop_put_var_ref2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[2]->pvalue, *--sp); BREAK;
}

static JS_OP_FN(jsop_put_var_ref3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[3]->pvalue, *--sp); BREAK;
}

static JS_OP_FN(jsop_set_var_ref0)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[0]->pvalue, js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_var_ref1)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[1]->pvalue, js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_var_ref2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[2]->pvalue, js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_set_var_ref3)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        jsop_set_value(ctx, var_refs[3]->pvalue, js_dup(sp[-1])); BREAK;
}

static JS_OP_FN(jsop_get_var_ref)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            JSValue val;
            idx = get_u16(pc);
            pc += 2;
            val = *var_refs[idx]->pvalue;
            sp[0] = js_dup(val);
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_var_ref)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, var_refs[idx]->pvalue, sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_set_var_ref)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, var_refs[idx]->pvalue, js_dup(sp[-1]));
        }
        BREAK;
}

static JS_OP_FN(jsop_get_var_ref_check)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            JSValue val;
            idx = get_u16(pc);
            pc += 2;
            val = *var_refs[idx]->pvalue;
            if (unlikely(JS_IsUninitialized(val))) {
                JS_ThrowReferenceErrorUninitialized2(ctx, b, idx, true);
                JS_THROW();
            }
            sp[0] = js_dup(val);
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_var_ref_check)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            if (unlikely(JS_IsUninitialized(*var_refs[idx]->pvalue))) {
                JS_ThrowReferenceErrorUninitialized2(ctx, b, idx, true);
                JS_THROW();
            }
            jsop_set_value(ctx, var_refs[idx]->pvalue, sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_var_ref_check_init)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            if (unlikely(!JS_IsUninitialized(*var_refs[idx]->pvalue))) {
                JS_ThrowReferenceErrorUninitialized2(ctx, b, idx, true);
                JS_THROW();
            }
            jsop_set_value(ctx, var_refs[idx]->pvalue, sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_set_loc_uninitialized)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            jsop_set_value(ctx, &var_buf[idx], JS_UNINITIALIZED);
        }
        BREAK;
}

static JS_OP_FN(jsop_get_loc_check)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            if (unlikely(JS_IsUninitialized(var_buf[idx]))) {
                JS_ThrowReferenceErrorUninitialized2(caller_ctx, b, idx,
                                                     false);
                JS_THROW();
            }
            sp[0] = js_dup(var_buf[idx]);
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_loc_check)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            if (unlikely(JS_IsUninitialized(var_buf[idx]))) {
                JS_ThrowReferenceErrorUninitialized2(caller_ctx, b, idx,
                                                     false);
                JS_THROW();
            }
            jsop_set_value(ctx, &var_buf[idx], sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_loc_check_init)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            if (unlikely(!JS_IsUninitialized(var_buf[idx]))) {
                JS_ThrowReferenceError(caller_ctx,
                                       "'super()' can't be called more than once in a constructor.");
                JS_THROW();
            }
            jsop_set_value(ctx, &var_buf[idx], sp[-1]);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_close_loc)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            idx = get_u16(pc);
            pc += 2;
            close_lexical_var(ctx, b, sf, idx);
        }
        BREAK;
}

static JS_OP_FN(jsop_make_loc_ref)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSVarRef *var_ref;
            JSProperty *pr;
            JSAtom atom;
            int idx;
            atom = get_u32(pc);
            idx = get_u16(pc + 4);
            pc += 6;
            *sp++ = JS_NewObjectProto(ctx, JS_NULL);
            if (unlikely(JS_IsException(sp[-1])))
                JS_THROW();
            if (opcode == OP_make_var_ref_ref) {
                var_ref = var_refs[idx];
                JS_REF_COUNT_INC(var_ref);
            } else {
                var_ref = get_var_ref(ctx, sf, idx, opcode == OP_make_arg_ref);
                if (!var_ref)
                    JS_THROW();
            }
            pr = add_property(ctx, JS_VALUE_GET_OBJ(sp[-1]), atom,
                              JS_PROP_WRITABLE | JS_PROP_VARREF);
            if (!pr) {
                free_var_ref(rt, var_ref);
                JS_THROW();
            }
            pr->u.var_ref = var_ref;
            *sp++ = JS_AtomToValue(ctx, atom);
        }
        BREAK;
}

static JS_OP_FN(jsop_make_var_ref)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            atom = get_u32(pc);
            pc += 4;

            if (JS_GetGlobalVarRef(ctx, atom, sp))
                JS_THROW();
            sp += 2;
        }
        BREAK;
}

static JS_OP_FN(jsop_goto)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        pc += (int32_t)get_u32(pc);
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
}

static JS_OP_FN(jsop_goto16)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        pc += (int16_t)get_u16(pc);
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
}

static JS_OP_FN(jsop_goto8)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        pc += (int8_t)pc[0];
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
}

static JS_OP_FN(jsop_if_true)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int res;
            JSValue op1;

            op1 = sp[-1];
            pc += 4;
            if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED) {
                res = JS_VALUE_GET_INT(op1);
            } else if (JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       !JS_VALUE_GET_OBJ(op1)->is_HTMLDDA) {
                res = 1;
                jsop_free(ctx, op1);
            } else {
                res = JS_ToBoolFree(ctx, op1);
            }
            sp--;
            if (res) {
                pc += (int32_t)get_u32(pc - 4) - 4;
            }
            if (unlikely(--ctx->interrupt_counter <= 0))
                __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        }
        BREAK;
}

static JS_OP_FN(jsop_if_false)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int res;
            JSValue op1;

            op1 = sp[-1];
            pc += 4;
            if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED) {
                res = JS_VALUE_GET_INT(op1);
            } else if (JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       !JS_VALUE_GET_OBJ(op1)->is_HTMLDDA) {
                res = 1;
                jsop_free(ctx, op1);
            } else {
                res = JS_ToBoolFree(ctx, op1);
            }
            sp--;
            if (!res) {
                pc += (int32_t)get_u32(pc - 4) - 4;
            }
            if (unlikely(--ctx->interrupt_counter <= 0))
                __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_if_true8_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int res;
            JSValue op1;

            op1 = sp[-1];
            pc += 1;
            if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED) {
                res = JS_VALUE_GET_INT(op1);
            } else if (JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       !JS_VALUE_GET_OBJ(op1)->is_HTMLDDA) {
                res = 1;
                jsop_free(ctx, op1);
            } else {
                res = JS_ToBoolFree(ctx, op1);
            }
            sp--;
            if (res) {
                pc += (int8_t)pc[-1] - 1;
            }
            if (unlikely(--ctx->interrupt_counter <= 0))
                __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        }
        BREAK;
}

static JS_OP_FN(jsop_if_true8)
{
    JSValue op1 = sp[-1];

    if (likely((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED)) {
        sp--;
        pc += 1;
        if (JS_VALUE_GET_INT(op1))
            pc += (int8_t)pc[-1] - 1;
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
    }
    JS_FULL(jsop_if_true8);
}

static __attribute__((noinline)) JS_OP_FN(jsop_cmp_if_false8_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            /* a comparison (its opcode is pc[0]) then if_false8 (its offset is pc[1]) */
            int res, cmp = pc[0];
            JSValue op1 = sp[-2], op2 = sp[-1];

            pc += 2;
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                /* no branch on the opcode: the outcome picks a bit of its mask */
                int32_t a = JS_VALUE_GET_INT(op1), b = JS_VALUE_GET_INT(op2);
                if (cmp == OP_lt)
                    res = a < b;
                else
                    res = (js_cmp_int_mask[cmp - OP_lt] >> ((a > b) - (a < b) + 1)) & 1;
            } else if ((JS_JIT_NOTE(pc - 2, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                res = js_cmp_double(cmp, JS_VALUE_GET_FLOAT64(op1), JS_VALUE_GET_FLOAT64(op2));
            } else if (cmp >= OP_eq &&
                       ((JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                         JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) ||
                        js_cmp_nullish(op1, op2, 0))) {
                /* == != === !== on two objects, or with null or undefined */
                int eq = cmp == OP_eq || cmp == OP_neq ? 1 : 2;
                if (JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                    JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT)
                    res = JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2);
                else
                    res = js_eq_nullish(op1, op2, eq);
                res ^= cmp == OP_neq || cmp == OP_strict_neq;
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
            } else {
                sf->cur_pc = pc;
                res = js_cmp_slow(ctx, sp, cmp);
                if (unlikely(res < 0)) {
                    sp -= 2;
                    JS_THROW();
                }
            }
            sp -= 2;
            if (!res)
                pc += (int8_t)pc[-1] - 1;
            if (unlikely(--ctx->interrupt_counter <= 0))
                __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        }
        BREAK;
}

static JS_OP_FN(jsop_cmp_if_false8)
{
    JSValue op1 = sp[-2], op2 = sp[-1];

    if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
        int cmp = pc[0], res;
        int32_t a = JS_VALUE_GET_INT(op1), b = JS_VALUE_GET_INT(op2);
        if (cmp == OP_lt)
            res = a < b;
        else
            res = (js_cmp_int_mask[cmp - OP_lt] >> ((a > b) - (a < b) + 1)) & 1;
        sp -= 2;
        pc += 2;
        if (!res)
            pc += (int8_t)pc[-1] - 1;
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
    }
    JS_FULL(jsop_cmp_if_false8);
}

static __attribute__((noinline)) JS_OP_FN(jsop_if_false8_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int res;
            JSValue op1;

            op1 = sp[-1];
            pc += 1;
            if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED) {
                res = JS_VALUE_GET_INT(op1);
            } else if (JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       !JS_VALUE_GET_OBJ(op1)->is_HTMLDDA) {
                res = 1;
                jsop_free(ctx, op1);
            } else {
                res = JS_ToBoolFree(ctx, op1);
            }
            sp--;
            if (!res) {
                pc += (int8_t)pc[-1] - 1;
            }
            if (unlikely(--ctx->interrupt_counter <= 0))
                __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        }
        BREAK;
}

static JS_OP_FN(jsop_if_false8)
{
    JSValue op1 = sp[-1];

    if (likely((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED)) {
        sp--;
        pc += 1;
        if (!JS_VALUE_GET_INT(op1))
            pc += (int8_t)pc[-1] - 1;
        if (unlikely(--ctx->interrupt_counter <= 0))
            __attribute__((musttail)) return jsop_poll(ctx, sp, pc, f, var_buf);
        BREAK;
    }
    JS_FULL(jsop_if_false8);
}

static JS_OP_FN(jsop_catch)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int32_t diff;
            diff = get_u32(pc);
            sp[0] = JS_NewCatchOffset(ctx, pc + diff - b->byte_code_buf);
            sp++;
            pc += 4;
        }
        BREAK;
}

static JS_OP_FN(jsop_gosub)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int32_t diff;
            diff = get_u32(pc);
            /* XXX: should have a different tag to avoid security flaw */
            sp[0] = js_int32(pc + 4 - b->byte_code_buf);
            sp++;
            pc += diff;
        }
        BREAK;
}

static JS_OP_FN(jsop_ret)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            uint32_t pos;
            op1 = sp[-1];
            if (unlikely(JS_VALUE_GET_TAG(op1) != JS_TAG_INT))
                goto ret_fail;
            pos = JS_VALUE_GET_INT(op1);
            if (unlikely(pos >= b->byte_code_len)) {
            ret_fail:
                JS_ThrowInternalError(ctx, "invalid ret value");
                JS_THROW();
            }
            sp--;
            pc = b->byte_code_buf + pos;
        }
        BREAK;
}

static JS_OP_FN(jsop_for_in_start)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_for_in_start(ctx, sp))
            JS_THROW();
        BREAK;
}

static JS_OP_FN(jsop_for_in_next)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_for_in_next(ctx, sp))
            JS_THROW();
        sp += 2;
        BREAK;
}

static JS_OP_FN(jsop_for_of_start)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_for_of_start(ctx, sp, false))
            JS_THROW();
        sp += 1;
        *sp++ = JS_NewCatchOffset(ctx, 0);
        BREAK;
}

static JS_OP_FN(jsop_for_of_next)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int offset = -3 - pc[0];
            pc += 1;
            sf->cur_pc = pc;
            if (js_for_of_next(ctx, sp, offset))
                JS_THROW();
            sp += 2;
        }
        BREAK;
}

static JS_OP_FN(jsop_for_await_of_start)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_for_of_start(ctx, sp, true))
            JS_THROW();
        sp += 1;
        *sp++ = JS_NewCatchOffset(ctx, 0);
        BREAK;
}

static JS_OP_FN(jsop_iterator_get_value_done)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_iterator_get_value_done(ctx, sp))
            JS_THROW();
        sp += 1;
        BREAK;
}

static JS_OP_FN(jsop_check_object)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        if (unlikely(!JS_IsObject(sp[-1]))) {
            JS_ThrowTypeErrorNotAnObject(ctx);
            JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_iterator_close)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        /* iter_obj next catch_offset -> */
        sp--; /* drop the catch offset to avoid getting caught by exception */
        jsop_free(ctx, sp[-1]); /* drop the next method */
        sp--;
        if (!JS_IsUndefined(sp[-1])) {
            sf->cur_pc = pc;
            if (JS_IteratorClose(ctx, sp[-1], false))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
        }
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_nip_catch)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue ret_val;
            /* catch_offset ... ret_val -> ret_eval */
            ret_val = *--sp;
            while (sp > stack_buf &&
                   JS_VALUE_GET_TAG(sp[-1]) != JS_TAG_CATCH_OFFSET) {
                jsop_free(ctx, *--sp);
            }
            if (unlikely(sp == stack_buf)) {
                JS_ThrowInternalError(ctx, "nip_catch");
                jsop_free(ctx, ret_val);
                JS_THROW();
            }
            sp[-1] = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_using_dispose_init)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sp[0] = JS_UNINITIALIZED;
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_using_dispose)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            JSValueConst val, method;
            JSValue ret, error_state;

            idx = get_u16(pc);
            pc += 2;
            val = var_buf[idx];
            method = var_buf[idx + 1];
            error_state = sp[-1];

            if (JS_IsNull(val) || JS_IsUndefined(val) ||
                JS_IsUninitialized(val)) {
                /* null/undefined (spec-permitted) or uninitialized
                   (declaration threw before assignment). */
                BREAK;
            }
            sf->cur_pc = pc;
            ret = JS_Call(ctx, method, val, 0, NULL);
            if (JS_IsException(ret)) {
                JSValue new_error = JS_GetException(ctx);
                if (!JS_IsUninitialized(error_state)) {
                    JSValue se;
                    se = js_new_suppressed_error(ctx, new_error,
                                                 error_state);
                    jsop_free(ctx, new_error);
                    jsop_free(ctx, error_state);
                    if (JS_IsException(se)) {
                        sp[-1] = JS_GetException(ctx);
                    } else {
                        sp[-1] = se;
                    }
                } else {
                    sp[-1] = new_error;
                }
            } else {
                jsop_free(ctx, ret);
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_using_dispose_async)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int idx;
            JSValueConst val, method;
            JSValue ret;

            idx = get_u16(pc);
            pc += 2;
            val = var_buf[idx];
            method = var_buf[idx + 1];

            if (JS_IsNull(val) || JS_IsUndefined(val) ||
                JS_IsUninitialized(val)) {
                sp[0] = JS_UNDEFINED;
                sp++;
                BREAK;
            }
            sf->cur_pc = pc;
            ret = JS_Call(ctx, method, val, 0, NULL);
            if (JS_IsException(ret))
                JS_THROW();
            sp[0] = ret;
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_using_dispose_merge)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue new_error = sp[-1];
            JSValue error_state = sp[-2];
            sp--;
            if (!JS_IsUninitialized(error_state)) {
                JSValue se = js_new_suppressed_error(ctx, new_error,
                                                     error_state);
                jsop_free(ctx, new_error);
                jsop_free(ctx, error_state);
                if (JS_IsException(se)) {
                    sp[-1] = JS_GetException(ctx);
                } else {
                    sp[-1] = se;
                }
            } else {
                sp[-1] = new_error;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_using_dispose_end)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue error_state = sp[-1];
            sp--;
            if (!JS_IsUninitialized(error_state)) {
                JS_Throw(ctx, error_state);
                JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_using_check)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int hint = pc[0];
            JSValue method;
            pc += 1;
            sf->cur_pc = pc;
            if (js_op_using_check(ctx, sp[-1], hint, &method))
                JS_THROW();
            sp[0] = method;
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_iterator_next)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        /* stack: iter_obj next catch_offset val */
        {
            JSValue ret;
            sf->cur_pc = pc;
            ret = JS_Call(ctx, sp[-3], sp[-4], 1, vc(sp - 1));
            if (JS_IsException(ret))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp[-1] = ret;
        }
        BREAK;
}

static JS_OP_FN(jsop_iterator_call)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        /* stack: iter_obj next catch_offset val */
        {
            JSValue method, ret;
            bool ret_flag;
            int flags;
            flags = *pc++;
            sf->cur_pc = pc;
            method = JS_GetProperty(ctx, sp[-4], (flags & 1) ?
                                    JS_ATOM_throw : JS_ATOM_return);
            if (JS_IsException(method))
                JS_THROW();
            if (JS_IsUndefined(method) || JS_IsNull(method)) {
                ret_flag = true;
            } else {
                if (flags & 2) {
                    /* no argument */
                    ret = JS_CallFree(ctx, method, sp[-4],
                                      0, NULL);
                } else {
                    ret = JS_CallFree(ctx, method, sp[-4],
                                      1, vc(sp - 1));
                }
                if (JS_IsException(ret))
                    JS_THROW();
                jsop_free(ctx, sp[-1]);
                sp[-1] = ret;
                ret_flag = false;
            }
            sp[0] = js_bool(ret_flag);
            sp += 1;
        }
        BREAK;
}

static JS_OP_FN(jsop_lnot)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int res;
            JSValue op1;

            op1 = sp[-1];
            if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED) {
                res = JS_VALUE_GET_INT(op1) != 0;
            } else {
                res = JS_ToBoolFree(ctx, op1);
            }
            sp[-1] = js_bool(!res);
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_field_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val, obj;
            JSAtom atom;
            JSObject *p;
            JSProperty *pr;
            JSShapeProperty *prs;

            atom = get_u32(pc);
            pc += 4;

            obj = sp[-1];
            if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
                p = JS_VALUE_GET_OBJ(obj);
                prs = find_own_property_ic(ctx, b, pc, &pr, p, atom, true);
                for(;;) {
                    if (prs) {
                        /* found */
                        if (unlikely(prs->flags & JS_PROP_TMASK)) {
                            /* a getter: called with no second lookup */
                            if (!js_prop_is_plain_getter(prs, atom))
                                goto get_field_slow_path;
                            sf->cur_pc = pc;
                            val = js_call_prop_getter(ctx, pr, sp[-1]);
                            if (unlikely(JS_IsException(val)))
                                JS_THROW();
                            break;
                        }
                        val = js_dup(pr->u.value);
                        break;
                    }
                    if (unlikely(p->is_exotic)) {
                        /* XXX: should avoid the slow path for arrays
                           and typed arrays by ensuring that 'prop' is
                           not numeric */
                        obj = JS_MKPTR(JS_TAG_OBJECT, p);
                        goto get_field_slow_path;
                    }
                    p = p->shape->proto;
                    if (!p) {
                        val = JS_UNDEFINED;
                        break;
                    }
                    prs = find_own_property(&pr, p, atom);
                    if (prs && js_prop_pic_cacheable(prs))
                        get_field_pic_record(ctx, b, pc, JS_VALUE_GET_OBJ(obj), p, prs);
                }
            } else {
            get_field_slow_path:
                sf->cur_pc = pc;
                val = JS_GetPropertyInternal(ctx, obj, atom, sp[-1], false);
                if (unlikely(JS_IsException(val)))
                    JS_THROW();
            }
            jsop_free(ctx, sp[-1]);
            sp[-1] = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_field)
{
    JSValue obj = sp[-1];

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSProperty *pr;
        JSShapeProperty *prs = jsop_ic_probe(ctx, f->b, pc + 4, &pr,
                                             JS_VALUE_GET_OBJ(obj), get_u32(pc), true);
        if (likely(prs && !(prs->flags & JS_PROP_TMASK))) {
            sp[-1] = js_dup(pr->u.value);
            jsop_free(ctx, obj);
            pc += 4;
            BREAK;
        }
        /* an accessor: the full path calls a getter itself */
    } else {
        __attribute__((musttail)) return jsop_get_field_slow(ctx, sp, pc, f, var_buf);
    }
    JS_FULL(jsop_get_field);
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_loc_field_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            /* get_loc0..3 or get_arg0..3, then get_field */
            JSValue val, obj;
            JSAtom atom;
            JSProperty *pr;
            JSShapeProperty *prs;

            atom = get_u32(pc);
            obj = (opcode == OP_get_loc_field ? var_buf : arg_buf)[pc[4]];
            pc += 5;
            if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
                prs = find_own_property_ic(ctx, b, pc, &pr, JS_VALUE_GET_OBJ(obj), atom, true);
                if (likely(prs && !(prs->flags & JS_PROP_TMASK))) {
                    *sp++ = js_dup(pr->u.value);
                    BREAK;
                }
            }
            sf->cur_pc = pc;
            val = get_field_fallback(ctx, b, pc, obj, atom);
            if (unlikely(JS_IsException(val)))
                JS_THROW();
            *sp++ = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_loc_field)
{
    JSValue obj = (pc[-1] == OP_get_loc_field ? var_buf : f->arg_buf)[pc[4]];

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSProperty *pr;
        JSShapeProperty *prs = jsop_ic_probe(ctx, f->b, pc + 5, &pr,
                                             JS_VALUE_GET_OBJ(obj), get_u32(pc), true);
        if (likely(prs && !(prs->flags & JS_PROP_TMASK))) {
            *sp++ = js_dup(pr->u.value);
            pc += 5;
            BREAK;
        }
    }
    JS_FULL(jsop_get_loc_field);
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_field2_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val, obj;
            JSAtom atom;
            JSObject *p;
            JSProperty *pr;
            JSShapeProperty *prs;

            atom = get_u32(pc);
            pc += 4;

            obj = sp[-1];
            if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
                p = JS_VALUE_GET_OBJ(obj);
                prs = find_own_property_ic(ctx, b, pc, &pr, p, atom, true);
                for(;;) {
                    if (prs) {
                        /* found */
                        if (unlikely(prs->flags & JS_PROP_TMASK)) {
                            /* a getter: called with no second lookup */
                            if (!js_prop_is_plain_getter(prs, atom))
                                goto get_field2_slow_path;
                            sf->cur_pc = pc;
                            val = js_call_prop_getter(ctx, pr, sp[-1]);
                            if (unlikely(JS_IsException(val)))
                                JS_THROW();
                            break;
                        }
                        val = js_dup(pr->u.value);
                        break;
                    }
                    if (unlikely(p->is_exotic)) {
                        /* XXX: should avoid the slow path for arrays
                           and typed arrays by ensuring that 'prop' is
                           not numeric */
                        obj = JS_MKPTR(JS_TAG_OBJECT, p);
                        goto get_field2_slow_path;
                    }
                    p = p->shape->proto;
                    if (!p) {
                        val = JS_UNDEFINED;
                        break;
                    }
                    prs = find_own_property(&pr, p, atom);
                    if (prs && js_prop_pic_cacheable(prs))
                        get_field_pic_record(ctx, b, pc, JS_VALUE_GET_OBJ(obj), p, prs);
                }
            } else {
            get_field2_slow_path:
                sf->cur_pc = pc;
                val = JS_GetPropertyInternal(ctx, obj, atom, sp[-1], false);
                if (unlikely(JS_IsException(val)))
                    JS_THROW();
            }
            *sp++ = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_field2)
{
    JSValue obj = sp[-1];

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSProperty *pr;
        JSShapeProperty *prs = jsop_ic_probe(ctx, f->b, pc + 4, &pr,
                                             JS_VALUE_GET_OBJ(obj), get_u32(pc), true);
        if (likely(prs && !(prs->flags & JS_PROP_TMASK))) {
            *sp++ = js_dup(pr->u.value);
            pc += 4;
            BREAK;
        }
        /* an accessor: the full path calls a getter itself */
    } else {
        __attribute__((musttail)) return jsop_get_field2_slow(ctx, sp, pc, f, var_buf);
    }
    JS_FULL(jsop_get_field2);
}

static __attribute__((noinline)) JS_OP_FN(jsop_put_field_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSValue obj;
            JSAtom atom;
            JSObject *p;
            JSProperty *pr;
            JSShapeProperty *prs;

            atom = get_u32(pc);
            pc += 4;

            obj = sp[-2];
            if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
                p = JS_VALUE_GET_OBJ(obj);
                prs = find_own_property_ic(ctx, b, pc, &pr, p, atom, false);
                if (!prs) {
                    /* a cached addition */
                    JSPropIC *e;
                    if (b->ic && (e = pic_get(b, pc - b->byte_code_buf)) &&
                        (e = pic_find(e, p->shape)) && e->to &&
                        e->epoch == rt->proto_epoch && p->extensible &&
                        p->class_id == JS_CLASS_OBJECT &&
                        pic_add(ctx, p, e, sp[-1])) {
                        jsop_free(ctx, obj);
                        sp -= 2;
                        BREAK;
                    }
                    goto put_field_slow_path;
                }
                if (likely((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE |
                                          JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
                    /* fast path */
                    jsop_set_value(ctx, &pr->u.value, sp[-1]);
                } else {
                    goto put_field_slow_path;
                }
                jsop_free(ctx, obj);
                sp -= 2;
            } else {
            put_field_slow_path:
                sf->cur_pc = pc;
                if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT &&
                    JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_OBJECT)
                    ret = put_field_slow(ctx, b, pc, obj, atom, sp[-1]);
                else
                    ret = JS_SetPropertyInternal2(ctx, obj, atom, sp[-1], obj,
                                                  JS_PROP_THROW_STRICT);
                jsop_free(ctx, obj);
                sp -= 2;
                if (unlikely(ret < 0))
                    JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_put_field)
{
    JSValue obj = sp[-2];

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSProperty *pr;
        JSShapeProperty *prs = jsop_ic_probe(ctx, f->b, pc + 4, &pr,
                                             JS_VALUE_GET_OBJ(obj), get_u32(pc), false);
        if (likely(prs && (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE |
                                         JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
            jsop_set_value(ctx, &pr->u.value, sp[-1]);
            jsop_free(ctx, obj);
            sp -= 2;
            pc += 4;
            BREAK;
        }
        if (prs)
            __attribute__((musttail)) return jsop_put_field_slow(ctx, sp, pc, f, var_buf);
        {
            /* a cached addition: the shape matches the one the site saw, so the
               property is not there and the prototypes have no setter for it */
            JSFunctionBytecode *b = f->b;
            JSObject *p = JS_VALUE_GET_OBJ(obj);
            JSPropIC *e;
            if (b->ic && (e = pic_get(b, pc + 4 - b->byte_code_buf)) &&
                (e = pic_find(e, p->shape)) && e->to &&
                e->epoch == ctx->rt->proto_epoch && p->extensible &&
                p->class_id == JS_CLASS_OBJECT)
                __attribute__((musttail)) return jsop_put_field_add(ctx, sp, pc, f, var_buf);
        }
    } else {
        __attribute__((musttail)) return jsop_put_field_slow(ctx, sp, pc, f, var_buf);
    }
    JS_FULL(jsop_put_field);
}

static JS_OP_FN(jsop_private_symbol)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            JSValue val;

            atom = get_u32(pc);
            pc += 4;
            val = JS_NewSymbolFromAtom(ctx, atom, JS_ATOM_TYPE_PRIVATE);
            if (JS_IsException(val))
                JS_THROW();
            *sp++ = val;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_private_field)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;
            sf->cur_pc = pc;
            val = JS_GetPrivateField(ctx, sp[-2], sp[-1]);
            jsop_free(ctx, sp[-1]);
            jsop_free(ctx, sp[-2]);
            sp[-2] = val;
            sp--;
            if (unlikely(JS_IsException(val)))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_put_private_field)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            sf->cur_pc = pc;
            ret = JS_SetPrivateField(ctx, sp[-3], sp[-1], sp[-2]);
            jsop_free(ctx, sp[-3]);
            jsop_free(ctx, sp[-1]);
            sp -= 3;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_private_field)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            ret = JS_DefinePrivateField(ctx, sp[-3], sp[-2], sp[-1]);
            jsop_free(ctx, sp[-2]);
            sp -= 2;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_field)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSAtom atom;
            atom = get_u32(pc);
            pc += 4;

            ret = define_field_ic(ctx, b, pc, sp[-2], atom, sp[-1]);
            sp--;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_set_name)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSAtom atom;
            atom = get_u32(pc);
            pc += 4;

            js_set_source_name(ctx, sp[-1], atom);
            ret = JS_DefineObjectName(ctx, sp[-1], atom, JS_PROP_CONFIGURABLE);
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_set_name_computed)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            ret = JS_DefineObjectNameComputed(ctx, sp[-1], sp[-2], JS_PROP_CONFIGURABLE);
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_set_proto)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue proto;
            proto = sp[-1];
            if (JS_IsObject(proto) || JS_IsNull(proto)) {
                if (JS_SetPrototypeInternal(ctx, sp[-2], proto, true) < 0)
                    JS_THROW();
            }
            jsop_free(ctx, proto);
            sp--;
        }
        BREAK;
}

static JS_OP_FN(jsop_set_home_object)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        js_method_set_home_object(ctx, sp[-1], sp[-2]);
        BREAK;
}

static JS_OP_FN(jsop_define_method)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue getter, setter, value;
            JSValue obj;
            JSAtom atom;
            int flags, ret, op_flags;
            bool is_computed;
#define OP_DEFINE_METHOD_METHOD 0
#define OP_DEFINE_METHOD_GETTER 1
#define OP_DEFINE_METHOD_SETTER 2
#define OP_DEFINE_METHOD_ENUMERABLE 4

            is_computed = (opcode == OP_define_method_computed);
            if (is_computed) {
                atom = JS_ValueToAtom(ctx, sp[-2]);
                if (unlikely(atom == JS_ATOM_NULL))
                    JS_THROW();
                opcode += OP_define_method - OP_define_method_computed;
            } else {
                atom = get_u32(pc);
                pc += 4;
                js_set_source_name(ctx, sp[-1], atom);
            }
            op_flags = *pc++;

            obj = sp[-2 - is_computed];
            flags = JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE |
                JS_PROP_HAS_ENUMERABLE | JS_PROP_THROW;
            if (op_flags & OP_DEFINE_METHOD_ENUMERABLE)
                flags |= JS_PROP_ENUMERABLE;
            op_flags &= 3;
            value = JS_UNDEFINED;
            getter = JS_UNDEFINED;
            setter = JS_UNDEFINED;
            if (op_flags == OP_DEFINE_METHOD_METHOD) {
                value = sp[-1];
                flags |= JS_PROP_HAS_VALUE | JS_PROP_HAS_WRITABLE | JS_PROP_WRITABLE;
            } else if (op_flags == OP_DEFINE_METHOD_GETTER) {
                getter = sp[-1];
                flags |= JS_PROP_HAS_GET;
            } else {
                setter = sp[-1];
                flags |= JS_PROP_HAS_SET;
            }
            ret = js_method_set_properties(ctx, sp[-1], atom, flags, obj);
            if (ret >= 0) {
                ret = JS_DefineProperty(ctx, obj, atom, value,
                                        getter, setter, flags);
            }
            jsop_free(ctx, sp[-1]);
            if (is_computed) {
                JS_FreeAtom(ctx, atom);
                jsop_free(ctx, sp[-2]);
            }
            sp -= 1 + is_computed;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_class)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int class_flags;
            JSAtom atom;

            atom = get_u32(pc);
            class_flags = pc[4];
            pc += 5;
            if (js_op_define_class(ctx, sp, atom, class_flags,
                                   var_refs, sf,
                                   (opcode == OP_define_class_computed)) < 0)
                JS_THROW();
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_get_array_el_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;

            /* fast path: regular/typed array element by int index */
            if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT)) {
                JSObject *p = JS_VALUE_GET_OBJ(sp[-2]);
                uint32_t idx = JS_VALUE_GET_INT(sp[-1]);
                if (likely(p->class_id == JS_CLASS_ARRAY &&
                           idx < p->u.array.count)) {
                    val = js_dup(p->u.array.u.values[idx]);
                    jsop_free(ctx, sp[-2]);
                    sp[-2] = val;
                    sp--;
                    BREAK;
                }
                if (js_get_fast_array_element(ctx, p, idx, &val)) {
                    jsop_free(ctx, sp[-2]);
                    sp[-2] = val;
                    sp--;
                    BREAK;
                }
            }
            sf->cur_pc = pc;
            val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
            jsop_free(ctx, sp[-2]);
            sp[-2] = val;
            sp--;
            if (unlikely(JS_IsException(val)))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_get_array_el)
{
    if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_OBJECT &&
               JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT)) {
        JSObject *p = JS_VALUE_GET_OBJ(sp[-2]);
        uint32_t idx = JS_VALUE_GET_INT(sp[-1]);
        if (likely(p->class_id == JS_CLASS_ARRAY && idx < p->u.array.count)) {
            JSValue obj = sp[-2];
            sp[-2] = js_dup(p->u.array.u.values[idx]);
            sp--;
            jsop_free(ctx, obj);
            BREAK;
        }
    }
    JS_FULL(jsop_get_array_el);
}

static JS_OP_FN(jsop_get_array_el2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;

            /* fast path: regular/typed array element by int index */
            if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT)) {
                JSObject *p = JS_VALUE_GET_OBJ(sp[-2]);
                uint32_t idx = JS_VALUE_GET_INT(sp[-1]);
                if (likely(p->class_id == JS_CLASS_ARRAY &&
                           idx < p->u.array.count)) {
                    sp[-1] = js_dup(p->u.array.u.values[idx]);
                    BREAK;
                }
                if (js_get_fast_array_element(ctx, p, idx, &val)) {
                    sp[-1] = val;
                    BREAK;
                }
            }
            sf->cur_pc = pc;
            val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
            sp[-1] = val;
            if (unlikely(JS_IsException(val)))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_get_ref_value)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;
            sf->cur_pc = pc;
            if (unlikely(JS_IsUndefined(sp[-2]))) {
                JSAtom atom = JS_ValueToAtom(ctx, sp[-1]);
                if (atom != JS_ATOM_NULL) {
                    JS_ThrowReferenceErrorNotDefined(ctx, atom);
                    JS_FreeAtom(ctx, atom);
                }
                JS_THROW();
            }
            {
                JSAtom atom = JS_ValueToAtom(ctx, sp[-1]);
                int ret;
                if (unlikely(atom == JS_ATOM_NULL))
                    JS_THROW();
                ret = JS_HasProperty(ctx, sp[-2], atom);
                if (ret > 0) {
                    val = JS_GetProperty(ctx, sp[-2], atom);
                } else if (ret == 0 && !is_strict_mode(ctx)) {
                    val = JS_UNDEFINED;
                } else {
                    if (ret == 0)
                        JS_ThrowReferenceErrorNotDefined(ctx, atom);
                    val = JS_EXCEPTION;
                }
                JS_FreeAtom(ctx, atom);
            }
            if (unlikely(JS_IsException(val)))
                JS_THROW();
            sp[0] = val;
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_get_super_value)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue val;
            JSAtom atom;
            sf->cur_pc = pc;
            atom = JS_ValueToAtom(ctx, sp[-1]);
            if (unlikely(atom == JS_ATOM_NULL))
                JS_THROW();
            val = JS_GetPropertyInternal(ctx, sp[-2], atom, sp[-3], false);
            JS_FreeAtom(ctx, atom);
            if (unlikely(JS_IsException(val)))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            jsop_free(ctx, sp[-2]);
            jsop_free(ctx, sp[-3]);
            sp[-3] = val;
            sp -= 2;
        }
        BREAK;
}

static JS_OP_FN(jsop_put_array_el)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSValue val;
            uint32_t idx;
            JSObject *p;

            val = sp[-1];
            if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_INT)) {
                idx = JS_VALUE_GET_INT(sp[-2]);
                if (likely(JS_VALUE_GET_TAG(sp[-3]) == JS_TAG_OBJECT)) {
                    p = JS_VALUE_GET_OBJ(sp[-3]);
                    if (likely(p->class_id == JS_CLASS_ARRAY &&
                               idx < (uint32_t)p->u.array.count)) {
                        jsop_set_value(ctx, &p->u.array.u.values[idx], val);
                        jsop_free(ctx, sp[-3]);
                        sp -= 3;
                        BREAK;
                    }
                    if (likely(p->class_id == JS_CLASS_ARRAY &&
                               idx == (uint32_t)p->u.array.count &&
                               p->fast_array &&
                               p->extensible &&
                               p->shape->proto == JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY]) &&
                               ctx->std_array_prototype)) {
                        /* fast path to add an element */
                        uint32_t array_len;
                        if (likely(JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT)) {
                            uint32_t new_len = idx + 1;
                            array_len = JS_VALUE_GET_INT(p->prop[0].u.value);
                            if (likely(new_len <= p->u.array.u1.size)) {
                                p->u.array.u.values[idx] = val;
                                p->u.array.count = new_len;
                                if (new_len > array_len)
                                    p->prop[0].u.value = js_int32(new_len);
                                jsop_free(ctx, sp[-3]);
                                sp -= 3;
                                BREAK;
                            }
                        }
                    }
                }
            }
            sf->cur_pc = pc;
            ret = JS_SetPropertyValue(ctx, sp[-3], sp[-2], sp[-1], JS_PROP_THROW_STRICT);
            jsop_free(ctx, sp[-3]);
            sp -= 3;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_put_ref_value)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret, flags;
            sf->cur_pc = pc;
            flags = JS_PROP_THROW_STRICT;
            if (unlikely(JS_IsUndefined(sp[-3]))) {
                if (is_strict_mode(ctx)) {
                    JSAtom atom = JS_ValueToAtom(ctx, sp[-2]);
                    if (atom != JS_ATOM_NULL) {
                        JS_ThrowReferenceErrorNotDefined(ctx, atom);
                        JS_FreeAtom(ctx, atom);
                    }
                    JS_THROW();
                } else {
                    sp[-3] = js_dup(ctx->global_obj);
                }
            } else {
                JSAtom atom = JS_ValueToAtom(ctx, sp[-2]);
                if (unlikely(atom == JS_ATOM_NULL))
                    JS_THROW();
                ret = JS_HasProperty(ctx, sp[-3], atom);
                if (ret == 0 && is_strict_mode(ctx)) {
                    JS_ThrowReferenceErrorNotDefined(ctx, atom);
                    ret = -1;
                }
                JS_FreeAtom(ctx, atom);
                if (unlikely(ret < 0))
                    JS_THROW();
            }
            ret = JS_SetPropertyValue(ctx, sp[-3], sp[-2], sp[-1], flags);
            jsop_free(ctx, sp[-3]);
            sp -= 3;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_put_super_value)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            JSAtom atom;
            sf->cur_pc = pc;
            if (JS_VALUE_GET_TAG(sp[-3]) != JS_TAG_OBJECT) {
                JS_ThrowTypeErrorNotAnObject(ctx);
                JS_THROW();
            }
            atom = JS_ValueToAtom(ctx, sp[-2]);
            if (unlikely(atom == JS_ATOM_NULL))
                JS_THROW();
            ret = JS_SetPropertyInternal2(ctx,
                                          sp[-3], atom,
                                          sp[-1], sp[-4],
                                          JS_PROP_THROW_STRICT);
            JS_FreeAtom(ctx, atom);
            jsop_free(ctx, sp[-4]);
            jsop_free(ctx, sp[-3]);
            jsop_free(ctx, sp[-2]);
            sp -= 4;
            if (ret < 0)
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_define_array_el)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            int ret;
            ret = JS_DefinePropertyValueValue(ctx, sp[-3], js_dup(sp[-2]), sp[-1],
                                              JS_PROP_C_W_E | JS_PROP_THROW);
            sp -= 1;
            if (unlikely(ret < 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_append)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            sf->cur_pc = pc;
            if (js_append_enumerate(ctx, sp))
                JS_THROW();
            jsop_free(ctx, *--sp);
        }
        BREAK;
}

static JS_OP_FN(jsop_copy_data_properties)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            /* stack offsets (-1 based):
               2 bits for target,
               3 bits for source,
               2 bits for exclusionList */
            int mask;

            mask = *pc++;
            sf->cur_pc = pc;
            if (JS_CopyDataProperties(ctx, sp[-1 - (mask & 3)],
                                      sp[-1 - ((mask >> 2) & 7)],
                                      sp[-1 - ((mask >> 5) & 7)], 0))
                JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_add)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                int64_t r;
                r = (int64_t)JS_VALUE_GET_INT(op1) + JS_VALUE_GET_INT(op2);
                if (unlikely(r < INT32_MIN || r > INT32_MAX))
                    sp[-2] = js_float64(r);
                else
                    sp[-2] = js_int32(r);
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_float64(JS_VALUE_GET_FLOAT64(op1) +
                                    JS_VALUE_GET_FLOAT64(op2));
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                       JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                double d1, d2;
                if (!js_arith_to_float64(op1, &d1) ||
                    !js_arith_to_float64(op2, &d2))
                    goto add_slow_case;
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_float64(d1 + d2);
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else {
            add_slow_case:
                sf->cur_pc = pc;
                if (js_add_slow(ctx, sp))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_add_loc_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue *pv;
            int idx;
            idx = *pc;
            pc += 1;

            pv = &var_buf[idx];
            if (likely(JS_VALUE_IS_BOTH_INT(*pv, sp[-1]))) {
                int64_t r;
                r = (int64_t)JS_VALUE_GET_INT(*pv) +
                    JS_VALUE_GET_INT(sp[-1]);
                if (unlikely((int)r != r))
                    *pv = __JS_NewFloat64((double)r);
                else
                    *pv = js_int32(r);
                sp--;
            } else if (JS_VALUE_IS_BOTH_FLOAT(*pv, sp[-1])) {
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                *pv = js_float64(JS_VALUE_GET_FLOAT64(*pv) +
                                 JS_VALUE_GET_FLOAT64(sp[-1]));
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else if ((JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(*pv)) &&
                        JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT) ||
                       (JS_VALUE_GET_TAG(*pv) == JS_TAG_INT &&
                        JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(sp[-1])))) {
                /* a number plus a number: no conversion can run code */
                double d1, d2;
                js_arith_to_float64(*pv, &d1);
                js_arith_to_float64(sp[-1], &d2);
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                *pv = js_float64(d1 + d2);
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else if (JS_VALUE_GET_TAG(*pv) == JS_TAG_STRING) {
                JSValue op1;
                op1 = sp[-1];
                sp--;
                sf->cur_pc = pc;
                op1 = JS_ToPrimitiveFree(ctx, op1, HINT_NONE);
                if (JS_IsException(op1))
                    JS_THROW();
                /* the local holds the only reference: append in place */
                if (JS_VALUE_GET_TAG(*pv) == JS_TAG_STRING &&
                    js_concat_string_in_place(ctx, JS_VALUE_GET_STRING(*pv), op1)) {
                    JS_FreeValue(ctx, op1);
                    BREAK;
                }
                op1 = JS_ConcatString(ctx, js_dup(*pv), op1);
                if (JS_IsException(op1))
                    JS_THROW();
                jsop_set_value(ctx, pv, op1);
            } else {
                JSValue ops[2];
                /* In case of exception, js_add_slow frees ops[0]
                   and ops[1], so we must duplicate *pv */
                sf->cur_pc = pc;
                ops[0] = js_dup(*pv);
                ops[1] = sp[-1];
                sp--;
                if (js_add_slow(ctx, ops + 2))
                    JS_THROW();
                jsop_set_value(ctx, pv, ops[0]);
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_add_loc)
{
    JSValue *pv = &var_buf[*pc];

    if (likely(JS_VALUE_IS_BOTH_INT(*pv, sp[-1]))) {
        int64_t r = (int64_t)JS_VALUE_GET_INT(*pv) + JS_VALUE_GET_INT(sp[-1]);
        if (likely((int)r == r)) {
            *pv = js_int32(r);
            sp--;
            pc += 1;
            BREAK;
        }
    } else if (JS_VALUE_IS_BOTH_FLOAT(*pv, sp[-1])) {
        JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
        *pv = js_float64(JS_VALUE_GET_FLOAT64(*pv) + JS_VALUE_GET_FLOAT64(sp[-1]));
        JS_X87_FPCW_RESTORE(fpcw);
        sp--;
        pc += 1;
        BREAK;
    } else if (JS_VALUE_GET_TAG(*pv) == JS_TAG_STRING &&
               js_concat_string_in_place(ctx, JS_VALUE_GET_STRING(*pv), sp[-1])) {
        /* the local holds the only reference: append in place */
        JS_FreeValue(ctx, sp[-1]);
        sp--;
        pc += 1;
        BREAK;
    }
    JS_FULL(jsop_add_loc);
}

static JS_OP_FN(jsop_plus)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            uint32_t tag;
            op1 = sp[-1];
            tag = JS_VALUE_GET_TAG(op1);
            if (tag == JS_TAG_INT || JS_TAG_IS_FLOAT64(tag)) {
            } else {
                sf->cur_pc = pc;
                if (js_unary_arith_slow(ctx, sp, opcode))
                    JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_neg)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            uint32_t tag;
            int val;
            double d;
            op1 = sp[-1];
            tag = JS_VALUE_GET_TAG(op1);
            if (tag == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                /* Note: -0 cannot be expressed as integer */
                if (unlikely(val == 0)) {
                    d = -0.0;
                    goto neg_fp_res;
                }
                if (unlikely(val == INT32_MIN)) {
                    d = -(double)val;
                    goto neg_fp_res;
                }
                sp[-1] = js_int32(-val);
            } else if (JS_TAG_IS_FLOAT64(tag)) {
                d = -JS_VALUE_GET_FLOAT64(op1);
            neg_fp_res:
                sp[-1] = js_float64(d);
            } else {
                sf->cur_pc = pc;
                if (js_unary_arith_slow(ctx, sp, opcode))
                    JS_THROW();
            }
        }
        BREAK;
}

static __attribute__((noinline)) JS_OP_FN(jsop_inc_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            op1 = sp[-1];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MAX))
                    goto inc_slow;
                sp[-1] = js_int32(val + 1);
            } else {
            inc_slow:
                sf->cur_pc = pc;
                if (js_unary_arith_slow(ctx, sp, opcode))
                    JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_inc)
{
    JSValue op1 = sp[-1];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MAX)) {
        sp[-1] = js_int32(JS_VALUE_GET_INT(op1) + 1);
        BREAK;
    }
    JS_FULL(jsop_inc);
}

static __attribute__((noinline)) JS_OP_FN(jsop_dec_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            op1 = sp[-1];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MIN))
                    goto dec_slow;
                sp[-1] = js_int32(val - 1);
            } else {
            dec_slow:
                sf->cur_pc = pc;
                if (js_unary_arith_slow(ctx, sp, opcode))
                    JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_dec)
{
    JSValue op1 = sp[-1];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MIN)) {
        sp[-1] = js_int32(JS_VALUE_GET_INT(op1) - 1);
        BREAK;
    }
    JS_FULL(jsop_dec);
}

static __attribute__((noinline)) JS_OP_FN(jsop_post_inc_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            op1 = sp[-1];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MAX))
                    goto post_inc_slow;
                sp[0] = js_int32(val + 1);
            } else {
            post_inc_slow:
                sf->cur_pc = pc;
                if (js_post_inc_slow(ctx, sp, opcode))
                    JS_THROW();
            }
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_post_inc)
{
    JSValue op1 = sp[-1];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MAX)) {
        sp[0] = js_int32(JS_VALUE_GET_INT(op1) + 1);
        sp++;
        BREAK;
    }
    JS_FULL(jsop_post_inc);
}

static __attribute__((noinline)) JS_OP_FN(jsop_post_dec_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            op1 = sp[-1];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MIN))
                    goto post_dec_slow;
                sp[0] = js_int32(val - 1);
            } else {
            post_dec_slow:
                sf->cur_pc = pc;
                if (js_post_inc_slow(ctx, sp, opcode))
                    JS_THROW();
            }
            sp++;
        }
        BREAK;
}

static JS_OP_FN(jsop_post_dec)
{
    JSValue op1 = sp[-1];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MIN)) {
        sp[0] = js_int32(JS_VALUE_GET_INT(op1) - 1);
        sp++;
        BREAK;
    }
    JS_FULL(jsop_post_dec);
}

static __attribute__((noinline)) JS_OP_FN(jsop_inc_loc_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            int idx;
            idx = *pc;
            pc += 1;

            op1 = var_buf[idx];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MAX))
                    goto inc_loc_slow;
                var_buf[idx] = js_int32(val + 1);
            } else {
            inc_loc_slow:
                sf->cur_pc = pc;
                /* must duplicate otherwise the variable value may
                   be destroyed before JS code accesses it */
                op1 = js_dup(op1);
                if (js_unary_arith_slow(ctx, &op1 + 1, OP_inc))
                    JS_THROW();
                jsop_set_value(ctx, &var_buf[idx], op1);
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_inc_loc)
{
    JSValue op1 = var_buf[*pc];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MAX)) {
        var_buf[*pc] = js_int32(JS_VALUE_GET_INT(op1) + 1);
        pc += 1;
        BREAK;
    }
    JS_FULL(jsop_inc_loc);
}

static __attribute__((noinline)) JS_OP_FN(jsop_dec_loc_full)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            int val;
            int idx;
            idx = *pc;
            pc += 1;

            op1 = var_buf[idx];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                val = JS_VALUE_GET_INT(op1);
                if (unlikely(val == INT32_MIN))
                    goto dec_loc_slow;
                var_buf[idx] = js_int32(val - 1);
            } else {
            dec_loc_slow:
                sf->cur_pc = pc;
                /* must duplicate otherwise the variable value may
                   be destroyed before JS code accesses it */
                op1 = js_dup(op1);
                if (js_unary_arith_slow(ctx, &op1 + 1, OP_dec))
                    JS_THROW();
                jsop_set_value(ctx, &var_buf[idx], op1);
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_dec_loc)
{
    JSValue op1 = var_buf[*pc];

    if (likely(JS_VALUE_GET_TAG(op1) == JS_TAG_INT && JS_VALUE_GET_INT(op1) != INT32_MIN)) {
        var_buf[*pc] = js_int32(JS_VALUE_GET_INT(op1) - 1);
        pc += 1;
        BREAK;
    }
    JS_FULL(jsop_dec_loc);
}

static JS_OP_FN(jsop_not)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            op1 = sp[-1];
            if (JS_VALUE_GET_TAG(op1) == JS_TAG_INT) {
                sp[-1] = js_int32(~JS_VALUE_GET_INT(op1));
            } else {
                sf->cur_pc = pc;
                if (js_not_slow(ctx, sp))
                    JS_THROW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_shl)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                uint32_t v1, v2;
                v1 = JS_VALUE_GET_INT(op1);
                v2 = JS_VALUE_GET_INT(op2) & 0x1f;
                sp[-2] = js_int32(v1 << v2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_binary_logic_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_shr)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                uint32_t v2;
                v2 = JS_VALUE_GET_INT(op2);
                v2 &= 0x1f;
                sp[-2] = js_uint32((uint32_t)JS_VALUE_GET_INT(op1) >> v2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_shr_slow(ctx, sp))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_sar)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                uint32_t v2;
                v2 = JS_VALUE_GET_INT(op2);
                if (unlikely(v2 > 0x1f)) {
                    v2 &= 0x1f;
                }
                sp[-2] = js_int32((int)JS_VALUE_GET_INT(op1) >> v2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_binary_logic_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_and)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_int32(JS_VALUE_GET_INT(op1) & JS_VALUE_GET_INT(op2));
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_binary_logic_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_or)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_int32(JS_VALUE_GET_INT(op1) | JS_VALUE_GET_INT(op2));
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_binary_logic_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_xor)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_int32(JS_VALUE_GET_INT(op1) ^ JS_VALUE_GET_INT(op2));
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_binary_logic_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_lt)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) < JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) < JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) < js_number_to_double(op2));
                sp--;
            } else if (0 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) < 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (0 && js_cmp_nullish(op1, op2, 0)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 0) < 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_relational_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_lte)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) <= JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) <= JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) <= js_number_to_double(op2));
                sp--;
            } else if (0 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) <= 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (0 && js_cmp_nullish(op1, op2, 0)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 0) <= 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_relational_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_gt)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) > JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) > JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) > js_number_to_double(op2));
                sp--;
            } else if (0 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) > 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (0 && js_cmp_nullish(op1, op2, 0)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 0) > 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_relational_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_gte)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) >= JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) >= JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) >= js_number_to_double(op2));
                sp--;
            } else if (0 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) >= 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (0 && js_cmp_nullish(op1, op2, 0)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 0) >= 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_relational_slow(ctx, sp, opcode))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_eq)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) == JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) == JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) == js_number_to_double(op2));
                sp--;
            } else if (1 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) == 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (1 && js_cmp_nullish(op1, op2, 1)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 1) == 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_eq_slow(ctx, sp, 0))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_neq)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) != JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) != JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) != js_number_to_double(op2));
                sp--;
            } else if (1 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) != 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (1 && js_cmp_nullish(op1, op2, 1)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 1) != 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_eq_slow(ctx, sp, 1))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_strict_eq)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) == JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) == JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) == js_number_to_double(op2));
                sp--;
            } else if (2 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) == 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (2 && js_cmp_nullish(op1, op2, 2)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 2) == 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_strict_eq_slow(ctx, sp, 0))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_strict_neq)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

            {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_INT(op1) != JS_VALUE_GET_INT(op2));
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                sp[-2] = js_bool(JS_VALUE_GET_FLOAT64(op1) != JS_VALUE_GET_FLOAT64(op2));
                sp--;
            } else if (js_value_is_number(op1) && js_value_is_number(op2)) {
                sp[-2] = js_bool(js_number_to_double(op1) != js_number_to_double(op2));
                sp--;
            } else if (2 && JS_VALUE_GET_TAG(op1) == JS_TAG_OBJECT &&
                       JS_VALUE_GET_TAG(op2) == JS_TAG_OBJECT) {
                sp[-2] = js_bool((JS_VALUE_GET_OBJ(op1) == JS_VALUE_GET_OBJ(op2)) != 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else if (2 && js_cmp_nullish(op1, op2, 2)) {
                sp[-2] = js_bool(js_eq_nullish(op1, op2, 2) != 1);
                jsop_free(ctx, op1);
                jsop_free(ctx, op2);
                sp--;
            } else {
                sf->cur_pc = pc;
                if (js_strict_eq_slow(ctx, sp, 1))
                    JS_THROW();
                sp--;
            }
            }
        BREAK;
}

static JS_OP_FN(jsop_in)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_operator_in(ctx, sp))
            JS_THROW();
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_private_in)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        if (js_operator_private_in(ctx, sp))
            JS_THROW();
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_instanceof)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_operator_instanceof(ctx, sp))
            JS_THROW();
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_typeof)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSValue op1;
            JSAtom atom;

            op1 = sp[-1];
            atom = js_operator_typeof(ctx, op1);
            jsop_free(ctx, op1);
            sp[-1] = JS_AtomToString(ctx, atom);
        }
        BREAK;
}

static JS_OP_FN(jsop_delete)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        sf->cur_pc = pc;
        if (js_operator_delete(ctx, sp))
            JS_THROW();
        sp--;
        BREAK;
}

static JS_OP_FN(jsop_delete_var)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            int ret;

            atom = get_u32(pc);
            pc += 4;

            sf->cur_pc = pc;
            ret = JS_DeleteGlobalVar(ctx, atom);
            if (unlikely(ret < 0))
                JS_THROW();
            *sp++ = js_bool(ret);
        }
        BREAK;
}

static JS_OP_FN(jsop_to_object)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        if (JS_VALUE_GET_TAG(sp[-1]) != JS_TAG_OBJECT) {
            sf->cur_pc = pc;
            if (JS_IsNull(sp[-1]) || JS_IsUndefined(sp[-1])) {
                js_throw_destructure(ctx, sp[-1], pc, b->byte_code_buf + b->byte_code_len);
                JS_THROW();
            }
            ret_val = JS_ToObject(ctx, sp[-1]);
            if (JS_IsException(ret_val))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp[-1] = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_to_propkey)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        switch (JS_VALUE_GET_TAG(sp[-1])) {
        case JS_TAG_INT:
        case JS_TAG_STRING:
        case JS_TAG_SYMBOL:
            break;
        default:
            sf->cur_pc = pc;
            ret_val = JS_ToPropertyKey(ctx, sp[-1]);
            if (JS_IsException(ret_val))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp[-1] = ret_val;
            break;
        }
        BREAK;
}

static JS_OP_FN(jsop_to_propkey2)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        /* must be tested first */
        if (unlikely(JS_IsUndefined(sp[-2]) || JS_IsNull(sp[-2]))) {
            sf->cur_pc = pc;
            JS_ThrowTypeError(ctx, "Cannot access property of undefined or null");
            JS_THROW();
        }
        switch (JS_VALUE_GET_TAG(sp[-1])) {
        case JS_TAG_INT:
        case JS_TAG_STRING:
        case JS_TAG_SYMBOL:
            break;
        default:
            sf->cur_pc = pc;
            ret_val = JS_ToPropertyKey(ctx, sp[-1]);
            if (JS_IsException(ret_val))
                JS_THROW();
            jsop_free(ctx, sp[-1]);
            sp[-1] = ret_val;
            break;
        }
        BREAK;
}

static JS_OP_FN(jsop_with_get_var)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        {
            JSAtom atom;
            int32_t diff;
            JSValue obj, val;
            int ret, is_with;
            atom = get_u32(pc);
            diff = get_u32(pc + 4);
            is_with = pc[8];
            pc += 9;
            sf->cur_pc = pc;

            obj = sp[-1];
            ret = JS_HasProperty(ctx, obj, atom);
            if (unlikely(ret < 0))
                JS_THROW();
            if (ret) {
                if (is_with) {
                    ret = js_has_unscopable(ctx, obj, atom);
                    if (unlikely(ret < 0))
                        JS_THROW();
                    if (ret)
                        goto no_with;
                }
                switch (opcode) {
                case OP_with_get_var:
                    ret = JS_HasProperty(ctx, obj, atom);
                    if (unlikely(ret < 0))
                        JS_THROW();
                    
                    if (ret == 0) {
                        if (is_strict_mode(ctx)) {
                            JS_ThrowReferenceErrorNotDefined(ctx, atom);
                            JS_THROW();
                        }
                        val = JS_UNDEFINED;
                    } else {
                        val = JS_GetProperty(ctx, obj, atom);
                        if (unlikely(JS_IsException(val)))
                            JS_THROW();
                    }
                    jsop_set_value(ctx, &sp[-1], val);
                    break;
                case OP_with_put_var:
                    ret = JS_HasProperty(ctx, obj, atom);
                    if (ret == 0 && is_strict_mode(ctx)) {
                        JS_ThrowReferenceErrorNotDefined(ctx, atom);
                        ret = -1;
                    }
                    if (unlikely(ret < 0))
                        JS_THROW();
                    ret = JS_SetPropertyInternal(ctx, obj, atom, sp[-2],
                                                 JS_PROP_THROW_STRICT);
                    jsop_free(ctx, sp[-1]);
                    sp -= 2;
                    if (unlikely(ret < 0))
                        JS_THROW();
                    break;
                case OP_with_delete_var:
                    ret = JS_DeleteProperty(ctx, obj, atom, 0);
                    if (unlikely(ret < 0))
                        JS_THROW();
                    jsop_free(ctx, sp[-1]);
                    sp[-1] = js_bool(ret);
                    break;
                case OP_with_make_ref:
                    /* produce a pair object/propname on the stack */
                    *sp++ = JS_AtomToValue(ctx, atom);
                    break;
                case OP_with_get_ref:
                    /* produce a pair object/method on the stack */
                    ret = JS_HasProperty(ctx, obj, atom);
                    if (unlikely(ret < 0))
                        JS_THROW();
                    if (ret == 0) {
                        if (is_strict_mode(ctx)) {
                            JS_ThrowReferenceErrorNotDefined(ctx, atom);
                            JS_THROW();
                        }
                        val = JS_UNDEFINED;
                    } else {
                        val = JS_GetProperty(ctx, obj, atom);
                        if (unlikely(JS_IsException(val)))
                            JS_THROW();
                    }
                    if (!is_with) {
                        /* not an object environment record */
                        jsop_free(ctx, sp[-1]);
                        sp[-1] = JS_UNDEFINED;
                    }
                    *sp++ = val;
                    break;
                case OP_with_get_ref_undef:
                    /* produce a pair undefined/function on the stack */
                    val = JS_GetProperty(ctx, obj, atom);
                    if (unlikely(JS_IsException(val)))
                        JS_THROW();
                    jsop_free(ctx, sp[-1]);
                    sp[-1] = JS_UNDEFINED;
                    *sp++ = val;
                    break;
                }
                pc += diff - 5;
            } else {
            no_with:
                /* if not jumping, drop the object argument */
                jsop_free(ctx, sp[-1]);
                sp--;
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_nop)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i;

        BREAK;
}

/* the end of a call that returns normally: the same as the label done in js_op_step */
static no_inline JSValue js_op_finish(JSContext *ctx, JSValue *sp, JSInterpFrame *f, JSValue ret_val)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf = f->sf;
    JSValue *pval;

    if (unlikely(sf->var_ref_count != 0)) {
        /* variable references reference the stack: must close them */
        close_var_refs(rt, sf);
    }
    /* free the local variables and stack */
    for(pval = f->local_buf; pval < sp; pval++) {
        jsop_free(ctx, *pval);
    }
    rt->current_stack_frame = sf->prev_frame;
    return ret_val;
}

/* a case that needs its slow path: js_op_step runs the opcode again, from the start */
#define JS_SLOW() do { __attribute__((musttail)) return js_op_step(ctx, sp, pc, f, var_buf); } while (0)

static JS_OP_FN(jsop_call_constructor)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            call_argc = get_u16(pc);
            pc += 2;
            call_argv = sp - call_argc;
            sf->cur_pc = pc;
            ret_val = JS_CallConstructorInternal(ctx, call_argv[-2],
                                                 call_argv[-1], call_argc,
                                                 vc(call_argv), 0);
            if (unlikely(JS_IsException(ret_val)))
                JS_THROW();
            for(i = -2; i < call_argc; i++)
                jsop_free(ctx, call_argv[i]);
            sp -= call_argc + 2;
            *sp++ = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_array_from)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            call_argc = get_u16(pc);
            pc += 2;
            call_argv = sp - call_argc;
            ret_val = JS_NewArrayFrom(ctx, call_argc, call_argv);
            sp -= call_argc;
            if (unlikely(JS_IsException(ret_val)))
                JS_THROW();
            *sp++ = ret_val;
        }
        BREAK;
}

static JS_OP_FN(jsop_return)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        ret_val = *--sp;
        return js_op_finish(ctx, sp, f, ret_val);
}

static JS_OP_FN(jsop_return_undef)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        ret_val = JS_UNDEFINED;
        return js_op_finish(ctx, sp, f, ret_val);
}

static JS_OP_FN(jsop_check_ctor_return)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        /* return true if 'this' should be returned */
        if (!JS_IsObject(sp[-1])) {
            if (!JS_IsUndefined(sp[-1])) {
                JS_ThrowTypeErrorAtom(caller_ctx, "Cannot return a non-object type in the constructor of a derived class %s.", b->func_name);
                JS_THROW();
            }
            sp[0] = JS_TRUE;
        } else {
            sp[0] = JS_FALSE;
        }
        sp++;
        BREAK;
}

static JS_OP_FN(jsop_check_ctor)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        if (JS_IsUndefined(new_target)) {
        non_ctor_call:
            JS_ThrowTypeErrorAtom(ctx, b->func_name == JS_ATOM_NULL || b->func_name == JS_ATOM_empty_string ?
                                 "Cannot call a class constructor without |new|" :
                                 "Cannot call a class constructor %s without |new|", b->func_name);
            JS_THROW();
        }
        BREAK;
}

static JS_OP_FN(jsop_sub)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                int64_t r;
                r = (int64_t)JS_VALUE_GET_INT(op1) - JS_VALUE_GET_INT(op2);
                if (unlikely((int)r != r))
                    sp[-2] = __JS_NewFloat64((double)r);
                else
                    sp[-2] = js_int32(r);
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_float64(JS_VALUE_GET_FLOAT64(op1) -
                                    JS_VALUE_GET_FLOAT64(op2));
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                       JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                double d1, d2;
                if (!js_arith_to_float64(op1, &d1) ||
                    !js_arith_to_float64(op2, &d2))
                    JS_SLOW();
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_float64(d1 - d2);
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else {
                JS_SLOW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_mul)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            JSValue op1, op2;
            double d;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                int32_t v1, v2;
                int64_t r;
                v1 = JS_VALUE_GET_INT(op1);
                v2 = JS_VALUE_GET_INT(op2);
                r = (int64_t)v1 * v2;
                if (unlikely((int)r != r)) {
                    d = (double)r;
                    goto mul_fp_res;
                }
                /* need to test zero case for -0 result */
                if (unlikely(r == 0 && (v1 | v2) < 0)) {
                    d = -0.0;
                    goto mul_fp_res;
                }
                sp[-2] = js_int32(r);
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                d = JS_VALUE_GET_FLOAT64(op1) * JS_VALUE_GET_FLOAT64(op2);
                JS_X87_FPCW_RESTORE(fpcw);
            mul_fp_res:
                sp[-2] = js_float64(d);
                sp--;
            } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                       JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                double d1, d2;
                if (!js_arith_to_float64(op1, &d1) ||
                    !js_arith_to_float64(op2, &d2))
                    JS_SLOW();
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                d = d1 * d2;
                JS_X87_FPCW_RESTORE(fpcw);
                goto mul_fp_res;
            } else {
                JS_SLOW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_div)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                int v1, v2;
                v1 = JS_VALUE_GET_INT(op1);
                v2 = JS_VALUE_GET_INT(op2);
                sp[-2] = js_number((double)v1 / (double)v2);
                sp--;
            } else if ((JS_JIT_NOTE(pc, op1, op2), JS_VALUE_IS_BOTH_FLOAT(op1, op2))) {
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_number(JS_VALUE_GET_FLOAT64(op1) /
                                   JS_VALUE_GET_FLOAT64(op2));
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                       JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                double d1, d2;
                if (!js_arith_to_float64(op1, &d1) ||
                    !js_arith_to_float64(op2, &d2))
                    JS_SLOW();
                JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                sp[-2] = js_number(d1 / d2);
                JS_X87_FPCW_RESTORE(fpcw);
                sp--;
            } else {
                JS_SLOW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_mod)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        {
            JSValue op1, op2;
            op1 = sp[-2];
            op2 = sp[-1];
            if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                int v1, v2, r;
                v1 = JS_VALUE_GET_INT(op1);
                v2 = JS_VALUE_GET_INT(op2);
                /* We must avoid v2 = 0, v1 = INT32_MIN and v2 =
                   -1 and the cases where the result is -0. */
                if (unlikely(v1 < 0 || v2 <= 0))
                    JS_SLOW();
                r = v1 % v2;
                sp[-2] = js_int32(r);
                sp--;
            } else {
                JS_SLOW();
            }
        }
        BREAK;
}

static JS_OP_FN(jsop_is_undefined_or_null)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_UNDEFINED ||
            JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_NULL) {
            { sp[-1] = JS_TRUE; BREAK; }
        } else {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_FALSE; BREAK; }
        }
}

static JS_OP_FN(jsop_is_undefined)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_UNDEFINED) {
            { sp[-1] = JS_TRUE; BREAK; }
        } else {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_FALSE; BREAK; }
        }
}

static JS_OP_FN(jsop_is_null)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_NULL) {
            { sp[-1] = JS_TRUE; BREAK; }
        } else {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_FALSE; BREAK; }
        }
        /* XXX: could merge to a single opcode */
}

static JS_OP_FN(jsop_typeof_is_undefined)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        /* different from OP_is_undefined because of isHTMLDDA */
        if (js_operator_typeof(ctx, sp[-1]) == JS_ATOM_undefined) {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_TRUE; BREAK; }
        } else {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_FALSE; BREAK; }
        }
}

static JS_OP_FN(jsop_typeof_is_function)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue *pval, ret_val;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv;

        if (js_operator_typeof(ctx, sp[-1]) == JS_ATOM_function) {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_TRUE; BREAK; }
        } else {
            { jsop_free(ctx, sp[-1]); sp[-1] = JS_FALSE; BREAK; }
        }
}

static JS_OP_FN(jsop_call)
{
    JSStackFrame *sf = f->sf;
    int opcode = pc[-1], i, call_argc;
    JSValue *call_argv, ret_val;

    if (opcode == OP_call) {
        call_argc = get_u16(pc);
        pc += 2;
    } else {
        call_argc = opcode - OP_call0;
    }
    call_argv = sp - call_argc;
    sf->cur_pc = pc;
    ret_val = JS_CallInternal(ctx, call_argv[-1], JS_UNDEFINED,
                              JS_UNDEFINED, call_argc,
                              vc(call_argv), 0);
    if (unlikely(JS_IsException(ret_val)))
        JS_THROW();
    for(i = -1; i < call_argc; i++)
        jsop_free(ctx, call_argv[i]);
    sp -= call_argc + 1;
    *sp++ = ret_val;
    BREAK;
}

static JS_OP_FN(jsop_call_method)
{
    JSStackFrame *sf = f->sf;
    int i, call_argc;
    JSValue *call_argv, ret_val;

    call_argc = get_u16(pc);
    pc += 2;
    call_argv = sp - call_argc;
    sf->cur_pc = pc;
    ret_val = JS_CallInternal(ctx, call_argv[-1], call_argv[-2],
                              JS_UNDEFINED, call_argc,
                              vc(call_argv), 0);
    if (unlikely(JS_IsException(ret_val)))
        JS_THROW();
    for(i = -2; i < call_argc; i++)
        jsop_free(ctx, call_argv[i]);
    sp -= call_argc + 2;
    *sp++ = ret_val;
    BREAK;
}

/* Runs the opcode before pc, then tail-calls the handler of the next one. It is the
   switch of the former interpreter loop: every opcode without a handler of its own
   comes here, and so do the slow paths of the handlers and every exception. */
static JS_OP_FN(js_op_step)
{
    JSRuntime *rt = ctx->rt;
    JSContext *caller_ctx = f->caller_ctx;
    JSValueConst func_obj = f->func_obj;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValueConst this_obj = f->this_obj;
    JSValueConst new_target = f->new_target;
    int argc = f->argc;
    JSValueConst *argv = f->argv;
    int flags = f->flags;
    JSValue *local_buf = f->local_buf;
    JSValue *stack_buf = f->stack_buf;
    JSValue *arg_buf = f->arg_buf;
    JSVarRef **var_refs = f->var_refs;
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSValue ret_val, *pval;
    int opcode, i;

    (void)p; (void)i;
    if (unlikely(f->throwing)) {
        f->throwing = false;
        goto exception;
    }
    {
        int call_argc;
        JSValue *call_argv;

        SWITCH(pc) {
        CASE(OP_call0):
        CASE(OP_call1):
        CASE(OP_call2):
        CASE(OP_call3):
            call_argc = opcode - OP_call0;
            goto has_call_argc;
        CASE(OP_tail_call):
            if (unlikely((uintptr_t)local_buf < rt->tail_limit) && b->is_strict_mode) {
                call_argc = get_u16(pc);
                call_argv = sp - call_argc;
                if (js_set_tail_call(ctx, call_argv[-1], JS_UNDEFINED, call_argc, call_argv)) {
                    sp = call_argv - 1;
                    ret_val = JS_TAIL_CALL;
                    goto done;
                }
            }
            /* fall thru */
        CASE(OP_call):
            {
                call_argc = get_u16(pc);
                pc += 2;
                goto has_call_argc;
            has_call_argc:
                call_argv = sp - call_argc;
                sf->cur_pc = pc;
                ret_val = JS_CallInternal(ctx, call_argv[-1], JS_UNDEFINED,
                                          JS_UNDEFINED, call_argc,
                                          vc(call_argv), 0);
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                if (opcode == OP_tail_call)
                    goto done;
                for(i = -1; i < call_argc; i++)
                    jsop_free(ctx, call_argv[i]);
                sp -= call_argc + 1;
                *sp++ = ret_val;
            }
            BREAK;
        CASE(OP_call_constructor):
            {
                call_argc = get_u16(pc);
                pc += 2;
                call_argv = sp - call_argc;
                sf->cur_pc = pc;
                ret_val = JS_CallConstructorInternal(ctx, call_argv[-2],
                                                     call_argv[-1], call_argc,
                                                     vc(call_argv), 0);
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                for(i = -2; i < call_argc; i++)
                    jsop_free(ctx, call_argv[i]);
                sp -= call_argc + 2;
                *sp++ = ret_val;
            }
            BREAK;
        CASE(OP_tail_call_method):
            if (unlikely((uintptr_t)local_buf < rt->tail_limit) && b->is_strict_mode) {
                call_argc = get_u16(pc);
                call_argv = sp - call_argc;
                if (js_set_tail_call(ctx, call_argv[-1], call_argv[-2], call_argc, call_argv)) {
                    sp = call_argv - 2;
                    ret_val = JS_TAIL_CALL;
                    goto done;
                }
            }
            /* fall thru */
        CASE(OP_call_method):
            {
                call_argc = get_u16(pc);
                pc += 2;
                call_argv = sp - call_argc;
                sf->cur_pc = pc;
                ret_val = JS_CallInternal(ctx, call_argv[-1], call_argv[-2],
                                          JS_UNDEFINED, call_argc,
                                          vc(call_argv), 0);
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                if (opcode == OP_tail_call_method)
                    goto done;
                for(i = -2; i < call_argc; i++)
                    jsop_free(ctx, call_argv[i]);
                sp -= call_argc + 2;
                *sp++ = ret_val;
            }
            BREAK;
        CASE(OP_array_from):
            {
                call_argc = get_u16(pc);
                pc += 2;
                call_argv = sp - call_argc;
                ret_val = JS_NewArrayFrom(ctx, call_argc, call_argv);
                sp -= call_argc;
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                *sp++ = ret_val;
            }
            BREAK;

        CASE(OP_apply):
            {
                int magic;
                magic = get_u16(pc);
                pc += 2;
                sf->cur_pc = pc;

                if (unlikely((uintptr_t)local_buf < rt->tail_limit) &&
                    *pc == OP_return && b->is_strict_mode && !(magic & 1)) {
                    ret_val = js_set_tail_apply(ctx, &sp[-3]);
                    if (!JS_IsUndefined(ret_val)) {
                        if (!js_is_tail_call(ret_val))
                            goto exception;
                        sp -= 3;
                        goto done;
                    }
                }
                ret_val = js_function_apply(ctx, sp[-3], 2, vc(&sp[-2]), magic);
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                jsop_free(ctx, sp[-3]);
                jsop_free(ctx, sp[-2]);
                jsop_free(ctx, sp[-1]);
                sp -= 3;
                *sp++ = ret_val;
            }
            BREAK;
        CASE(OP_return):
            ret_val = *--sp;
            goto done;
        CASE(OP_return_undef):
            ret_val = JS_UNDEFINED;
            goto done;

        CASE(OP_check_ctor_return):
            /* return true if 'this' should be returned */
            if (!JS_IsObject(sp[-1])) {
                if (!JS_IsUndefined(sp[-1])) {
                    JS_ThrowTypeErrorAtom(caller_ctx, "Cannot return a non-object type in the constructor of a derived class %s.", b->func_name);
                    goto exception;
                }
                sp[0] = JS_TRUE;
            } else {
                sp[0] = JS_FALSE;
            }
            sp++;
            BREAK;
        CASE(OP_check_ctor):
            if (JS_IsUndefined(new_target)) {
            non_ctor_call:
                JS_ThrowTypeErrorAtom(ctx, b->func_name == JS_ATOM_NULL || b->func_name == JS_ATOM_empty_string ?
                                     "Cannot call a class constructor without |new|" :
                                     "Cannot call a class constructor %s without |new|", b->func_name);
                goto exception;
            }
            BREAK;
        CASE(OP_init_ctor):
            {
                JSValue super, ret;
                sf->cur_pc = pc;
                if (JS_IsUndefined(new_target))
                    goto non_ctor_call;
                super = JS_GetPrototype(ctx, func_obj);
                if (JS_IsException(super))
                    goto exception;
                ret = JS_CallConstructor2(ctx, super, new_target, argc, argv);
                jsop_free(ctx, super);
                if (JS_IsException(ret))
                    goto exception;
                *sp++ = ret;
            }
            BREAK;
        CASE(OP_eval):
            {
                JSValue obj;
                int scope_idx;
                call_argc = get_u16(pc);
                scope_idx = eval_scope_operand_decode(get_u16(pc + 2));
                pc += 4;
                call_argv = sp - call_argc;
                sf->cur_pc = pc;
                if (js_same_value(ctx, call_argv[-1], ctx->eval_obj)) {
                    if (call_argc >= 1)
                        obj = call_argv[0];
                    else
                        obj = JS_UNDEFINED;
                    ret_val = JS_EvalObject(ctx, JS_UNDEFINED, obj,
                                            JS_EVAL_TYPE_DIRECT, scope_idx);
                } else if (unlikely((uintptr_t)local_buf < rt->tail_limit) &&
                    *pc == OP_return && b->is_strict_mode &&
                           b->func_kind == JS_FUNC_NORMAL &&
                           js_set_tail_call(ctx, call_argv[-1], JS_UNDEFINED,
                                            call_argc, call_argv)) {
                    sp = call_argv - 1;
                    ret_val = JS_TAIL_CALL;
                    goto done;
                } else {
                    ret_val = JS_CallInternal(ctx, call_argv[-1], JS_UNDEFINED,
                                              JS_UNDEFINED, call_argc,
                                              vc(call_argv), 0);
                }
                if (unlikely(JS_IsException(ret_val)))
                    goto exception;
                for(i = -1; i < call_argc; i++)
                    jsop_free(ctx, call_argv[i]);
                sp -= call_argc + 1;
                *sp++ = ret_val;
            }
            BREAK;
            /* could merge with OP_apply */
        CASE(OP_sub):
            {
                JSValue op1, op2;
                op1 = sp[-2];
                op2 = sp[-1];
                if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                    int64_t r;
                    r = (int64_t)JS_VALUE_GET_INT(op1) - JS_VALUE_GET_INT(op2);
                    if (unlikely((int)r != r))
                        sp[-2] = __JS_NewFloat64((double)r);
                    else
                        sp[-2] = js_int32(r);
                    sp--;
                } else if (JS_VALUE_IS_BOTH_FLOAT(op1, op2)) {
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    sp[-2] = js_float64(JS_VALUE_GET_FLOAT64(op1) -
                                        JS_VALUE_GET_FLOAT64(op2));
                    JS_X87_FPCW_RESTORE(fpcw);
                    sp--;
                } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                           JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                    /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                    double d1, d2;
                    if (!js_arith_to_float64(op1, &d1) ||
                        !js_arith_to_float64(op2, &d2))
                        goto binary_arith_slow;
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    sp[-2] = js_float64(d1 - d2);
                    JS_X87_FPCW_RESTORE(fpcw);
                    sp--;
                } else {
                    goto binary_arith_slow;
                }
            }
            BREAK;
        CASE(OP_mul):
            {
                JSValue op1, op2;
                double d;
                op1 = sp[-2];
                op2 = sp[-1];
                if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                    int32_t v1, v2;
                    int64_t r;
                    v1 = JS_VALUE_GET_INT(op1);
                    v2 = JS_VALUE_GET_INT(op2);
                    r = (int64_t)v1 * v2;
                    if (unlikely((int)r != r)) {
                        d = (double)r;
                        goto mul_fp_res;
                    }
                    /* need to test zero case for -0 result */
                    if (unlikely(r == 0 && (v1 | v2) < 0)) {
                        d = -0.0;
                        goto mul_fp_res;
                    }
                    sp[-2] = js_int32(r);
                    sp--;
                } else if (JS_VALUE_IS_BOTH_FLOAT(op1, op2)) {
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    d = JS_VALUE_GET_FLOAT64(op1) * JS_VALUE_GET_FLOAT64(op2);
                    JS_X87_FPCW_RESTORE(fpcw);
                mul_fp_res:
                    sp[-2] = js_float64(d);
                    sp--;
                } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                           JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                    /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                    double d1, d2;
                    if (!js_arith_to_float64(op1, &d1) ||
                        !js_arith_to_float64(op2, &d2))
                        goto binary_arith_slow;
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    d = d1 * d2;
                    JS_X87_FPCW_RESTORE(fpcw);
                    goto mul_fp_res;
                } else {
                    goto binary_arith_slow;
                }
            }
            BREAK;
        CASE(OP_div):
            {
                JSValue op1, op2;
                op1 = sp[-2];
                op2 = sp[-1];
                if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                    int v1, v2;
                    v1 = JS_VALUE_GET_INT(op1);
                    v2 = JS_VALUE_GET_INT(op2);
                    sp[-2] = js_number((double)v1 / (double)v2);
                    sp--;
                } else if (JS_VALUE_IS_BOTH_FLOAT(op1, op2)) {
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    sp[-2] = js_number(JS_VALUE_GET_FLOAT64(op1) /
                                       JS_VALUE_GET_FLOAT64(op2));
                    JS_X87_FPCW_RESTORE(fpcw);
                    sp--;
                } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op1)) ||
                           JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(op2))) {
                    /* mixed int/float; the BOTH_FLOAT fast path above is unchanged */
                    double d1, d2;
                    if (!js_arith_to_float64(op1, &d1) ||
                        !js_arith_to_float64(op2, &d2))
                        goto binary_arith_slow;
                    JS_X87_FPCW_SAVE_AND_ADJUST(fpcw);
                    sp[-2] = js_number(d1 / d2);
                    JS_X87_FPCW_RESTORE(fpcw);
                    sp--;
                } else {
                    goto binary_arith_slow;
                }
            }
            BREAK;
        CASE(OP_mod):
            {
                JSValue op1, op2;
                op1 = sp[-2];
                op2 = sp[-1];
                if (likely(JS_VALUE_IS_BOTH_INT(op1, op2))) {
                    int v1, v2, r;
                    v1 = JS_VALUE_GET_INT(op1);
                    v2 = JS_VALUE_GET_INT(op2);
                    /* We must avoid v2 = 0, v1 = INT32_MIN and v2 =
                       -1 and the cases where the result is -0. */
                    if (unlikely(v1 < 0 || v2 <= 0))
                        goto binary_arith_slow;
                    r = v1 % v2;
                    sp[-2] = js_int32(r);
                    sp--;
                } else {
                    goto binary_arith_slow;
                }
            }
            BREAK;
        CASE(OP_pow):
        binary_arith_slow:
            sf->cur_pc = pc;
            if (js_binary_arith_slow(ctx, sp, opcode))
                goto exception;
            sp--;
            BREAK;

        CASE(OP_await):
            ret_val = js_int32(FUNC_RET_AWAIT);
            goto done_generator;
        CASE(OP_yield):
            ret_val = js_int32(FUNC_RET_YIELD);
            goto done_generator;
        CASE(OP_yield_star):
        CASE(OP_async_yield_star):
            ret_val = js_int32(FUNC_RET_YIELD_STAR);
            goto done_generator;
        CASE(OP_return_async):
        CASE(OP_initial_yield):
            ret_val = JS_UNDEFINED;
            goto done_generator;

        CASE(OP_is_undefined_or_null):
            if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_UNDEFINED ||
                JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_NULL) {
                goto set_true;
            } else {
                goto free_and_set_false;
            }
        CASE(OP_is_undefined):
            if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_UNDEFINED) {
                goto set_true;
            } else {
                goto free_and_set_false;
            }
        CASE(OP_is_null):
            if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_NULL) {
                goto set_true;
            } else {
                goto free_and_set_false;
            }
            /* XXX: could merge to a single opcode */
        CASE(OP_typeof_is_undefined):
            /* different from OP_is_undefined because of isHTMLDDA */
            if (js_operator_typeof(ctx, sp[-1]) == JS_ATOM_undefined) {
                goto free_and_set_true;
            } else {
                goto free_and_set_false;
            }
        CASE(OP_typeof_is_function):
            if (js_operator_typeof(ctx, sp[-1]) == JS_ATOM_function) {
                goto free_and_set_true;
            } else {
                goto free_and_set_false;
            }
        free_and_set_true:
            jsop_free(ctx, sp[-1]);
        set_true:
            sp[-1] = JS_TRUE;
            BREAK;
        free_and_set_false:
            jsop_free(ctx, sp[-1]);
            sp[-1] = JS_FALSE;
            BREAK;
        CASE(OP_invalid):
        DEFAULT:
            JS_ThrowInternalError(ctx, "invalid opcode: pc=%u opcode=0x%02x",
                                  (int)(pc - b->byte_code_buf - 1), opcode);
            goto exception;
        }
    }
 exception:
    if (unlikely(rt->lhs_frame == sf))
        rt->lhs_frame = NULL;
    if (needs_backtrace(rt->current_exception)
    || JS_IsUndefined(ctx->error_back_trace)) {
        sf->cur_pc = pc;
        build_backtrace(ctx, rt->current_exception, JS_UNDEFINED,
                        NULL, 0, 0, 0);
    }
    if (!JS_IsUncatchableError(rt->current_exception)) {
        while (sp > stack_buf) {
            JSValue val = *--sp;
            jsop_free(ctx, val);
            if (JS_VALUE_GET_TAG(val) == JS_TAG_CATCH_OFFSET) {
                int pos = JS_VALUE_GET_INT(val);
                if (pos == 0) {
                    /* enumerator: close it with a throw */
                    jsop_free(ctx, sp[-1]); /* drop the next method */
                    sp--;
                    JS_IteratorClose(ctx, sp[-1], true);
                } else {
                    *sp++ = rt->current_exception;
                    rt->current_exception = JS_UNINITIALIZED;
                    JS_FreeValueRT(rt, ctx->error_back_trace);
                    ctx->error_back_trace = JS_UNDEFINED;
                    pc = b->byte_code_buf + pos;
                    sf->is_strict_mode = b->is_strict_mode;
                    BREAK;
                }
            }
        }
    }
    ret_val = JS_EXCEPTION;
    /* the local variables are freed by the caller in the generator
       case. Hence the label 'done' should never be reached in a
       generator function. */
    if (b->func_kind != JS_FUNC_NORMAL) {
    done_generator:
        sf->cur_pc = pc;
        sf->cur_sp = sp;
    } else {
    done:
        if (unlikely(sf->var_ref_count != 0)) {
            /* variable references reference the stack: must close them */
            close_var_refs(rt, sf);
        }
        /* free the local variables and stack */
        for(pval = local_buf; pval < sp; pval++) {
            jsop_free(ctx, *pval);
        }
    }
    rt->current_stack_frame = sf->prev_frame;
    return ret_val;
}

static const JSOpHandler js_op_table[256] = {
    [0 ... 255] = js_op_step,
    [OP_call_constructor] = jsop_call_constructor,
    [OP_array_from] = jsop_array_from,
    [OP_return] = jsop_return,
    [OP_return_undef] = jsop_return_undef,
    [OP_check_ctor_return] = jsop_check_ctor_return,
    [OP_check_ctor] = jsop_check_ctor,
    [OP_sub] = jsop_sub,
    [OP_mul] = jsop_mul,
    [OP_div] = jsop_div,
    [OP_mod] = jsop_mod,
    [OP_is_undefined_or_null] = jsop_is_undefined_or_null,
    [OP_is_undefined] = jsop_is_undefined,
    [OP_is_null] = jsop_is_null,
    [OP_typeof_is_undefined] = jsop_typeof_is_undefined,
    [OP_typeof_is_function] = jsop_typeof_is_function,
    [OP_call] = jsop_call,
    [OP_call0] = jsop_call,
    [OP_call1] = jsop_call,
    [OP_call2] = jsop_call,
    [OP_call3] = jsop_call,
    [OP_call_method] = jsop_call_method,
    [OP_push_i32] = jsop_push_i32,
    [OP_push_bigint_i32] = jsop_push_bigint_i32,
    [OP_push_const] = jsop_push_const,
    [OP_push_minus1] = jsop_push_minus1,
    [OP_push_0] = jsop_push_minus1,
    [OP_push_1] = jsop_push_minus1,
    [OP_push_2] = jsop_push_minus1,
    [OP_push_3] = jsop_push_minus1,
    [OP_push_4] = jsop_push_minus1,
    [OP_push_5] = jsop_push_minus1,
    [OP_push_6] = jsop_push_minus1,
    [OP_push_7] = jsop_push_minus1,
    [OP_push_i8] = jsop_push_i8,
    [OP_push_i16] = jsop_push_i16,
    [OP_push_const8] = jsop_push_const8,
    [OP_fclosure8] = jsop_fclosure8,
    [OP_push_empty_string] = jsop_push_empty_string,
    [OP_get_length] = jsop_get_length,
    [OP_push_atom_value] = jsop_push_atom_value,
    [OP_undefined] = jsop_undefined,
    [OP_null] = jsop_null,
    [OP_push_this] = jsop_push_this,
    [OP_push_false] = jsop_push_false,
    [OP_push_true] = jsop_push_true,
    [OP_object] = jsop_object,
    [OP_special_object] = jsop_special_object,
    [OP_rest] = jsop_rest,
    [OP_drop] = jsop_drop,
    [OP_nip] = jsop_nip,
    [OP_nip1] = jsop_nip1,
    [OP_dup] = jsop_dup,
    [OP_dup2] = jsop_dup2,
    [OP_dup3] = jsop_dup3,
    [OP_dup1] = jsop_dup1,
    [OP_insert2] = jsop_insert2,
    [OP_insert3] = jsop_insert3,
    [OP_insert4] = jsop_insert4,
    [OP_perm3] = jsop_perm3,
    [OP_rot3l] = jsop_rot3l,
    [OP_rot4l] = jsop_rot4l,
    [OP_rot5l] = jsop_rot5l,
    [OP_rot3r] = jsop_rot3r,
    [OP_perm4] = jsop_perm4,
    [OP_perm5] = jsop_perm5,
    [OP_swap] = jsop_swap,
    [OP_swap2] = jsop_swap2,
    [OP_fclosure] = jsop_fclosure,
    [OP_apply_arguments] = jsop_apply_arguments,
    [OP_check_brand] = jsop_check_brand,
    [OP_add_brand] = jsop_add_brand,
    [OP_throw] = jsop_throw,
    [OP_throw_error] = jsop_throw_error,
    [OP_apply_eval] = jsop_apply_eval,
    [OP_regexp] = jsop_regexp,
    [OP_get_super] = jsop_get_super,
    [OP_import] = jsop_import,
    [OP_get_var_undef] = jsop_get_var_undef,
    [OP_get_var] = jsop_get_var_undef,
    [OP_put_var] = jsop_put_var,
    [OP_put_var_init] = jsop_put_var,
    [OP_check_define_var] = jsop_check_define_var,
    [OP_define_var] = jsop_define_var,
    [OP_define_func] = jsop_define_func,
    [OP_get_loc] = jsop_get_loc,
    [OP_put_loc] = jsop_put_loc,
    [OP_set_loc] = jsop_set_loc,
    [OP_get_arg] = jsop_get_arg,
    [OP_put_arg] = jsop_put_arg,
    [OP_set_arg] = jsop_set_arg,
    [OP_get_loc8] = jsop_get_loc8,
    [OP_put_loc8] = jsop_put_loc8,
    [OP_set_loc8] = jsop_set_loc8,
    [OP_get_loc0_loc1] = jsop_get_loc0_loc1,
    [OP_get_loc0] = jsop_get_loc0,
    [OP_get_loc1] = jsop_get_loc1,
    [OP_get_loc2] = jsop_get_loc2,
    [OP_get_loc3] = jsop_get_loc3,
    [OP_put_loc0] = jsop_put_loc0,
    [OP_put_loc1] = jsop_put_loc1,
    [OP_put_loc2] = jsop_put_loc2,
    [OP_put_loc3] = jsop_put_loc3,
    [OP_set_loc0] = jsop_set_loc0,
    [OP_set_loc1] = jsop_set_loc1,
    [OP_set_loc2] = jsop_set_loc2,
    [OP_set_loc3] = jsop_set_loc3,
    [OP_get_arg0] = jsop_get_arg0,
    [OP_get_arg1] = jsop_get_arg1,
    [OP_get_arg2] = jsop_get_arg2,
    [OP_get_arg3] = jsop_get_arg3,
    [OP_put_arg0] = jsop_put_arg0,
    [OP_put_arg1] = jsop_put_arg1,
    [OP_put_arg2] = jsop_put_arg2,
    [OP_put_arg3] = jsop_put_arg3,
    [OP_set_arg0] = jsop_set_arg0,
    [OP_set_arg1] = jsop_set_arg1,
    [OP_set_arg2] = jsop_set_arg2,
    [OP_set_arg3] = jsop_set_arg3,
    [OP_get_var_ref0] = jsop_get_var_ref0,
    [OP_get_var_ref1] = jsop_get_var_ref1,
    [OP_get_var_ref2] = jsop_get_var_ref2,
    [OP_get_var_ref3] = jsop_get_var_ref3,
    [OP_put_var_ref0] = jsop_put_var_ref0,
    [OP_put_var_ref1] = jsop_put_var_ref1,
    [OP_put_var_ref2] = jsop_put_var_ref2,
    [OP_put_var_ref3] = jsop_put_var_ref3,
    [OP_set_var_ref0] = jsop_set_var_ref0,
    [OP_set_var_ref1] = jsop_set_var_ref1,
    [OP_set_var_ref2] = jsop_set_var_ref2,
    [OP_set_var_ref3] = jsop_set_var_ref3,
    [OP_get_var_ref] = jsop_get_var_ref,
    [OP_put_var_ref] = jsop_put_var_ref,
    [OP_set_var_ref] = jsop_set_var_ref,
    [OP_get_var_ref_check] = jsop_get_var_ref_check,
    [OP_put_var_ref_check] = jsop_put_var_ref_check,
    [OP_put_var_ref_check_init] = jsop_put_var_ref_check_init,
    [OP_set_loc_uninitialized] = jsop_set_loc_uninitialized,
    [OP_get_loc_check] = jsop_get_loc_check,
    [OP_put_loc_check] = jsop_put_loc_check,
    [OP_put_loc_check_init] = jsop_put_loc_check_init,
    [OP_close_loc] = jsop_close_loc,
    [OP_make_loc_ref] = jsop_make_loc_ref,
    [OP_make_arg_ref] = jsop_make_loc_ref,
    [OP_make_var_ref_ref] = jsop_make_loc_ref,
    [OP_make_var_ref] = jsop_make_var_ref,
    [OP_goto] = jsop_goto,
    [OP_goto16] = jsop_goto16,
    [OP_goto8] = jsop_goto8,
    [OP_if_true] = jsop_if_true,
    [OP_if_false] = jsop_if_false,
    [OP_if_true8] = jsop_if_true8,
    [OP_cmp_if_false8] = jsop_cmp_if_false8,
    [OP_if_false8] = jsop_if_false8,
    [OP_catch] = jsop_catch,
    [OP_gosub] = jsop_gosub,
    [OP_ret] = jsop_ret,
    [OP_for_in_start] = jsop_for_in_start,
    [OP_for_in_next] = jsop_for_in_next,
    [OP_for_of_start] = jsop_for_of_start,
    [OP_for_of_next] = jsop_for_of_next,
    [OP_for_await_of_start] = jsop_for_await_of_start,
    [OP_iterator_get_value_done] = jsop_iterator_get_value_done,
    [OP_check_object] = jsop_check_object,
    [OP_iterator_close] = jsop_iterator_close,
    [OP_nip_catch] = jsop_nip_catch,
    [OP_using_dispose_init] = jsop_using_dispose_init,
    [OP_using_dispose] = jsop_using_dispose,
    [OP_using_dispose_async] = jsop_using_dispose_async,
    [OP_using_dispose_merge] = jsop_using_dispose_merge,
    [OP_using_dispose_end] = jsop_using_dispose_end,
    [OP_using_check] = jsop_using_check,
    [OP_iterator_next] = jsop_iterator_next,
    [OP_iterator_call] = jsop_iterator_call,
    [OP_lnot] = jsop_lnot,
    [OP_get_field] = jsop_get_field,
    [OP_get_loc_field] = jsop_get_loc_field,
    [OP_get_arg_field] = jsop_get_loc_field,
    [OP_get_field2] = jsop_get_field2,
    [OP_put_field] = jsop_put_field,
    [OP_private_symbol] = jsop_private_symbol,
    [OP_get_private_field] = jsop_get_private_field,
    [OP_put_private_field] = jsop_put_private_field,
    [OP_define_private_field] = jsop_define_private_field,
    [OP_define_field] = jsop_define_field,
    [OP_set_name] = jsop_set_name,
    [OP_set_name_computed] = jsop_set_name_computed,
    [OP_set_proto] = jsop_set_proto,
    [OP_set_home_object] = jsop_set_home_object,
    [OP_define_method] = jsop_define_method,
    [OP_define_method_computed] = jsop_define_method,
    [OP_define_class] = jsop_define_class,
    [OP_define_class_computed] = jsop_define_class,
    [OP_get_array_el] = jsop_get_array_el,
    [OP_get_array_el2] = jsop_get_array_el2,
    [OP_get_ref_value] = jsop_get_ref_value,
    [OP_get_super_value] = jsop_get_super_value,
    [OP_put_array_el] = jsop_put_array_el,
    [OP_put_ref_value] = jsop_put_ref_value,
    [OP_put_super_value] = jsop_put_super_value,
    [OP_define_array_el] = jsop_define_array_el,
    [OP_append] = jsop_append,
    [OP_copy_data_properties] = jsop_copy_data_properties,
    [OP_add] = jsop_add,
    [OP_add_loc] = jsop_add_loc,
    [OP_plus] = jsop_plus,
    [OP_neg] = jsop_neg,
    [OP_inc] = jsop_inc,
    [OP_dec] = jsop_dec,
    [OP_post_inc] = jsop_post_inc,
    [OP_post_dec] = jsop_post_dec,
    [OP_inc_loc] = jsop_inc_loc,
    [OP_dec_loc] = jsop_dec_loc,
    [OP_not] = jsop_not,
    [OP_shl] = jsop_shl,
    [OP_shr] = jsop_shr,
    [OP_sar] = jsop_sar,
    [OP_and] = jsop_and,
    [OP_or] = jsop_or,
    [OP_xor] = jsop_xor,
    [OP_lt] = jsop_lt,
    [OP_lte] = jsop_lte,
    [OP_gt] = jsop_gt,
    [OP_gte] = jsop_gte,
    [OP_eq] = jsop_eq,
    [OP_neq] = jsop_neq,
    [OP_strict_eq] = jsop_strict_eq,
    [OP_strict_neq] = jsop_strict_neq,
    [OP_in] = jsop_in,
    [OP_private_in] = jsop_private_in,
    [OP_instanceof] = jsop_instanceof,
    [OP_typeof] = jsop_typeof,
    [OP_delete] = jsop_delete,
    [OP_delete_var] = jsop_delete_var,
    [OP_to_object] = jsop_to_object,
    [OP_to_propkey] = jsop_to_propkey,
    [OP_to_propkey2] = jsop_to_propkey2,
    [OP_with_get_var] = jsop_with_get_var,
    [OP_with_put_var] = jsop_with_get_var,
    [OP_with_delete_var] = jsop_with_get_var,
    [OP_with_make_ref] = jsop_with_get_var,
    [OP_with_get_ref] = jsop_with_get_var,
    [OP_with_get_ref_undef] = jsop_with_get_var,
    [OP_nop] = jsop_nop,
};


