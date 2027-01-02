/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. Built only with WIRCH_JIT
 * (zig build -Djit=true).
 *
 * The JIT: hot functions of bytecode become machine code through MIR
 * (https://github.com/vnmakarov/mir, MIT license).
 *
 * How it works. The translator walks the bytecode of a function once and writes
 * one MIR function for it. The operand stack and the local variables stay where
 * the interpreter keeps them, in the frame that js_call_frame() set up: the
 * depth of the stack is known at each instruction, so every stack slot is a
 * fixed address. Each instruction becomes either its fast path in MIR (small
 * integers, booleans, locals, branches) or a bailout: the machine code stores
 * the stack pointer in the frame and returns the address of the instruction,
 * and the caller goes on in the interpreter from there, with the very same
 * frame. A fast path whose operands do not fit (a float, a string, an
 * overflow) bails out too, before it changes anything, so the interpreter runs
 * that instruction as it always does. The interpreter is therefore the only
 * slow path and the only place where an exception is thrown, a call is made
 * or a function returns; the JIT never has to repeat its logic.
 *
 * The machine code is entered at the start of the function (after a few calls)
 * and at the head of a loop (on-stack replacement), from jsop_poll(), which
 * the branches of the interpreter reach every JS_INTERRUPT_COUNTER_INIT
 * branches. The backward branches of the machine code count down the same
 * counter and bail out when it runs out, so that the interpreter polls the
 * interrupt handler as before and then enters the machine code again.
 *
 * It is off by default, at run time too: WIRCH_JIT=1 in the environment turns
 * it on (WIRCH_JIT=all compiles every function at its first call, for the test
 * suites). The code is written with MIR's own allocator, which never leaves a
 * page writable and executable at once where the system enforces that.
 */

/* MIR's headers name malloc, free and realloc, which the engine forbids itself */
#pragma push_macro("malloc")
#pragma push_macro("free")
#pragma push_macro("realloc")
#undef malloc
#undef free
#undef realloc
#include <setjmp.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#if defined(_WIN32)
#include <windows.h>
#elif !(defined(__APPLE__) && defined(__aarch64__))
#include <sys/mman.h>
#endif
#include "mir.h"
#include "mir-gen.h"
#pragma pop_macro("realloc")
#pragma pop_macro("free")
#pragma pop_macro("malloc")

/* calls before a function is compiled, unless WIRCH_JIT=all */
#define JS_JIT_CALLS 32

/* functions compiled into one MIR context, which MIR frees only as a whole: a
   context is freed once no function of it is alive, so the code of functions
   that die (an eval, a closure made in a loop) does not pile up */
#define JS_JIT_ARENA_FUNCS 64

typedef struct JSJitArena {
    MIR_context_t mir;
    int live; /* functions of it still alive */
    int compiled; /* functions compiled into it so far */
    struct JSJitArena *next; /* in the list of full arenas */
} JSJitArena;

typedef struct JSJitCode {
    /* returns the instruction where the interpreter goes on, after storing the
       stack pointer for it in f->jit_sp */
    uint8_t *(*fn)(JSContext *ctx, JSInterpFrame *f, JSValue *var_buf, int64_t entry);
    int entry_count;
    uint32_t *entry_pc; /* the offset of each entry; entry 0 is the start */
    uint16_t *entry_level; /* the depth of the stack there */
    JSJitArena *arena;
    struct JSJitCode *older; /* code that this one replaced, which may still be running */
    int level; /* MIR's optimization level it was made at */
} JSJitCode;

/* calls of a function after its first compile that make it hot: compiled again at
   MIR's level 2, which takes longer and makes better code */
#define JS_JIT_HOT_CALLS 2000

#define JS_JIT_RECOMPILE_CHANGES 2
#define JS_JIT_RECOMPILES 3

typedef struct JSJitState {
    JSJitArena *cur; /* where the next function goes */
    JSJitArena *full; /* full arenas with functions still alive */
    /* MIR reports its errors with a call that does not return: to the jmp_buf of the
       function that calls MIR, on its own stack (Windows' setjmp stores registers that
       need 16-byte alignment, which js_malloc() does not give) */
    jmp_buf *error;
    char message[256];
    int level; /* MIR's optimization level of the arenas; the next compile's in next_level */
    int next_level;
    int module_count;
    MIR_item_t proto_dup, proto_free, proto_poll, import_dup, import_free, import_poll;
    MIR_item_t proto_bool, import_bool, import_free_zero;
    MIR_item_t proto_ff, proto_fff; /* double (double) and double (double, double): Math's C functions */
    MIR_item_t proto_h[7], import_h[16]; /* the helpers, by number of arguments and by number */
} JSJitState;

static JSJitState *js_jit_now; /* MIR's error handler gets no context */
static int js_jit_debug; /* WIRCH_JIT_DEBUG: a line on stderr for each compile */
static uint32_t js_jit_exits[256]; /* with WIRCH_JIT_DEBUG: where the machine code hands over, by opcode */
static uint32_t js_jit_generic[256]; /* with WIRCH_JIT_DEBUG: the instructions done by js_jit_op_generic */

static void js_jit_find_htmldda(void);
static void js_jit_free_arena(JSRuntime *rt, JSJitState *j, JSJitArena *a);

/* ---- the memory of the machine code: never writable and executable at once (W^X) ----

   MIR writes code only between a protect to PROT_WRITE_EXEC and one back to
   PROT_READ_EXEC (_MIR_set_code). Its own allocator makes the pages writable and
   executable for that time; this one makes them only readable and writable, then
   only readable and executable. A runtime runs on one thread, and while MIR writes
   no machine code of that runtime runs: code that called into the compiler waits
   in C until the pages are executable again. On Apple's ARM processors MIR's own
   allocator already switches each thread between writing and running (MAP_JIT). */
#if defined(__APPLE__) && defined(__aarch64__)
static MIR_code_alloc_t js_jit_code_alloc(void)
{
    return NULL;
}
#else
#if defined(_WIN32)
static void *js_jit_mem_map(size_t len, void *opaque)
{
    return VirtualAlloc(NULL, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

static int js_jit_mem_unmap(void *addr, size_t len, void *opaque)
{
    return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
}

static int js_jit_mem_protect(void *addr, size_t len, MIR_mem_protect_t prot, void *opaque)
{
    DWORD old;
    return VirtualProtect(addr, len, prot == PROT_WRITE_EXEC ? PAGE_READWRITE : PAGE_EXECUTE_READ, &old) ? 0 : -1;
}
#else
static void *js_jit_mem_map(size_t len, void *opaque)
{
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == (void *)-1 ? NULL : p;
}

static int js_jit_mem_unmap(void *addr, size_t len, void *opaque)
{
    return munmap(addr, len);
}

static int js_jit_mem_protect(void *addr, size_t len, MIR_mem_protect_t prot, void *opaque)
{
    return mprotect(addr, len, prot == PROT_WRITE_EXEC ? PROT_READ | PROT_WRITE : PROT_READ | PROT_EXEC);
}
#endif

static struct MIR_code_alloc js_jit_code_alloc_wx = {
    .mem_map = js_jit_mem_map,
    .mem_unmap = js_jit_mem_unmap,
    .mem_protect = js_jit_mem_protect,
    .user_data = NULL,
};

static MIR_code_alloc_t js_jit_code_alloc(void)
{
    return &js_jit_code_alloc_wx;
}
#endif
static int js_jit_free_inline = 1; /* WIRCH_JIT_FREE=call frees through a call, to compare */

static void js_jit_count_exit(const uint8_t *pc)
{
    if (unlikely(js_jit_debug))
        js_jit_exits[*pc]++;
}

static void MIR_NO_RETURN js_jit_error(MIR_error_type_t type, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(js_jit_now->message, sizeof(js_jit_now->message), format, ap);
    va_end(ap);
    longjmp(*js_jit_now->error, 1);
}

/* the two calls that the machine code makes, for values with a reference count */
static void js_jit_dup(JSValue v)
{
    js_dup(v);
}

static void js_jit_free(JSContext *ctx, JSValue v)
{
    JS_FreeValue(ctx, v);
}

/* a value whose count the machine code took down to zero */
static void js_jit_free_zero(JSContext *ctx, JSValue v)
{
    js_free_value_rt(ctx->rt, v);
}

/* where the machine code goes on with a return after a tail call */
static const uint8_t js_jit_return_op = OP_return;

/* the interrupt poll of the backward branches: 1 with an exception pending, 2 when
   the type feedback changed under the code of the running function, which then
   goes back to the interpreter at the head of the loop: the interpreter polls at
   once (interrupt_counter 1) and comes into new code from jsop_jit_osr(), so that
   a long loop in a single call does not stay on the generic paths */
static int64_t js_jit_poll(JSContext *ctx)
{
    JSStackFrame *sf;
    JSObject *p;
    JSFunctionBytecode *b;

    if (__js_poll_interrupts(ctx))
        return 1;
    sf = ctx->rt->current_stack_frame;
    if (!sf || JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT)
        return 0;
    p = JS_VALUE_GET_OBJ(sf->cur_func);
    if (p->class_id != JS_CLASS_BYTECODE_FUNCTION)
        return 0;
    b = p->u.func.function_bytecode;
    if (b->jit_changes && b->jit_recompiles < JS_JIT_RECOMPILES &&
        (uintptr_t)b->jit > 1 && b->func_kind == JS_FUNC_NORMAL) {
        ctx->interrupt_counter = 1;
        return 2;
    }
    return 0;
}


/* ---- the instructions that the machine code calls C for ----

   Each one does what the interpreter's handler of that instruction does, with
   the same stack: sp is the stack pointer before the instruction and pc the
   address just after its operands, where the inline caches of the site are
   found. It returns 0, or 1 after an exception, with f->jit_sp set where the
   handler would throw from; the machine code then gives the exception to the
   interpreter (js_op_step), which unwinds as it always does. */

static JSJitCode *js_jit_get(JSContext *ctx, JSFunctionBytecode *b);

/* a call from machine code of a function that has machine code too: the frame of
   js_call_frame() without its other cases, and straight into the callee's code */
static JSValue js_jit_call_direct2(JSContext *caller_ctx, JSValueConst func_obj, JSValueConst this_obj,
                                   JSValueConst new_target, int argc, JSValueConst *argv,
                                   bool copy_argv, int flags);

static JSValue js_jit_call_direct(JSContext *caller_ctx, JSValueConst func_obj, JSValueConst this_obj,
                                  int argc, JSValueConst *argv, bool copy_argv)
{
    return js_jit_call_direct2(caller_ctx, func_obj, this_obj, JS_UNDEFINED, argc, argv, copy_argv, 0);
}

/* the same, for a constructor too (flags JS_CALL_FLAG_CONSTRUCTOR, with new_target) */
static JSValue js_jit_call_direct2(JSContext *caller_ctx, JSValueConst func_obj, JSValueConst this_obj,
                                   JSValueConst new_target, int argc, JSValueConst *argv,
                                   bool copy_argv, int flags)
{
    JSRuntime *rt = caller_ctx->rt;
    JSObject *p = JS_VALUE_GET_OBJ(func_obj);
    JSFunctionBytecode *b = p->u.func.function_bytecode;
    JSJitCode *c = b->jit;
    JSStackFrame sf_s, *sf = &sf_s;
    /* a new compile when the feedback changed or the function got hot (as js_jit_call()) */
    if (unlikely(b->jit_changes >= JS_JIT_RECOMPILE_CHANGES) ||
        (c->level < 2 && ++b->jit_calls >= JS_JIT_HOT_CALLS)) {
        c = js_jit_get(caller_ctx, b);
        if (!c)
            return JS_CallInternal(caller_ctx, func_obj, this_obj, new_target, argc, argv, flags);
    }
    JSInterpFrame fr;
    JSValue *local_buf, *var_buf, *stack_buf, *arg_buf;
    int arg_allocated_size, i;
    size_t alloca_size;
    JSContext *ctx;
    uint8_t *pc;

    if (js_poll_interrupts(caller_ctx))
        return JS_EXCEPTION;
    /* the arguments in place, as js_call_frame() takes a caller's stack, unless the
       caller keeps them (JS_CALL_FLAG_COPY_ARGV) */
    arg_allocated_size = copy_argv || argc < b->arg_count ? b->arg_count : 0;
    alloca_size = sizeof(JSValue) * (arg_allocated_size + b->var_count + b->stack_size) +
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
    local_buf = alloca(alloca_size);
    if (unlikely(arg_allocated_size)) {
        arg_buf = local_buf;
        int n = min_int(argc, b->arg_count);
        for (i = 0; i < n; i++)
            arg_buf[i] = js_dup(argv[i]);
        for (; i < b->arg_count; i++)
            arg_buf[i] = JS_UNDEFINED;
        sf->arg_count = b->arg_count;
    }
    var_buf = local_buf + arg_allocated_size;
    sf->var_buf = var_buf;
    sf->arg_buf = arg_buf;
    for (i = 0; i < b->var_count; i++)
        var_buf[i] = JS_UNDEFINED;
    stack_buf = var_buf + b->var_count;
    sf->var_refs = (JSVarRef **)(stack_buf + b->stack_size);
    sf->var_ref_count = b->var_ref_count;
    for (i = 0; i < b->var_ref_count; i++)
        sf->var_refs[i] = NULL;
    sf->cur_gc_obj = NULL;
    sf->cur_pc = NULL;
    sf->prev_frame = rt->current_stack_frame;
    rt->current_stack_frame = sf;
    ctx = b->realm;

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
    fr.var_refs = p->u.func.var_refs;
    fr.throwing = false;
    pc = c->fn(ctx, &fr, var_buf, 0);
    js_jit_count_exit(pc);
    if (unlikely(fr.throwing))
        return js_op_step(ctx, fr.jit_sp, pc, &fr, var_buf);
    if (likely(*pc == OP_return))
        return js_op_finish(ctx, fr.jit_sp - 1, &fr, fr.jit_sp[-1]);
    if (*pc == OP_return_undef)
        return js_op_finish(ctx, fr.jit_sp, &fr, JS_UNDEFINED);
    return js_op_table[*pc](ctx, fr.jit_sp, pc + 1, &fr, var_buf);
}

static int64_t js_jit_op_call(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                              int64_t argc, int64_t method)
{
    JSValue *argv = sp - argc, ret, fv = argv[-1];
    int i, first = method ? -2 : -1;

    f->sf->cur_pc = pc;
    if (JS_VALUE_GET_TAG(fv) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(fv)->class_id == JS_CLASS_BYTECODE_FUNCTION &&
        (uintptr_t)JS_VALUE_GET_OBJ(fv)->u.func.function_bytecode->jit > 1) {
        ret = js_jit_call_direct(ctx, fv, method ? argv[-2] : JS_UNDEFINED, argc, vc(argv), false);
        if (js_is_tail_call(ret))
            ret = js_do_tail_call(ctx);
    } else {
        ret = JS_CallInternal(ctx, fv, method ? argv[-2] : JS_UNDEFINED,
                              JS_UNDEFINED, argc, vc(argv), 0);
    }
    if (unlikely(JS_IsException(ret))) {
        f->jit_sp = sp;
        return 1;
    }
    for (i = first; i < argc; i++)
        JS_FreeValue(ctx, argv[i]);
    argv[first] = ret;
    return 0;
}

/* get_field (keep 0) and get_field2 (keep 1) */
static int64_t js_jit_op_get_field(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                   int64_t keep)
{
    JSFunctionBytecode *b = f->b;
    JSAtom atom = get_u32(pc - 4);
    JSValue val, obj = sp[-1];
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        p = JS_VALUE_GET_OBJ(obj);
        prs = find_own_property_ic(ctx, b, pc, &pr, p, atom, true);
        for (;;) {
            if (prs) {
                if (unlikely(prs->flags & JS_PROP_TMASK))
                    goto slow_path;
                val = js_dup(pr->u.value);
                break;
            }
            if (unlikely(p->is_exotic)) {
                obj = JS_MKPTR(JS_TAG_OBJECT, p);
                goto slow_path;
            }
            p = p->shape->proto;
            if (!p) {
                val = JS_UNDEFINED;
                break;
            }
            prs = find_own_property(&pr, p, atom);
            if (prs && !(prs->flags & JS_PROP_TMASK))
                get_field_pic_record(ctx, b, pc, JS_VALUE_GET_OBJ(obj), p, prs);
        }
    } else {
    slow_path:
        f->sf->cur_pc = pc;
        val = JS_GetPropertyInternal(ctx, obj, atom, sp[-1], false);
        if (unlikely(JS_IsException(val))) {
            f->jit_sp = sp;
            return 1;
        }
    }
    if (keep) {
        sp[0] = val;
    } else {
        JS_FreeValue(ctx, sp[-1]);
        sp[-1] = val;
    }
    return 0;
}

static int64_t js_jit_op_put_field(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc)
{
    JSRuntime *rt = ctx->rt;
    JSFunctionBytecode *b = f->b;
    JSAtom atom = get_u32(pc - 4);
    JSValue obj = sp[-2];
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    int ret;

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSPropIC *e;
        p = JS_VALUE_GET_OBJ(obj);
        /* the machine code tried the properties that the site has seen: a cached
           addition first, since an entry with 'to' says the shape lacks the property */
        if (b->ic && (e = pic_get(b, pc - b->byte_code_buf)) &&
            (e = pic_find(e, p->shape)) && e->to &&
            e->epoch == rt->proto_epoch && p->extensible &&
            p->class_id == JS_CLASS_OBJECT &&
            pic_add(ctx, p, e, sp[-1])) {
            JS_FreeValue(ctx, obj);
            return 0;
        }
        prs = find_own_property_ic(ctx, b, pc, &pr, p, atom, false);
        if (!prs)
            goto slow_path;
        if (likely((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
            set_value(ctx, &pr->u.value, sp[-1]);
            JS_FreeValue(ctx, obj);
            return 0;
        }
    }
 slow_path:
    f->sf->cur_pc = pc;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_OBJECT)
        ret = put_field_slow(ctx, b, pc, obj, atom, sp[-1]);
    else
        ret = JS_SetPropertyInternal2(ctx, obj, atom, sp[-1], obj, JS_PROP_THROW_STRICT);
    JS_FreeValue(ctx, obj);
    if (unlikely(ret < 0)) {
        f->jit_sp = sp - 2;
        return 1;
    }
    return 0;
}

/* get_loc_field and get_arg_field: obj is the variable, which stays there */
static int64_t js_jit_op_get_loc_field(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                       JSValue obj)
{
    JSFunctionBytecode *b = f->b;
    JSAtom atom = get_u32(pc - 5);
    JSValue val;
    JSProperty *pr;
    JSShapeProperty *prs;

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        prs = find_own_property_ic(ctx, b, pc, &pr, JS_VALUE_GET_OBJ(obj), atom, true);
        if (likely(prs && !(prs->flags & JS_PROP_TMASK))) {
            sp[0] = js_dup(pr->u.value);
            return 0;
        }
    }
    f->sf->cur_pc = pc;
    val = get_field_fallback(ctx, b, pc, obj, atom);
    if (unlikely(JS_IsException(val))) {
        f->jit_sp = sp;
        return 1;
    }
    sp[0] = val;
    return 0;
}

/* get_var_undef (undef 0) and get_var (undef 1) */
static int64_t js_jit_op_get_var(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                 int64_t undef)
{
    JSFunctionBytecode *b = f->b;
    JSAtom atom = get_u32(pc - 4);
    JSValue val;

    f->sf->cur_pc = pc;
    if (likely(b->ic) && get_global_var_ic(ctx, b->ic + (pc - b->byte_code_buf), atom, &val)) {
        sp[0] = val;
        return 0;
    }
    val = JS_GetGlobalVar(ctx, atom, undef);
    if (unlikely(JS_IsException(val))) {
        f->jit_sp = sp;
        return 1;
    }
    sp[0] = val;
    get_global_var_ic_record(ctx, b, pc, atom);
    return 0;
}

/* put_var (init 0) and put_var_init (init 1) */
static int64_t js_jit_op_put_var(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                 int64_t init)
{
    JSRuntime *rt = ctx->rt;
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSAtom atom = get_u32(pc - 4);
    int ret;

    sf->cur_pc = pc;
    if (unlikely(rt->lhs_frame == sf) && rt->lhs_atom == atom && !init) {
        rt->lhs_frame = NULL;
        JS_ThrowReferenceErrorNotDefined(ctx, atom);
        f->jit_sp = sp;
        return 1;
    }
    ret = JS_SetGlobalVar(ctx, atom, sp[-1], init);
    if (unlikely(ret < 0)) {
        f->jit_sp = sp - 1;
        return 1;
    }
    if (!init)
        get_global_var_ic_record(ctx, b, pc, atom);
    return 0;
}


/* the other instructions that the machine code hands to C, by opcode, with the
   same rules; the operators are their slow paths, after the inline fast path
   of the small integers did not fit */
static int64_t js_jit_op_generic(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                 int64_t op)
{
    JSFunctionBytecode *b = f->b;
    JSStackFrame *sf = f->sf;
    JSValue val;
    int ret;

    if (unlikely(js_jit_debug))
        js_jit_generic[op & 255]++;
    /* the machine code goes on teaching the feedback what its fast paths miss */
    switch (op) {
    case OP_add: case OP_sub: case OP_mul: case OP_div:
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
    case OP_eq: case OP_neq: case OP_strict_eq: case OP_strict_neq:
        js_jit_note_num(ctx->rt, b, pc, sp[-2], sp[-1]);
        break;
    default:
        break;
    }
    switch (op) {
    case OP_add:
        sf->cur_pc = pc;
        if (js_add_slow(ctx, sp))
            goto exception;
        return 0;
    case OP_sub: case OP_mul: case OP_div: case OP_mod: case OP_pow:
        sf->cur_pc = pc;
        if (js_binary_arith_slow(ctx, sp, op))
            goto exception;
        return 0;
    case OP_and: case OP_or: case OP_xor: case OP_shl: case OP_sar:
        sf->cur_pc = pc;
        if (js_binary_logic_slow(ctx, sp, op))
            goto exception;
        return 0;
    case OP_shr:
        sf->cur_pc = pc;
        if (js_shr_slow(ctx, sp))
            goto exception;
        return 0;
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
        sf->cur_pc = pc;
        if (js_relational_slow(ctx, sp, op))
            goto exception;
        return 0;
    case OP_eq: case OP_neq:
        sf->cur_pc = pc;
        if (js_eq_slow(ctx, sp, op == OP_neq))
            goto exception;
        return 0;
    case OP_strict_eq: case OP_strict_neq:
        sf->cur_pc = pc;
        if (js_strict_eq_slow(ctx, sp, op == OP_strict_neq))
            goto exception;
        return 0;
    case OP_neg: case OP_plus: case OP_inc: case OP_dec:
        sf->cur_pc = pc;
        if (js_unary_arith_slow(ctx, sp, op))
            goto exception;
        return 0;
    case OP_not:
        sf->cur_pc = pc;
        if (js_not_slow(ctx, sp))
            goto exception;
        return 0;
    case OP_lnot: {
        JSValue op1 = sp[-1];
        int res;
        if ((uint32_t)JS_VALUE_GET_TAG(op1) <= JS_TAG_UNDEFINED)
            res = JS_VALUE_GET_INT(op1) != 0;
        else
            res = JS_ToBoolFree(ctx, op1);
        sp[-1] = js_bool(!res);
        return 0;
    }
    case OP_instanceof: {
        /* x instanceof F, for an ordinary function F whose prototype is
           Function.prototype and that has no @@hasInstance of its own: the method
           is then Function.prototype[@@hasInstance], which cannot be changed (not
           writable, not configurable), so its steps (OrdinaryHasInstance) are done
           here without the two lookups and the call */
        JSValue fv = sp[-1], v = sp[-2];
        if (JS_VALUE_GET_TAG(fv) == JS_TAG_OBJECT) {
            JSObject *fp = JS_VALUE_GET_OBJ(fv), *proto, *q;
            JSProperty *pr;
            JSShapeProperty *prs;
            if (fp->class_id == JS_CLASS_BYTECODE_FUNCTION &&
                fp->shape->proto == JS_VALUE_GET_OBJ(ctx->function_proto) &&
                !find_own_property(&pr, fp, JS_ATOM_Symbol_hasInstance) &&
                (prs = find_own_property(&pr, fp, JS_ATOM_prototype)) &&
                !(prs->flags & JS_PROP_TMASK) &&
                JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT) {
                int res = 0;
                proto = JS_VALUE_GET_OBJ(pr->u.value);
                if (JS_VALUE_GET_TAG(v) == JS_TAG_OBJECT) {
                    for (q = JS_VALUE_GET_OBJ(v)->shape->proto; q; q = q->shape->proto) {
                        if (q == proto) {
                            res = 1;
                            break;
                        }
                    }
                    /* a proxy on the way (its own shape has no prototype): the slow path */
                    if (!res) {
                        for (q = JS_VALUE_GET_OBJ(v); q->shape->proto; q = q->shape->proto)
                            ;
                        if (q->class_id == JS_CLASS_PROXY)
                            goto instanceof_slow;
                    }
                }
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, fv);
                sp[-2] = js_bool(res);
                return 0;
            }
        }
    instanceof_slow:
        sf->cur_pc = pc;
        if (js_operator_instanceof(ctx, sp))
            goto exception;
        return 0;
    }
    case OP_typeof: {
        JSValue op1 = sp[-1];
        JSAtom atom = js_operator_typeof(ctx, op1);
        JS_FreeValue(ctx, op1);
        sp[-1] = JS_AtomToString(ctx, atom);
        return 0;
    }
    case OP_is_null:
    case OP_is_undefined:
    case OP_is_undefined_or_null: {
        int tag = JS_VALUE_GET_TAG(sp[-1]);
        int res = op == OP_is_null ? tag == JS_TAG_NULL : op == OP_is_undefined ? tag == JS_TAG_UNDEFINED :
            (tag == JS_TAG_NULL || tag == JS_TAG_UNDEFINED);
        JS_FreeValue(ctx, sp[-1]);
        sp[-1] = js_bool(res);
        return 0;
    }
    case OP_object:
        sp[0] = JS_NewObject(ctx);
        if (unlikely(JS_IsException(sp[0])))
            goto exception;
        return 0;
    case OP_get_length: {
        JSValue obj = sp[-1];
        JSObject *p;
        JSProperty *pr;
        JSShapeProperty *prs;
        if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
            p = JS_VALUE_GET_OBJ(obj);
            for (;;) {
                prs = find_own_property(&pr, p, JS_ATOM_length);
                if (prs) {
                    if (unlikely(prs->flags & JS_PROP_TMASK))
                        goto length_slow;
                    val = js_dup(pr->u.value);
                    break;
                }
                if (unlikely(p->is_exotic)) {
                    obj = JS_MKPTR(JS_TAG_OBJECT, p);
                    goto length_slow;
                }
                p = p->shape->proto;
                if (!p) {
                    val = JS_UNDEFINED;
                    break;
                }
            }
        } else {
        length_slow:
            sf->cur_pc = pc;
            val = JS_GetPropertyInternal(ctx, obj, JS_ATOM_length, sp[-1], false);
            if (unlikely(JS_IsException(val)))
                goto exception;
        }
        JS_FreeValue(ctx, sp[-1]);
        sp[-1] = val;
        return 0;
    }
    case OP_get_array_el:
        if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_OBJECT &&
                   JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT)) {
            JSObject *p = JS_VALUE_GET_OBJ(sp[-2]);
            uint32_t idx = JS_VALUE_GET_INT(sp[-1]);
            if (likely(p->class_id == JS_CLASS_ARRAY && idx < p->u.array.count)) {
                val = js_dup(p->u.array.u.values[idx]);
                JS_FreeValue(ctx, sp[-2]);
                sp[-2] = val;
                return 0;
            }
            if (js_get_fast_array_element(ctx, p, idx, &val)) {
                JS_FreeValue(ctx, sp[-2]);
                sp[-2] = val;
                return 0;
            }
        }
        sf->cur_pc = pc;
        val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
        JS_FreeValue(ctx, sp[-2]);
        sp[-2] = val;
        if (unlikely(JS_IsException(val))) {
            f->jit_sp = sp - 1;
            return 1;
        }
        return 0;
    case OP_put_array_el: {
        uint32_t idx;
        JSObject *p;
        val = sp[-1];
        if (likely(JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_INT)) {
            idx = JS_VALUE_GET_INT(sp[-2]);
            if (likely(JS_VALUE_GET_TAG(sp[-3]) == JS_TAG_OBJECT)) {
                p = JS_VALUE_GET_OBJ(sp[-3]);
                if (likely(p->class_id == JS_CLASS_ARRAY && idx < (uint32_t)p->u.array.count)) {
                    set_value(ctx, &p->u.array.u.values[idx], val);
                    JS_FreeValue(ctx, sp[-3]);
                    return 0;
                }
                if (likely(p->class_id == JS_CLASS_ARRAY &&
                           idx == (uint32_t)p->u.array.count &&
                           p->fast_array && p->extensible &&
                           p->shape->proto == JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY]) &&
                           ctx->std_array_prototype)) {
                    if (likely(JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT)) {
                        uint32_t new_len = idx + 1;
                        uint32_t array_len = JS_VALUE_GET_INT(p->prop[0].u.value);
                        if (likely(new_len <= p->u.array.u1.size)) {
                            p->u.array.u.values[idx] = val;
                            p->u.array.count = new_len;
                            if (new_len > array_len)
                                p->prop[0].u.value = js_int32(new_len);
                            JS_FreeValue(ctx, sp[-3]);
                            return 0;
                        }
                    }
                }
            }
        }
        sf->cur_pc = pc;
        ret = JS_SetPropertyValue(ctx, sp[-3], sp[-2], sp[-1], JS_PROP_THROW_STRICT);
        JS_FreeValue(ctx, sp[-3]);
        if (unlikely(ret < 0)) {
            f->jit_sp = sp - 3;
            return 1;
        }
        return 0;
    }
    case OP_special_object: {
        int arg = pc[-1];
        switch (arg) {
        case OP_SPECIAL_OBJECT_ARGUMENTS:
            sp[0] = js_build_arguments(ctx, f->argc, f->argv);
            if (unlikely(JS_IsException(sp[0])))
                goto exception;
            return 0;
        case OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS:
            sp[0] = js_build_mapped_arguments(ctx, f->argc, f->argv, sf, min_int(f->argc, b->arg_count));
            if (unlikely(JS_IsException(sp[0])))
                goto exception;
            return 0;
        case OP_SPECIAL_OBJECT_THIS_FUNC:
            sp[0] = js_dup(sf->cur_func);
            return 0;
        case OP_SPECIAL_OBJECT_NEW_TARGET:
            sp[0] = js_dup(f->new_target);
            return 0;
        case OP_SPECIAL_OBJECT_HOME_OBJECT: {
            JSObject *p1 = JS_VALUE_GET_OBJ(sf->cur_func)->u.func.home_object;
            sp[0] = p1 ? js_dup(JS_MKPTR(JS_TAG_OBJECT, p1)) : JS_UNDEFINED;
            return 0;
        }
        default:
            abort(); /* the translator hands only these to C */
        }
    }
    case OP_apply_arguments: {
        /* as jsop_apply_arguments(): x.apply(y, arguments) without the object
           when apply is Function.prototype.apply */
        uint32_t v = get_u32(pc - 4);
        int idx = v & 0xffff, i, argc = f->argc;
        bool mapped = v >> 16;
        JSValue *var_buf = sf->var_buf, ret;
        JSValueConst *argv = f->argv;

        sf->cur_pc = pc;
        if (likely(JS_IsUndefined(var_buf[idx]) &&
                   JS_IsCFunction(ctx, sp[-2], (JSCFunction *)js_function_apply, 0) &&
                   JS_IsFunction(ctx, sp[-3])) &&
            (!mapped || f->arg_buf == argv || argc <= 16)) {
            JSValueConst *vals = argv;
            JSValue tmp[16];
            if (mapped && f->arg_buf != argv) {
                for (i = 0; i < argc; i++)
                    tmp[i] = i < b->arg_count ? f->arg_buf[i] : argv[i];
                vals = vc(tmp);
            }
            if (JS_VALUE_GET_OBJ(sp[-3])->class_id == JS_CLASS_BYTECODE_FUNCTION &&
                (uintptr_t)JS_VALUE_GET_OBJ(sp[-3])->u.func.function_bytecode->jit > 1) {
                /* straight into its machine code, with a copy of the arguments, which
                   stay this frame's */
                ret = js_jit_call_direct(ctx, sp[-3], sp[-1], argc, vals, true);
                if (js_is_tail_call(ret))
                    ret = js_do_tail_call(ctx);
            } else {
                ret = JS_Call(ctx, sp[-3], sp[-1], argc, vals);
            }
        } else {
            if (JS_IsUndefined(var_buf[idx])) {
                JSValue args;
                if (mapped)
                    args = js_build_mapped_arguments(ctx, argc, argv, sf, min_int(argc, b->arg_count));
                else
                    args = js_build_arguments(ctx, argc, argv);
                if (unlikely(JS_IsException(args)))
                    goto exception;
                var_buf[idx] = args;
            }
            {
                JSValue call_args[2] = { sp[-1], var_buf[idx] };
                ret = JS_CallInternal(ctx, sp[-2], sp[-3], JS_UNDEFINED, 2, vc(call_args), 0);
            }
        }
        if (unlikely(JS_IsException(ret)))
            goto exception;
        JS_FreeValue(ctx, sp[-3]);
        JS_FreeValue(ctx, sp[-2]);
        JS_FreeValue(ctx, sp[-1]);
        sp[-3] = ret;
        return 0;
    }
    default:
        abort();
    }
 exception:
    f->jit_sp = sp;
    return 1;
}

/* the truth of a value that is not a boolean, an integer, null or undefined,
   which it frees: for the branches */
static int64_t js_jit_to_bool(JSContext *ctx, JSValue v)
{
    return JS_ToBoolFree(ctx, v);
}

/* call_constructor */
static int64_t js_jit_op_construct(JSContext *ctx, JSInterpFrame *f, JSValue *sp, uint8_t *pc,
                                   int64_t argc)
{
    JSValue *argv = sp - argc, ret;
    int i;

    f->sf->cur_pc = pc;
    ret = JS_CallConstructorInternal(ctx, argv[-2], argv[-1], argc, vc(argv), 0);
    if (unlikely(JS_IsException(ret))) {
        f->jit_sp = sp;
        return 1;
    }
    for (i = -2; i < argc; i++)
        JS_FreeValue(ctx, argv[i]);
    argv[-2] = ret;
    return 0;
}

static const struct {
    const char *name;
    void *fn;
    int nargs;
} js_jit_helpers[] = {
#define JIT_H_CALL 0
    { "js_jit_op_call", (void *)js_jit_op_call, 6 },
#define JIT_H_GET_FIELD 1
    { "js_jit_op_get_field", (void *)js_jit_op_get_field, 5 },
#define JIT_H_PUT_FIELD 2
    { "js_jit_op_put_field", (void *)js_jit_op_put_field, 4 },
#define JIT_H_GET_LOC_FIELD 3
    { "js_jit_op_get_loc_field", (void *)js_jit_op_get_loc_field, 5 },
#define JIT_H_GET_VAR 4
    { "js_jit_op_get_var", (void *)js_jit_op_get_var, 5 },
#define JIT_H_PUT_VAR 5
    { "js_jit_op_put_var", (void *)js_jit_op_put_var, 5 },
#define JIT_H_GENERIC 6
    { "js_jit_op_generic", (void *)js_jit_op_generic, 5 },
#define JIT_H_CONSTRUCT 7
    { "js_jit_op_construct", (void *)js_jit_op_construct, 5 },
};
#define JIT_H_COUNT ((int)(sizeof(js_jit_helpers) / sizeof(js_jit_helpers[0])))

static void js_jit_init(JSRuntime *rt)
{
    const char *s = getenv("WIRCH_JIT");

    rt->jit_mode = 0;
    js_jit_debug = getenv("WIRCH_JIT_DEBUG") != NULL;
    if (s && s[0] && strcmp(s, "0") != 0)
        rt->jit_mode = strcmp(s, "all") == 0 ? 2 : 1;
}

static void js_jit_free_rt(JSRuntime *rt)
{
    JSJitState *j = rt->jit;

    if (js_jit_debug) {
        int live = 0;
        struct list_head *el;
        list_for_each(el, &rt->gc_obj_list)
            live++;
        fprintf(stderr, "jit: %d objects still alive at the end\n", live);
    }
    if (!j)
        return;
    if (js_jit_debug) {
        for (int i = 0; i < 256; i++)
            if (js_jit_exits[i])
                fprintf(stderr, "jit exits at op %d: %u\n", i, js_jit_exits[i]);
        for (int i = 0; i < 256; i++)
            if (js_jit_generic[i])
                fprintf(stderr, "jit generic op %d: %u\n", i, js_jit_generic[i]);
    }
    if (j->cur)
        js_jit_free_arena(rt, j, j->cur);
    while (j->full) {
        JSJitArena *a = j->full;
        j->full = a->next;
        js_jit_free_arena(rt, j, a);
    }
    js_free_rt(rt, j);
    rt->jit = NULL;
#if defined(__GLIBC__)
    if (js_jit_debug && getenv("WIRCH_JIT_MALLINFO")) {
        struct mallinfo2 mi = mallinfo2();
        fprintf(stderr, "jit: heap in use %zu KB\n", mi.uordblks / 1024);
    }
#endif
}

static void js_jit_free_one(JSRuntime *rt, JSJitCode *c);
static void js_jit_free_feedback(JSRuntime *rt, JSFunctionBytecode *b);

static void js_jit_free_code(JSRuntime *rt, JSFunctionBytecode *b)
{
    JSJitCode *c = b->jit;

    while (c && c != (void *)1) {
        JSJitCode *older = c->older;
        js_jit_free_one(rt, c);
        c = older;
    }
    b->jit = NULL;
    js_jit_free_feedback(rt, b);
}

static void js_jit_free_one(JSRuntime *rt, JSJitCode *c)
{
    {
        JSJitArena *a = c->arena;
        JSJitState *j = rt->jit;
        js_free_rt(rt, c->entry_pc);
        js_free_rt(rt, c->entry_level);
        js_free_rt(rt, c);
        /* the machine code goes with its arena, when that is full and has no other live function */
        if (a && --a->live == 0 && j && a != j->cur) {
            JSJitArena **pp;
            for (pp = &j->full; *pp; pp = &(*pp)->next) {
                if (*pp == a) {
                    *pp = a->next;
                    js_jit_free_arena(rt, j, a);
                    break;
                }
            }
        }
    }
}

static void js_jit_free_feedback(JSRuntime *rt, JSFunctionBytecode *b)
{
    if (b->jit_shape) {
        for (int i = 0; i <= b->byte_code_len; i++) {
            JSShape *sh = b->jit_shape[i];
            if (!sh || sh == JS_JIT_POLY_SHAPE)
                continue;
            if (JS_JIT_IS_SET(sh)) {
                JSJitShapeSet *set = JS_JIT_SET(sh);
                for (int k = 0; k < set->count; k++)
                    js_free_shape(rt, set->shapes[k]);
                js_free_rt(rt, set);
            } else {
                js_free_shape(rt, sh);
            }
        }
        js_free_rt(rt, b->jit_shape);
        b->jit_shape = NULL;
    }
    js_free_rt(rt, b->jit_fb);
    b->jit_fb = NULL;
    for (int i = 0; i < b->jit_held_count; i++)
        js_free_shape(rt, b->jit_held[i]);
    js_free_rt(rt, b->jit_held);
    b->jit_held = NULL;
    b->jit_held_count = 0;
}

static JSJitState *js_jit_state(JSRuntime *rt)
{
    JSJitState *j = rt->jit;

    if (j)
        return j;
    {
        /* the inline cache reads the flags of a shape property as the high 6 bits
           of its first word: the layout that clang and gcc give the bit-fields */
        JSShapeProperty probe;
        uint32_t word;
        memset(&probe, 0, sizeof(probe));
        probe.flags = 0x3f;
        memcpy(&word, &probe, sizeof(word));
        if (sizeof(JSShapeProperty) != 8 || offsetof(JSShapeProperty, atom) != 4 || word >> 26 != 0x3f)
            return NULL;
    }
    j = js_mallocz_rt(rt, sizeof(*j));
    if (!j)
        return NULL;
    js_jit_find_htmldda();
    js_jit_free_inline = !(getenv("WIRCH_JIT_FREE") && !strcmp(getenv("WIRCH_JIT_FREE"), "call"));
    /* WIRCH_JIT_O sets the level of the first compile (1 by default); a hot
       function gets level 2 */
    j->level = getenv("WIRCH_JIT_O") ? atoi(getenv("WIRCH_JIT_O")) : 1;
    rt->jit = j;
    return j;
}

/* a new MIR context with the generator and the helpers; MIR errors go to j->error */
static JSJitArena *js_jit_new_arena(JSRuntime *rt, JSJitState *j)
{
    JSJitArena *a = js_mallocz_rt(rt, sizeof(*a));
    MIR_context_t m;

    if (!a)
        return NULL;
    a->mir = m = MIR_init2(NULL, getenv("WIRCH_JIT_DEFAULT_ALLOC") ? NULL : js_jit_code_alloc());
    MIR_set_error_func(m, js_jit_error);
    MIR_gen_init(m);
    MIR_gen_set_optimize_level(m, j->level);
    MIR_load_external(m, "js_jit_dup", (void *)js_jit_dup);
    MIR_load_external(m, "js_jit_free", (void *)js_jit_free);
    MIR_load_external(m, "js_jit_free_zero", (void *)js_jit_free_zero);
    MIR_load_external(m, "js_jit_poll", (void *)js_jit_poll);
    MIR_load_external(m, "js_jit_to_bool", (void *)js_jit_to_bool);
    for (int i = 0; i < JIT_H_COUNT; i++)
        MIR_load_external(m, js_jit_helpers[i].name, js_jit_helpers[i].fn);
    return a;
}

/* frees the context of an arena and all its machine code */
static void js_jit_free_arena(JSRuntime *rt, JSJitState *j, JSJitArena *a)
{
    jmp_buf jb;

    js_jit_now = j;
    j->error = &jb;
    if (!setjmp(jb)) {
        MIR_gen_finish(a->mir);
        MIR_finish(a->mir);
    }
    js_free_rt(rt, a);
}

/* ---- the depth of the stack at each instruction ---- */

/* the same walk as compute_stack_size(), on the final bytecode: level[pos] is the
   depth before the instruction at pos, or 0xffff where no path reaches it */
static uint16_t *js_jit_levels(JSRuntime *rt, JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    int len = b->byte_code_len, *todo, n = 0, pos, next, level, op, n_pop, diff, catch_pos;
    uint16_t *lv;
    int *catches;

    lv = js_malloc_rt(rt, sizeof(lv[0]) * len);
    todo = js_malloc_rt(rt, sizeof(todo[0]) * (len + 1));
    catches = js_malloc_rt(rt, sizeof(catches[0]) * len);
    if (!lv || !todo || !catches)
        goto fail;
    memset(lv, 0xff, sizeof(lv[0]) * len);
#define JIT_PUSH(p, l, c) do { int p_ = (p); if (p_ < 0 || p_ >= len) goto fail; \
        if (lv[p_] == 0xffff) { lv[p_] = (l); catches[p_] = (c); todo[n++] = p_; } \
        else if (lv[p_] != (l)) goto fail; } while (0)
    JIT_PUSH(0, 0, -1);
    while (n > 0) {
        const JSOpCode *oi;
        pos = todo[--n];
        level = lv[pos];
        catch_pos = catches[pos];
        op = bc[pos];
        if (op == 0 || op >= OP_COUNT)
            goto fail;
        oi = &short_opcode_info(op);
        next = pos + oi->size;
        n_pop = oi->n_pop;
        if (oi->fmt == OP_FMT_npop || oi->fmt == OP_FMT_npop_u16)
            n_pop += get_u16(bc + pos + 1);
        else if (oi->fmt == OP_FMT_npopx)
            n_pop += op - OP_call0;
        if (level < n_pop)
            goto fail;
        level += oi->n_push - n_pop;
        switch (op) {
        case OP_tail_call:
        case OP_tail_call_method:
        case OP_return:
        case OP_return_undef:
        case OP_return_async:
        case OP_throw:
        case OP_throw_error:
        case OP_ret:
            continue;
        case OP_goto:
            next = pos + 1 + (int32_t)get_u32(bc + pos + 1);
            break;
        case OP_goto16:
            next = pos + 1 + (int16_t)get_u16(bc + pos + 1);
            break;
        case OP_goto8:
            next = pos + 1 + (int8_t)bc[pos + 1];
            break;
        case OP_if_true8:
        case OP_if_false8:
            JIT_PUSH(pos + 1 + (int8_t)bc[pos + 1], level, catch_pos);
            break;
        case OP_cmp_if_false8:
            JIT_PUSH(pos + 2 + (int8_t)bc[pos + 2], level, catch_pos);
            break;
        case OP_if_true:
        case OP_if_false:
            JIT_PUSH(pos + 1 + (int32_t)get_u32(bc + pos + 1), level, catch_pos);
            break;
        case OP_gosub:
            JIT_PUSH(pos + 1 + (int32_t)get_u32(bc + pos + 1), level + 1, catch_pos);
            break;
        case OP_with_get_var:
        case OP_with_delete_var:
            JIT_PUSH(pos + 5 + (int32_t)get_u32(bc + pos + 5), level + 1, catch_pos);
            break;
        case OP_with_make_ref:
        case OP_with_get_ref:
        case OP_with_get_ref_undef:
            JIT_PUSH(pos + 5 + (int32_t)get_u32(bc + pos + 5), level + 2, catch_pos);
            break;
        case OP_with_put_var:
            JIT_PUSH(pos + 5 + (int32_t)get_u32(bc + pos + 5), level - 1, catch_pos);
            break;
        case OP_catch:
            JIT_PUSH(pos + 1 + (int32_t)get_u32(bc + pos + 1), level, catch_pos);
            catch_pos = pos;
            break;
        case OP_for_of_start:
        case OP_for_await_of_start:
            catch_pos = pos;
            break;
        case OP_drop:
        case OP_nip:
        case OP_nip1:
        case OP_iterator_close: {
            int catch_level = op == OP_drop ? level : op == OP_iterator_close ? level + 2 : level - 1;
            if (catch_pos >= 0) {
                int l = lv[catch_pos];
                if (bc[catch_pos] != OP_catch)
                    l++;
                if (catch_level == l)
                    catch_pos = catches[catch_pos];
            }
            break;
        }
        case OP_nip_catch:
            if (catch_pos < 0)
                goto fail;
            level = lv[catch_pos];
            if (bc[catch_pos] != OP_catch)
                level++;
            level++;
            catch_pos = catches[catch_pos];
            break;
        default:
            break;
        }
        JIT_PUSH(next, level, catch_pos);
    }
#undef JIT_PUSH
    js_free_rt(rt, todo);
    js_free_rt(rt, catches);
    return lv;
 fail:
    js_free_rt(rt, lv);
    js_free_rt(rt, todo);
    js_free_rt(rt, catches);
    return NULL;
}

/* ---- the translator ---- */

typedef struct JSJitGen {
    MIR_context_t c;
    JSJitState *j;
    JSFunctionBytecode *b;
    MIR_item_t func;
    MIR_reg_t ctx, f, vars, entry, stack, args, t1, t2, t3, t4;
    MIR_reg_t d1, d2; /* doubles */
    MIR_reg_t f1; /* a float, for Float32Array */
    MIR_reg_t t5, t6;
    MIR_label_t *labels; /* one per instruction that a path reaches */
    MIR_reg_t *s; /* the stack slots, kept in registers between calls of C */
    int stack_size;
    uint8_t *kind; /* what the translator knows of each slot here (JK_ bits) */
    uint8_t *jt; /* 1 where a jump can arrive: the knowledge starts over there */
    int out_kind; /* set by an instruction for the slot that it pushes last */
    int pos; /* the instruction being translated */
    JSRuntime *rt;
    MIR_label_t *made; /* every label made, to append those no path used (jit_new_label) */
    int made_count, made_size;
} JSJitGen;

/* a label: MIR frees the labels of a function with it, so one that is never
   appended would leak; js_jit_compile() appends those at the end */
static MIR_label_t jit_new_label(JSJitGen *g)
{
    MIR_label_t l = MIR_new_label(g->c);
    l->insn_link.prev = l->insn_link.next = NULL; /* MIR leaves them unset until the label is appended */
    if (g->made_count == g->made_size) {
        int n = g->made_size ? g->made_size * 2 : 256;
        MIR_label_t *a = js_realloc_rt(g->rt, g->made, sizeof(*a) * n);
        if (!a)
            return l; /* a leak of one label at worst */
        g->made = a;
        g->made_size = n;
    }
    g->made[g->made_count++] = l;
    return l;
}

#define G_REG(r) MIR_new_reg_op(g->c, r)
#define G_INT(v) MIR_new_int_op(g->c, (int64_t)(v))
#define G_UINT(v) MIR_new_uint_op(g->c, (uint64_t)(v))
#define G_MEM(base, disp) MIR_new_mem_op(g->c, MIR_T_I64, (disp), (base), 0, 1)
#define G_LAB(l) MIR_new_label_op(g->c, l)
#define G_EMIT(...) MIR_append_insn(g->c, g->func, MIR_new_insn(g->c, __VA_ARGS__))

/* the stack slot k from the bottom, as a register (G_SLOT) and in the frame's
   stack (G_MSLOT); and a local variable or argument. The registers hold the
   stack; the frame's copy is written before a call of C or a return to the
   interpreter (jit_sync_out) and read back after (jit_sync_in) */
#define G_SLOT(k) MIR_new_reg_op(g->c, g->s[k])

/* what the translator knows of a stack slot, until the next jump target */
#define JK_BORROWED 1 /* a copy of a local or an argument without its own reference */
#define JK_PRIM 2 /* a value without a reference count */
#define JK_BOOL 4 /* a boolean */
#define JK_NULL 8 /* null */
#define JK_UNDEF 16 /* undefined */
#define G_MSLOT(k) G_MEM(g->stack, (int64_t)(k) * (int64_t)sizeof(JSValue))
#define G_VAR(i) G_MEM(g->vars, (int64_t)(i) * (int64_t)sizeof(JSValue))
#define G_ARG(i) G_MEM(g->args, (int64_t)(i) * (int64_t)sizeof(JSValue))

/* the interpreter goes on at pos, with level values on the stack */
static void jit_sync_out(JSJitGen *g, int level)
{
    int k;
    for (k = 0; k < level; k++)
        G_EMIT(MIR_MOV, G_MSLOT(k), G_SLOT(k));
}

static void jit_sync_in(JSJitGen *g, int level)
{
    int k;
    if (level > g->stack_size)
        level = g->stack_size;
    for (k = 0; k < level; k++)
        G_EMIT(MIR_MOV, G_SLOT(k), G_MSLOT(k));
}

static void jit_call_dup(JSJitGen *g, MIR_reg_t reg);

/* gives the borrowed slots under level their own reference, in the code emitted
   here only (a path that hands them to C or to the interpreter) */
static void jit_own_slots(JSJitGen *g, int level)
{
    int k;
    for (k = 0; k < level && k < g->stack_size; k++) {
        if (g->kind[k] & JK_BORROWED) {
            G_EMIT(MIR_MOV, G_REG(g->t4), G_SLOT(k));
            jit_call_dup(g, g->t4);
        }
    }
}

/* the same on every path from here on: the slots are no longer borrowed */
static void jit_own_slots_now(JSJitGen *g, int level)
{
    int k;
    jit_own_slots(g, level);
    for (k = 0; k < level && k < g->stack_size; k++)
        g->kind[k] &= ~JK_BORROWED;
}

static void jit_call_free(JSJitGen *g, MIR_reg_t reg);

/* frees the value of slot k that is in reg, unless the slot has no reference of its own */
static void jit_free_slot(JSJitGen *g, MIR_reg_t reg, int k)
{
    if (!(g->kind[k] & (JK_BORROWED | JK_PRIM)))
        jit_call_free(g, reg);
}

static void jit_bail(JSJitGen *g, int pos, int level)
{
    jit_own_slots(g, level);
    jit_sync_out(g, level);
    G_EMIT(MIR_ADD, G_REG(g->t4), G_REG(g->stack), G_INT((int64_t)level * sizeof(JSValue)));
    G_EMIT(MIR_MOV, G_MEM(g->f, offsetof(JSInterpFrame, jit_sp)), G_REG(g->t4));
    MIR_append_insn(g->c, g->func, MIR_new_ret_insn(g->c, 1, G_UINT((uintptr_t)(g->b->byte_code_buf + pos))));
}

/* jumps to a new label unless the value in reg has a reference count; the code
   that follows is the case with a count */
static MIR_label_t jit_if_no_count(JSJitGen *g, MIR_reg_t reg)
{
    MIR_label_t skip = jit_new_label(g);
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(reg), G_INT(48));
    G_EMIT(MIR_UBLT, G_LAB(skip), G_REG(g->t3), G_INT((uint16_t)JS_TAG_FIRST));
    return skip;
}

/* the reference count of the value in reg, which has one: its address in t3 */
#define JIT_RC_DISP ((int64_t)offsetof(JSMallocBlockHeader, ref_count) - (int64_t)offsetof(JSMallocBlockHeader, user_data))

static void jit_rc_addr(JSJitGen *g, MIR_reg_t reg)
{
    /* the pointer in the low 48 bits, as JS_VALUE_GET_PTR() takes it */
    G_EMIT(MIR_LSH, G_REG(g->t3), G_REG(reg), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(g->t3), G_REG(g->t3), G_INT(16));
}

static void jit_call_dup(JSJitGen *g, MIR_reg_t reg)
{
    MIR_label_t skip = jit_if_no_count(g, reg);
#ifdef QJS_ENABLE_REF_COUNT_SATURATION
    MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 3, MIR_new_ref_op(g->c, g->j->proto_dup),
                                                     MIR_new_ref_op(g->c, g->j->import_dup), G_REG(reg)));
#else
    MIR_op_t rc;
    jit_rc_addr(g, reg);
    rc = MIR_new_mem_op(g->c, MIR_T_I32, JIT_RC_DISP, g->t3, 0, 1);
    G_EMIT(MIR_ADDS, rc, rc, G_INT(1));
#endif
    MIR_append_insn(g->c, g->func, skip);
}

static void jit_call_free(JSJitGen *g, MIR_reg_t reg)
{
    MIR_label_t skip = jit_if_no_count(g, reg);
#ifdef QJS_ENABLE_REF_COUNT_SATURATION
    MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 4, MIR_new_ref_op(g->c, g->j->proto_free),
                                                     MIR_new_ref_op(g->c, g->j->import_free),
                                                     G_REG(g->ctx), G_REG(reg)));
#else
    if (js_jit_free_inline) {
        MIR_op_t rc;
        jit_rc_addr(g, reg);
        rc = MIR_new_mem_op(g->c, MIR_T_I32, JIT_RC_DISP, g->t3, 0, 1);
        G_EMIT(MIR_SUBS, rc, rc, G_INT(1));
        G_EMIT(MIR_MOV, G_REG(g->t3), rc);
        G_EMIT(MIR_BGTS, G_LAB(skip), G_REG(g->t3), G_INT(0));
        MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 4, MIR_new_ref_op(g->c, g->j->proto_free),
                                                         MIR_new_ref_op(g->c, g->j->import_free_zero),
                                                         G_REG(g->ctx), G_REG(reg)));
    } else {
        MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 4, MIR_new_ref_op(g->c, g->j->proto_free),
                                                         MIR_new_ref_op(g->c, g->j->import_free),
                                                         G_REG(g->ctx), G_REG(reg)));
    }
#endif
    MIR_append_insn(g->c, g->func, skip);
}

/* jumps to miss unless the value in obj is an array; its JSObject in t5 */
static void jit_array_probe(JSJitGen *g, MIR_reg_t obj, MIR_label_t miss)
{
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(obj), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
    G_EMIT(MIR_LSH, G_REG(g->t5), G_REG(obj), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(g->t5), G_REG(g->t5), G_INT(16));
    G_EMIT(MIR_MOV, G_REG(g->t3),
           MIR_new_mem_op(g->c, MIR_T_U16, offsetof(JSObject, class_id), g->t5, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t3), G_INT(JS_CLASS_ARRAY));
}

static void jit_element_probe2(JSJitGen *g, MIR_reg_t obj, MIR_reg_t idx, MIR_label_t miss, MIR_label_t other);

/* jumps to miss unless obj is an array and idx a small integer below its count,
   which are the elements in u.array.u.values (as the interpreter takes them);
   the address of those values in t5 */
static void jit_element_probe(JSJitGen *g, MIR_reg_t obj, MIR_reg_t idx, MIR_label_t miss)
{
    jit_element_probe2(g, obj, idx, miss, miss);
}

/* the same, but an object of another class goes to other (its JSObject in t5) */
static void jit_element_probe2(JSJitGen *g, MIR_reg_t obj, MIR_reg_t idx, MIR_label_t miss, MIR_label_t other)
{
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(idx), G_INT(32));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t3), G_INT(0));
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(obj), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
    G_EMIT(MIR_LSH, G_REG(g->t5), G_REG(obj), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(g->t5), G_REG(g->t5), G_INT(16));
    G_EMIT(MIR_MOV, G_REG(g->t3),
           MIR_new_mem_op(g->c, MIR_T_U16, offsetof(JSObject, class_id), g->t5, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(other), G_REG(g->t3), G_INT(JS_CLASS_ARRAY));
    G_EMIT(MIR_MOV, G_REG(g->t3),
           MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSObject, u.array.count), g->t5, 0, 1));
    /* idx holds the int32 as an unsigned 32-bit number: a negative one is above any count */
    G_EMIT(MIR_UBGE, G_LAB(miss), G_REG(idx), G_REG(g->t3));
    G_EMIT(MIR_MOV, G_REG(g->t5), G_MEM(g->t5, offsetof(JSObject, u.array.u.values)));
}

/* jumps to generic if both values are small integers */
static void jit_need_not_ints(JSJitGen *g, MIR_reg_t a, MIR_reg_t b2, MIR_label_t generic)
{
    G_EMIT(MIR_OR, G_REG(g->t3), G_REG(a), G_REG(b2));
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(g->t3), G_INT(32));
    G_EMIT(MIR_BEQ, G_LAB(generic), G_REG(g->t3), G_INT(0));
}

/* after jit_element_probe2() went to other: a typed array of one of the common
   kinds with idx below its length goes to the label of its kind (int8 for the
   bytes of Uint8Array and Uint8ClampedArray, i32, f32, f64), with the address of
   its data in t5; anything else to miss */
static void jit_typed_probe(JSJitGen *g, MIR_reg_t idx, MIR_label_t miss, MIR_label_t u8, MIR_label_t u8c,
                            MIR_label_t i32, MIR_label_t f32, MIR_label_t f64, bool write)
{
    /* the class is in t3; u.array.count is a field of every object, meaningful
       only for the classes below */
    G_EMIT(MIR_MOV, G_REG(g->t4),
           MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSObject, u.array.count), g->t5, 0, 1));
    G_EMIT(MIR_UBGE, G_LAB(miss), G_REG(idx), G_REG(g->t4));
    if (write) {
        /* the classes below are typed arrays (idx below a count of 0 never got here
           for others): a write to an immutable buffer throws, in the helper */
        MIR_label_t typed = jit_new_label(g);
        G_EMIT(MIR_BEQ, G_LAB(typed), G_REG(g->t3), G_INT(JS_CLASS_FLOAT64_ARRAY));
        G_EMIT(MIR_BEQ, G_LAB(typed), G_REG(g->t3), G_INT(JS_CLASS_INT32_ARRAY));
        G_EMIT(MIR_BEQ, G_LAB(typed), G_REG(g->t3), G_INT(JS_CLASS_UINT8_ARRAY));
        G_EMIT(MIR_BEQ, G_LAB(typed), G_REG(g->t3), G_INT(JS_CLASS_UINT8C_ARRAY));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t3), G_INT(JS_CLASS_FLOAT32_ARRAY));
        MIR_append_insn(g->c, g->func, typed);
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t5, offsetof(JSObject, u.typed_array)));
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t4, offsetof(JSTypedArray, buffer)));
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t4, offsetof(JSObject, u.array_buffer)));
        G_EMIT(MIR_MOV, G_REG(g->t4), MIR_new_mem_op(g->c, MIR_T_U8, offsetof(JSArrayBuffer, immutable), g->t4, 0, 1));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(g->t4), G_INT(0));
    }
    G_EMIT(MIR_MOV, G_REG(g->t5), G_MEM(g->t5, offsetof(JSObject, u.array.u.ptr)));
    G_EMIT(MIR_BEQ, G_LAB(f64), G_REG(g->t3), G_INT(JS_CLASS_FLOAT64_ARRAY));
    G_EMIT(MIR_BEQ, G_LAB(i32), G_REG(g->t3), G_INT(JS_CLASS_INT32_ARRAY));
    G_EMIT(MIR_BEQ, G_LAB(u8), G_REG(g->t3), G_INT(JS_CLASS_UINT8_ARRAY));
    G_EMIT(MIR_BEQ, G_LAB(u8c), G_REG(g->t3), G_INT(JS_CLASS_UINT8C_ARRAY));
    G_EMIT(MIR_BEQ, G_LAB(f32), G_REG(g->t3), G_INT(JS_CLASS_FLOAT32_ARRAY));
    G_EMIT(MIR_JMP, G_LAB(miss));
}

/* bails out at pos unless both values are small integers */
static void jit_need_ints(JSJitGen *g, MIR_reg_t a, MIR_reg_t b2, MIR_label_t bail)
{
    G_EMIT(MIR_OR, G_REG(g->t3), G_REG(a), G_REG(b2));
    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(g->t3), G_INT(32));
    G_EMIT(MIR_BNE, G_LAB(bail), G_REG(g->t3), G_INT(0));
}

/* a call of helper h with (ctx, f, sp, pc, extra...): its exception goes to
   the interpreter's exception path, from the pc after the instruction */
static void jit_helper(JSJitGen *g, int h, int level, int pc_after, int nextra, MIR_op_t e1, MIR_op_t e2)
{
    MIR_op_t ops[10];
    int n = 0, nargs = js_jit_helpers[h].nargs;
    MIR_label_t ok = jit_new_label(g);

    jit_own_slots(g, level);
    jit_sync_out(g, level);
    G_EMIT(MIR_ADD, G_REG(g->t4), G_REG(g->stack), G_INT((int64_t)level * sizeof(JSValue)));
    ops[n++] = MIR_new_ref_op(g->c, g->j->proto_h[nargs]);
    ops[n++] = MIR_new_ref_op(g->c, g->j->import_h[h]);
    ops[n++] = G_REG(g->t3);
    ops[n++] = G_REG(g->ctx);
    ops[n++] = G_REG(g->f);
    ops[n++] = G_REG(g->t4);
    ops[n++] = G_UINT((uintptr_t)(g->b->byte_code_buf + pc_after));
    if (nextra > 0)
        ops[n++] = e1;
    if (nextra > 1)
        ops[n++] = e2;
    MIR_append_insn(g->c, g->func, MIR_new_insn_arr(g->c, MIR_CALL, n, ops));
    G_EMIT(MIR_BEQ, G_LAB(ok), G_REG(g->t3), G_INT(0));
    G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_U8, offsetof(JSInterpFrame, throwing), g->f, 0, 1), G_INT(1));
    MIR_append_insn(g->c, g->func, MIR_new_ret_insn(g->c, 1, G_UINT((uintptr_t)(g->b->byte_code_buf + pc_after))));
    MIR_append_insn(g->c, g->func, ok);
    /* the helper wrote where its instruction pops and pushes: from the deepest
       slot that the instruction pops to the first above the level it was given */
    {
        const uint8_t *ip = g->b->byte_code_buf + g->pos;
        const JSOpCode *oi = &short_opcode_info(*ip);
        int k, lo, n_pop = oi->n_pop, hi = level + 1;
        if (oi->fmt == OP_FMT_npop || oi->fmt == OP_FMT_npop_u16)
            n_pop += get_u16(ip + 1);
        else if (oi->fmt == OP_FMT_npopx)
            n_pop += *ip - OP_call0;
        lo = level - n_pop;
        if (lo < 0)
            lo = 0;
        if (hi > g->stack_size)
            hi = g->stack_size;
        for (k = lo; k < hi; k++)
            G_EMIT(MIR_MOV, G_SLOT(k), G_MSLOT(k));
    }
}


#define G_DSLOT(k) MIR_new_mem_op(g->c, MIR_T_D, (int64_t)(k) * (int64_t)sizeof(JSValue), g->stack, 0, 1)

/* the number in stack slot k (its value is in reg) as a double in d; to
   not_number if it is neither an integer nor a float. The slot is used to move
   the bits between the registers, so its value is no longer a JSValue after */
static void jit_load_number(JSJitGen *g, int k, MIR_reg_t reg, MIR_reg_t d, MIR_label_t not_number)
{
    MIR_label_t is_float = jit_new_label(g), done = jit_new_label(g);

    G_EMIT(MIR_RSH, G_REG(g->t3), G_REG(reg), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(is_float), G_REG(g->t3), G_INT(0));
    G_EMIT(MIR_EXT32, G_REG(g->t4), G_REG(reg));
    G_EMIT(MIR_I2D, G_REG(d), G_REG(g->t4));
    G_EMIT(MIR_JMP, G_LAB(done));
    MIR_append_insn(g->c, g->func, is_float);
    /* a tag from JS_TAG_FIRST to JS_TAG_FLOAT64 - 1 is not a float */
    G_EMIT(MIR_ADD, G_REG(g->t3), G_REG(g->t3), G_INT(-JS_TAG_FIRST));
    G_EMIT(MIR_UBLT, G_LAB(not_number), G_REG(g->t3), G_INT(JS_TAG_FLOAT64 - JS_TAG_FIRST));
    G_EMIT(MIR_ADD, G_REG(g->t4), G_REG(reg), G_UINT((uint64_t)JS_FLOAT64_TAG_ADDEND << 48));
    G_EMIT(MIR_MOV, G_MSLOT(k), G_REG(g->t4));
    G_EMIT(MIR_DMOV, G_REG(d), G_DSLOT(k));
    MIR_append_insn(g->c, g->func, done);
}

/* stores the double in d as a float JSValue in slot k, as js_float64() does */
static void jit_store_float(JSJitGen *g, int k, MIR_reg_t d)
{
    MIR_label_t nan = jit_new_label(g), done = jit_new_label(g);

    G_EMIT(MIR_DBNE, G_LAB(nan), G_REG(d), G_REG(d));
    G_EMIT(MIR_DMOV, G_DSLOT(k), G_REG(d));
    G_EMIT(MIR_MOV, G_REG(g->t4), G_MSLOT(k));
    G_EMIT(MIR_SUB, G_REG(g->t4), G_REG(g->t4), G_UINT((uint64_t)JS_FLOAT64_TAG_ADDEND << 48));
    G_EMIT(MIR_MOV, G_SLOT(k), G_REG(g->t4));
    G_EMIT(MIR_JMP, G_LAB(done));
    MIR_append_insn(g->c, g->func, nan);
    G_EMIT(MIR_MOV, G_SLOT(k), G_UINT(JS_NAN));
    MIR_append_insn(g->c, g->func, done);
}

/* the value of slot k, in reg, as an int32 in the low half of reg (an int as it
   is, a float whose integer part fits in an int32 truncated, as ToInt32 does);
   any other value to slow, with reg changed but the slot as it was */
static void jit_to_int32(JSJitGen *g, int k, MIR_reg_t reg, MIR_label_t slow)
{
    MIR_label_t done = jit_new_label(g);

    G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(reg), G_INT(32));
    G_EMIT(MIR_BEQ, G_LAB(done), G_REG(g->t3), G_INT(0));
    G_EMIT(MIR_RSH, G_REG(g->t3), G_REG(reg), G_INT(48));
    G_EMIT(MIR_ADD, G_REG(g->t3), G_REG(g->t3), G_INT(-JS_TAG_FIRST));
    G_EMIT(MIR_UBLT, G_LAB(slow), G_REG(g->t3), G_INT(JS_TAG_FLOAT64 - JS_TAG_FIRST));
    G_EMIT(MIR_ADD, G_REG(g->t4), G_REG(reg), G_UINT((uint64_t)JS_FLOAT64_TAG_ADDEND << 48));
    G_EMIT(MIR_MOV, G_MSLOT(k), G_REG(g->t4));
    G_EMIT(MIR_DMOV, G_REG(g->d1), G_DSLOT(k));
    /* NaN, infinities and numbers outside the int32 range do not come back the same */
    G_EMIT(MIR_D2I, G_REG(g->t4), G_REG(g->d1));
    G_EMIT(MIR_EXT32, G_REG(g->t3), G_REG(g->t4));
    G_EMIT(MIR_BNE, G_LAB(slow), G_REG(g->t3), G_REG(g->t4));
    G_EMIT(MIR_UEXT32, G_REG(reg), G_REG(g->t4));
    MIR_append_insn(g->c, g->func, done);
}

/* the numbers in slots k and k + 1 (whose values are in a and b) as d1 and d2;
   to not_numbers, with both slots unchanged, if one is not a number */
static void jit_load_numbers(JSJitGen *g, int k, MIR_reg_t a, MIR_reg_t b, MIR_label_t not_numbers)
{
    MIR_label_t first_ok = jit_new_label(g), restore = jit_new_label(g), done = jit_new_label(g);

    jit_load_number(g, k, a, g->d1, not_numbers);
    jit_load_number(g, k + 1, b, g->d2, restore);
    G_EMIT(MIR_JMP, G_LAB(done));
    /* the second is not a number: the first slot may hold raw bits, put its value back */
    MIR_append_insn(g->c, g->func, restore);
    G_EMIT(MIR_MOV, G_SLOT(k), G_REG(a));
    G_EMIT(MIR_JMP, G_LAB(not_numbers));
    MIR_append_insn(g->c, g->func, first_ok);
    MIR_append_insn(g->c, g->func, done);
}


/* the inline cache of a get_var, get_var_undef or put_var site (as get_global_var_ic()
   and jsop_put_var() read it): a data property of the global object, at the index
   in the site's cache byte, that no lexical variable hides. Leaves the address of
   its value in t5, or goes to miss. A write wants a writable one. */
static void jit_global_probe(JSJitGen *g, int pc_after, JSAtom atom, bool write, MIR_label_t miss)
{
    MIR_reg_t t3 = g->t3, t4 = g->t4, t5 = g->t5, t6 = g->t6;
    JSContext *realm = g->b->realm;
    JSObject *gp = JS_VALUE_GET_OBJ(realm->global_obj), *lex = JS_VALUE_GET_OBJ(realm->global_var_obj);

    if (write) {
        /* not while an assignment holds the reference (rt->lhs_frame, see jsop_put_var) */
        G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)realm->rt));
        G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSRuntime, lhs_frame)));
        G_EMIT(MIR_MOV, G_REG(t4), G_MEM(g->f, offsetof(JSInterpFrame, sf)));
        G_EMIT(MIR_BEQ, G_LAB(miss), G_REG(t3), G_REG(t4));
    }
    /* no lexical global variables at all (the common case) */
    G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)lex));
    G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSObject, shape)));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_I32, offsetof(JSShape, prop_count), t3, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(0));
    /* the site's byte: 1 + the property's index in the global object's shape */
    G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)g->b));
    G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSFunctionBytecode, ic)));
    G_EMIT(MIR_BEQ, G_LAB(miss), G_REG(t3), G_INT(0));
    G_EMIT(MIR_MOV, G_REG(t6), MIR_new_mem_op(g->c, MIR_T_U8, pc_after, t3, 0, 1));
    G_EMIT(MIR_SUB, G_REG(t6), G_REG(t6), G_INT(1));
    G_EMIT(MIR_MOV, G_REG(t4), G_UINT((uintptr_t)gp));
    G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_I32, offsetof(JSShape, prop_count), t5, 0, 1));
    G_EMIT(MIR_UBGE, G_LAB(miss), G_REG(t6), G_REG(t3));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSShape, prop_hash_mask), t5, 0, 1));
    G_EMIT(MIR_ADD, G_REG(t3), G_REG(t3), G_INT(1));
    G_EMIT(MIR_LSH, G_REG(t3), G_REG(t3), G_INT(2));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT(offsetof(JSShape, hash_table)));
    G_EMIT(MIR_LSH, G_REG(t3), G_REG(t6), G_INT(3));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSShapeProperty, atom), t5, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_UINT(atom));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, 0, t5, 0, 1));
    G_EMIT(MIR_URSH, G_REG(t3), G_REG(t3), G_INT(26));
    if (write) {
        G_EMIT(MIR_AND, G_REG(t3), G_REG(t3), G_INT(JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(JS_PROP_WRITABLE));
    } else {
        G_EMIT(MIR_AND, G_REG(t3), G_REG(t3), G_INT(JS_PROP_TMASK));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(0));
    }
    G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, prop)));
    G_EMIT(MIR_MUL, G_REG(t3), G_REG(t6), G_INT(sizeof(JSProperty)));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
}

static no_inline void js_jit_note_num(JSRuntime *rt, JSFunctionBytecode *b, const uint8_t *pc,
                                      JSValueConst a, JSValueConst c)
{
    int ta = JS_VALUE_GET_TAG(a), tc = JS_VALUE_GET_TAG(c);
    bool na = ta == JS_TAG_INT || JS_TAG_IS_FLOAT64(ta), nc = tc == JS_TAG_INT || JS_TAG_IS_FLOAT64(tc);
    size_t off = pc - b->byte_code_buf;

    if (!b->jit_fb) {
        b->jit_fb = js_mallocz_rt(rt, b->byte_code_len + 1);
        if (!b->jit_fb)
            return;
    }
    if (off <= (size_t)b->byte_code_len) {
        int bit = na && nc ? JS_JIT_FB_FLOAT : JS_JIT_FB_OTHER;
        /* a float where the code has no float path: worth a new compile */
        if (bit == JS_JIT_FB_FLOAT && !(b->jit_fb[off] & bit) && (uintptr_t)b->jit > 1 && b->jit_changes < 255)
            b->jit_changes++;
        b->jit_fb[off] |= bit;
    }
}

/* the type feedback of the operator at pos: 0 where the interpreter saw only
   small integers there, or never ran it */
static int jit_fb(JSJitGen *g, int pos)
{
    JSFunctionBytecode *b = g->b;
    return b->jit_fb ? b->jit_fb[pos + 1] : 0;
}

/* where JSObject.extensible is: its byte and bit, found once from a zeroed object */
static int jit_ext_off = -1, jit_ext_mask;

static void jit_find_extensible(void)
{
    JSObject a, b;
    size_t i;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    b.extensible = 1;
    for (i = 0; i < sizeof(a); i++) {
        if (((uint8_t *)&a)[i] != ((uint8_t *)&b)[i]) {
            jit_ext_off = i;
            jit_ext_mask = ((uint8_t *)&a)[i] ^ ((uint8_t *)&b)[i];
            return;
        }
    }
}

static bool jit_hold_shape(JSJitGen *g, JSShape *sh);

/* put_field that adds the property, inline, for the additions that the site's
   cache recorded (pic_add): the object's shape is the old one, the object is a
   plain extensible Object, the prototypes are as they were (proto_epoch) and the
   new shape needs no larger property array. Each path stores the value, takes
   the object to the new shape and frees the object's reference, then the
   caller jumps over the helper; the code falls through to the helper when no
   path fits. false when nothing was emitted */
static bool jit_put_field_add(JSJitGen *g, MIR_reg_t obj, int level, int pc_after, MIR_label_t out)
{
    MIR_reg_t t3 = g->t3, t4 = g->t4, t5 = g->t5, t6 = g->t6;
    JSFunctionBytecode *b = g->b;
    JSPropIC *e;
    MIR_label_t general;
    int w, n = 0, way[JS_PIC_WAYS];

    if (!b->ic || pc_after < 4 || !(e = pic_get(b, pc_after)))
        return false;
    if (jit_ext_off < 0)
        jit_find_extensible();
    for (w = 0; w < JS_PIC_WAYS; w++) {
        JSShape *from = e[w].shape, *to = e[w].to;
        if (from && to && from->is_hashed && to->is_hashed &&
            e[w].epoch == g->rt->proto_epoch &&
            from->prop_size == to->prop_size && to->prop_count >= 1 &&
            jit_hold_shape(g, from) && jit_hold_shape(g, to))
            way[n++] = w;
    }
    if (!n)
        return false;
    general = jit_new_label(g);
    /* a plain extensible Object */
    G_EMIT(MIR_MOV, G_REG(obj), G_SLOT(level - 2));
    G_EMIT(MIR_URSH, G_REG(t3), G_REG(obj), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(general), G_REG(t3), G_INT((uint16_t)JS_TAG_OBJECT));
    G_EMIT(MIR_LSH, G_REG(t4), G_REG(obj), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(t4), G_REG(t4), G_INT(16));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U16, offsetof(JSObject, class_id), t4, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(general), G_REG(t3), G_INT(JS_CLASS_OBJECT));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U8, jit_ext_off, t4, 0, 1));
    G_EMIT(MIR_AND, G_REG(t3), G_REG(t3), G_INT(jit_ext_mask));
    G_EMIT(MIR_BEQ, G_LAB(general), G_REG(t3), G_INT(0));
    /* the prototypes as the cache saw them */
    G_EMIT(MIR_MOV, G_REG(t3), G_MEM(g->ctx, offsetof(JSContext, rt)));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSRuntime, proto_epoch), t3, 0, 1));
    for (w = 0; w < n; w++) {
        JSShape *from = e[way[w]].shape, *to = e[way[w]].to;
        MIR_label_t other = w + 1 < n ? jit_new_label(g) : general;
        G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
        G_EMIT(MIR_BNE, G_LAB(other), G_REG(t5), G_UINT((uintptr_t)from));
        G_EMIT(MIR_BNE, G_LAB(general), G_REG(t3), G_UINT(e[way[w]].epoch));
        /* the new shape, and the counts of both: the code holds the two shapes,
           so the old one cannot go to zero here */
        G_EMIT(MIR_MOV, G_MEM(t4, offsetof(JSObject, shape)), G_UINT((uintptr_t)to));
        G_EMIT(MIR_MOV, G_REG(t6), G_UINT((uintptr_t)&JS_REF_COUNT(to)));
        G_EMIT(MIR_MOV, G_REG(t5), MIR_new_mem_op(g->c, MIR_T_I32, 0, t6, 0, 1));
        G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT(1));
        G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_I32, 0, t6, 0, 1), G_REG(t5));
        G_EMIT(MIR_MOV, G_REG(t6), G_UINT((uintptr_t)&JS_REF_COUNT(from)));
        G_EMIT(MIR_MOV, G_REG(t5), MIR_new_mem_op(g->c, MIR_T_I32, 0, t6, 0, 1));
        G_EMIT(MIR_SUB, G_REG(t5), G_REG(t5), G_INT(1));
        G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_I32, 0, t6, 0, 1), G_REG(t5));
        /* the value, moved from the stack into the new last property */
        G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, prop)));
        G_EMIT(MIR_MOV, G_REG(t6), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_MEM(t5, (int64_t)(to->prop_count - 1) * (int64_t)sizeof(JSProperty)), G_REG(t6));
        jit_call_free(g, obj);
        G_EMIT(MIR_JMP, G_LAB(out));
        if (w + 1 < n)
            MIR_append_insn(g->c, g->func, other);
    }
    MIR_append_insn(g->c, g->func, general);
    return true;
}

/* keeps a reference to a shape that the machine code compares with, for as long as
   the bytecode lives; false if out of memory */
static bool jit_hold_shape(JSJitGen *g, JSShape *sh)
{
    JSFunctionBytecode *b = g->b;
    JSShape **a = js_realloc_rt(g->rt, b->jit_held, sizeof(a[0]) * (b->jit_held_count + 1));
    if (!a)
        return false;
    b->jit_held = a;
    a[b->jit_held_count++] = js_dup_shape(sh);
    return true;
}

/* the index of a property in a shape that fits the access (a plain data property;
   for a write a writable one that is not an array's length), or -1; guess is
   tried first (the site's cache byte) */
static int jit_shape_index(JSShape *sh, JSAtom atom, bool write, int guess)
{
    JSShapeProperty *prs;
    int idx = -1, i;

    if (guess >= 0 && guess < (int)sh->prop_count && get_shape_prop(sh)[guess].atom == atom) {
        idx = guess;
    } else {
        for (i = 0; i < (int)sh->prop_count; i++) {
            if (get_shape_prop(sh)[i].atom == atom) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0)
        return -1;
    prs = &get_shape_prop(sh)[idx];
    if (write ? (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE
              : (prs->flags & JS_PROP_TMASK) != 0)
        return -1;
    return idx;
}

/* type feedback for an own-property site: the hashed shapes (up to
   JS_JIT_MAX_SHAPES) that the interpreter saw there, with the index of the
   property in each, for those where it fits the access. Their count. */
static int jit_feedback_shapes(JSJitGen *g, int pc_after, JSAtom atom, bool write,
                               JSShape **shapes, int *idxs)
{
    JSFunctionBytecode *b = g->b;
    JSShape *sh, *list[JS_JIT_MAX_SHAPES];
    int n = 0, count = 0, i, guess;

    if (!b->jit_shape || !b->ic || !(sh = b->jit_shape[pc_after]) || sh == JS_JIT_POLY_SHAPE)
        return 0;
    if (JS_JIT_IS_SET(sh)) {
        JSJitShapeSet *set = JS_JIT_SET(sh);
        for (i = 0; i < set->count; i++)
            list[n++] = set->shapes[i];
    } else {
        list[n++] = sh;
    }
    guess = b->ic[pc_after] - 1;
    for (i = 0; i < n; i++) {
        int idx;
        if (!list[i]->is_hashed || (idx = jit_shape_index(list[i], atom, write, guess)) < 0)
            continue;
        if (!jit_hold_shape(g, list[i]))
            continue;
        shapes[count] = list[i];
        idxs[count++] = idx;
    }
    return count;
}

/* the inline cache of a get_field, get_field2, get_loc_field, get_arg_field or
   put_field site whose cache byte is at pc_after (as jsop_ic_probe() reads it,
   own properties only): with the object's value in obj, leaves the address of
   the property's value in t5, or goes to miss. A read wants a plain data
   property; a write a writable one that is not an array's length. */
static void jit_ic_probe(JSJitGen *g, MIR_reg_t obj, int pc_after, JSAtom atom, bool write, MIR_label_t miss)
{
    MIR_reg_t t3 = g->t3, t4 = g->t4, t5 = g->t5, t6 = g->t6;
    /* a read whose object does not have the property goes on to the site's
       prototype cache (find_own_property_ic with proto) */
    MIR_label_t own_miss = write ? miss : jit_new_label(g), found = jit_new_label(g);
    MIR_label_t hit_end = jit_new_label(g);
    JSShape *fsh[JS_JIT_MAX_SHAPES];
    int fidx[JS_JIT_MAX_SHAPES], nsh;

    /* the shapes that the interpreter saw here: a comparison with each, then the
       property's address; a shape cannot change while the code holds it */
    if ((nsh = jit_feedback_shapes(g, pc_after, atom, write, fsh, fidx)) > 0) {
        MIR_label_t general = jit_new_label(g), hit[JS_JIT_MAX_SHAPES];
        int k;
        G_EMIT(MIR_URSH, G_REG(t3), G_REG(obj), G_INT(48));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT((uint16_t)JS_TAG_OBJECT));
        G_EMIT(MIR_LSH, G_REG(t4), G_REG(obj), G_INT(16));
        G_EMIT(MIR_RSH, G_REG(t4), G_REG(t4), G_INT(16));
        G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
        for (k = 0; k < nsh; k++) {
            hit[k] = jit_new_label(g);
            G_EMIT(MIR_BEQ, G_LAB(hit[k]), G_REG(t5), G_UINT((uintptr_t)fsh[k]));
        }
        G_EMIT(MIR_JMP, G_LAB(general));
        for (k = 0; k < nsh; k++) {
            MIR_append_insn(g->c, g->func, hit[k]);
            G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, prop)));
            G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT((int64_t)fidx[k] * (int64_t)sizeof(JSProperty)));
            G_EMIT(MIR_JMP, G_LAB(hit_end));
        }
        MIR_append_insn(g->c, g->func, general);
    } else if (!write && g->b->ic && g->b->ic[pc_after] == 255) {
        /* a method on a prototype, as the site's prototype cache saw it: the shape of
           the object, the epoch of the prototypes, then the holder's property */
        JSPropIC *e = pic_get(g->b, pc_after);
        int w;
        for (w = 0; e && w < JS_PIC_WAYS; w++) {
            if (e[w].shape && e[w].shape->is_hashed && !e[w].to && e[w].epoch == g->rt->proto_epoch)
                break;
        }
        if (e && w < JS_PIC_WAYS && jit_hold_shape(g, e[w].shape)) {
            MIR_label_t general = jit_new_label(g);
            G_EMIT(MIR_URSH, G_REG(t3), G_REG(obj), G_INT(48));
            G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT((uint16_t)JS_TAG_OBJECT));
            G_EMIT(MIR_LSH, G_REG(t4), G_REG(obj), G_INT(16));
            G_EMIT(MIR_RSH, G_REG(t4), G_REG(t4), G_INT(16));
            G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
            G_EMIT(MIR_BNE, G_LAB(general), G_REG(t5), G_UINT((uintptr_t)e[w].shape));
            G_EMIT(MIR_MOV, G_REG(t3), G_MEM(g->ctx, offsetof(JSContext, rt)));
            G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSRuntime, proto_epoch), t3, 0, 1));
            G_EMIT(MIR_BNE, G_LAB(general), G_REG(t3), G_UINT(e[w].epoch));
            G_EMIT(MIR_MOV, G_REG(t5), G_UINT((uintptr_t)e[w].holder));
            G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t5, offsetof(JSObject, prop)));
            G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT((int64_t)e[w].idx * (int64_t)sizeof(JSProperty)));
            G_EMIT(MIR_JMP, G_LAB(hit_end));
            MIR_append_insn(g->c, g->func, general);
        }
    }

    /* an object */
    G_EMIT(MIR_URSH, G_REG(t3), G_REG(obj), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT((uint16_t)JS_TAG_OBJECT));
    /* the site's byte: 1 + the property's index in the shape */
    G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)g->b));
    G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSFunctionBytecode, ic)));
    G_EMIT(MIR_BEQ, G_LAB(miss), G_REG(t3), G_INT(0));
    G_EMIT(MIR_MOV, G_REG(t6), MIR_new_mem_op(g->c, MIR_T_U8, pc_after, t3, 0, 1));
    G_EMIT(MIR_SUB, G_REG(t6), G_REG(t6), G_INT(1)); /* the index, or -1 */
    /* p, its shape, and the index under prop_count */
    G_EMIT(MIR_LSH, G_REG(t4), G_REG(obj), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(t4), G_REG(t4), G_INT(16));
    G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_I32, offsetof(JSShape, prop_count), t5, 0, 1));
    G_EMIT(MIR_UBGE, G_LAB(own_miss), G_REG(t6), G_REG(t3));
    /* the shape's property: after the hash table of prop_hash_mask + 1 words */
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSShape, prop_hash_mask), t5, 0, 1));
    G_EMIT(MIR_ADD, G_REG(t3), G_REG(t3), G_INT(1));
    G_EMIT(MIR_LSH, G_REG(t3), G_REG(t3), G_INT(2));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT(offsetof(JSShape, hash_table)));
    G_EMIT(MIR_LSH, G_REG(t3), G_REG(t6), G_INT(3)); /* sizeof(JSShapeProperty) == 8 */
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSShapeProperty, atom), t5, 0, 1));
    G_EMIT(MIR_BNE, G_LAB(own_miss), G_REG(t3), G_UINT(atom));
    MIR_append_insn(g->c, g->func, found);
    /* the flags: the high 6 bits of the first word */
    G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, 0, t5, 0, 1));
    G_EMIT(MIR_URSH, G_REG(t3), G_REG(t3), G_INT(26));
    if (write) {
        G_EMIT(MIR_AND, G_REG(t3), G_REG(t3), G_INT(JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(JS_PROP_WRITABLE));
    } else {
        G_EMIT(MIR_AND, G_REG(t3), G_REG(t3), G_INT(JS_PROP_TMASK));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(0));
    }
    /* &p->prop[index].u.value */
    G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, prop)));
    G_EMIT(MIR_MUL, G_REG(t3), G_REG(t6), G_INT(sizeof(JSProperty)));
    G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
    if (!write) {
        MIR_label_t done = jit_new_label(g), way[JS_PIC_WAYS], hit = jit_new_label(g);
        int w;
        G_EMIT(MIR_JMP, G_LAB(done));
        MIR_append_insn(g->c, g->func, own_miss);
        /* the byte 255 marks a site with prototype entries: their index, 1 + the
           first entry, is in the two bytes 4 before the end of the instruction */
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t6), G_INT(254));
        G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)g->b));
        G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSFunctionBytecode, ic)));
        G_EMIT(MIR_MOV, G_REG(t6), MIR_new_mem_op(g->c, MIR_T_U16, pc_after - 4, t3, 0, 1));
        G_EMIT(MIR_SUB, G_REG(t6), G_REG(t6), G_INT(1));
        G_EMIT(MIR_MOV, G_REG(t3), G_UINT((uintptr_t)g->b));
        G_EMIT(MIR_MOV, G_REG(t5), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSFunctionBytecode, pic_count), t3, 0, 1));
        G_EMIT(MIR_UBGE, G_LAB(miss), G_REG(t6), G_REG(t5));
        G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t3, offsetof(JSFunctionBytecode, pic)));
        G_EMIT(MIR_MUL, G_REG(t6), G_REG(t6), G_INT(sizeof(JSPropIC)));
        G_EMIT(MIR_ADD, G_REG(t6), G_REG(t6), G_REG(t3)); /* the site's first entry */
        /* the entry for the object's shape */
        G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
        for (w = 0; w < JS_PIC_WAYS; w++) {
            way[w] = jit_new_label(g);
            G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t6, w * sizeof(JSPropIC) + offsetof(JSPropIC, shape)));
            G_EMIT(MIR_BEQ, G_LAB(way[w]), G_REG(t3), G_REG(t5));
        }
        G_EMIT(MIR_JMP, G_LAB(miss));
        for (w = 0; w < JS_PIC_WAYS; w++) {
            MIR_append_insn(g->c, g->func, way[w]);
            if (w)
                G_EMIT(MIR_ADD, G_REG(t6), G_REG(t6), G_INT(w * sizeof(JSPropIC)));
            G_EMIT(MIR_JMP, G_LAB(hit));
        }
        MIR_append_insn(g->c, g->func, hit);
        /* a read entry, recorded before any prototype changed */
        G_EMIT(MIR_MOV, G_REG(t3), G_MEM(t6, offsetof(JSPropIC, to)));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_INT(0));
        G_EMIT(MIR_MOV, G_REG(t3), G_MEM(g->ctx, offsetof(JSContext, rt)));
        G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSRuntime, proto_epoch), t3, 0, 1));
        G_EMIT(MIR_MOV, G_REG(t5), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSPropIC, epoch), t6, 0, 1));
        G_EMIT(MIR_BNE, G_LAB(miss), G_REG(t3), G_REG(t5));
        /* the holder and the property's index in it: then as an own property */
        G_EMIT(MIR_MOV, G_REG(t4), G_MEM(t6, offsetof(JSPropIC, holder)));
        G_EMIT(MIR_MOV, G_REG(t6), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSPropIC, idx), t6, 0, 1));
        G_EMIT(MIR_MOV, G_REG(t5), G_MEM(t4, offsetof(JSObject, shape)));
        G_EMIT(MIR_MOV, G_REG(t3), MIR_new_mem_op(g->c, MIR_T_U32, offsetof(JSShape, prop_hash_mask), t5, 0, 1));
        G_EMIT(MIR_ADD, G_REG(t3), G_REG(t3), G_INT(1));
        G_EMIT(MIR_LSH, G_REG(t3), G_REG(t3), G_INT(2));
        G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
        G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_INT(offsetof(JSShape, hash_table)));
        G_EMIT(MIR_LSH, G_REG(t3), G_REG(t6), G_INT(3));
        G_EMIT(MIR_ADD, G_REG(t5), G_REG(t5), G_REG(t3));
        G_EMIT(MIR_JMP, G_LAB(found));
        MIR_append_insn(g->c, g->func, done);
    }
    MIR_append_insn(g->c, g->func, hit_end);
}

/* the counter of the backward branches: when it runs out, the poll of the
   interrupt handler; an exception goes to the interpreter, thrown at target */
static void jit_poll(JSJitGen *g, int target, MIR_label_t to_bail)
{
    MIR_op_t counter = MIR_new_mem_op(g->c, MIR_T_I32, offsetof(JSContext, interrupt_counter), g->ctx, 0, 1);
    MIR_label_t go_on = jit_new_label(g);

    G_EMIT(MIR_SUBS, counter, counter, G_INT(1));
    G_EMIT(MIR_MOV, G_REG(g->t3), counter);
    G_EMIT(MIR_BGTS, G_LAB(go_on), G_REG(g->t3), G_INT(0));
    MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 4, MIR_new_ref_op(g->c, g->j->proto_poll),
                                                     MIR_new_ref_op(g->c, g->j->import_poll),
                                                     G_REG(g->t3), G_REG(g->ctx)));
    G_EMIT(MIR_BEQ, G_LAB(go_on), G_REG(g->t3), G_INT(0));
    /* 2: new type feedback, the interpreter goes on at target (no exception) */
    G_EMIT(MIR_BEQ, G_LAB(to_bail), G_REG(g->t3), G_INT(2));
    G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_U8, offsetof(JSInterpFrame, throwing), g->f, 0, 1), G_INT(1));
    G_EMIT(MIR_JMP, G_LAB(to_bail));
    MIR_append_insn(g->c, g->func, go_on);
}

/* the branch to target, from the instruction at pos: a backward one polls */
static void jit_branch(JSJitGen *g, MIR_insn_code_t code, MIR_reg_t r, int pos, int target, uint16_t *lv, int level, MIR_label_t *poll_bail, int *poll_target)
{
    (void)lv;
    if (target <= pos) {
        /* through the poll: on the backward path the counter goes down */
        MIR_label_t through = jit_new_label(g), after = jit_new_label(g);
        if (code == MIR_JMP) {
            jit_poll(g, target, poll_bail[0]);
            G_EMIT(MIR_JMP, G_LAB(g->labels[target]));
        } else {
            G_EMIT(code, G_LAB(through), G_REG(r), G_INT(0));
            G_EMIT(MIR_JMP, G_LAB(after));
            MIR_append_insn(g->c, g->func, through);
            jit_poll(g, target, poll_bail[0]);
            G_EMIT(MIR_JMP, G_LAB(g->labels[target]));
            MIR_append_insn(g->c, g->func, after);
        }
        *poll_target = target;
    } else if (code == MIR_JMP) {
        G_EMIT(MIR_JMP, G_LAB(g->labels[target]));
    } else {
        G_EMIT(code, G_LAB(g->labels[target]), G_REG(r), G_INT(0));
    }
}

/* the value of a local or argument load, by opcode: 1 local, 2 argument, 0 neither;
   *idx is its index and *kind is 0 get, 1 put, 2 set */
static int jit_var_op(const uint8_t *p, int *idx, int *kind)
{
    int op = p[0];
    switch (op) {
    case OP_get_loc: *idx = get_u16(p + 1); *kind = 0; return 1;
    case OP_put_loc: *idx = get_u16(p + 1); *kind = 1; return 1;
    case OP_set_loc: *idx = get_u16(p + 1); *kind = 2; return 1;
    case OP_get_loc8: *idx = p[1]; *kind = 0; return 1;
    case OP_put_loc8: *idx = p[1]; *kind = 1; return 1;
    case OP_set_loc8: *idx = p[1]; *kind = 2; return 1;
    case OP_get_loc0: case OP_get_loc1: case OP_get_loc2: case OP_get_loc3:
        *idx = op - OP_get_loc0; *kind = 0; return 1;
    case OP_put_loc0: case OP_put_loc1: case OP_put_loc2: case OP_put_loc3:
        *idx = op - OP_put_loc0; *kind = 1; return 1;
    case OP_set_loc0: case OP_set_loc1: case OP_set_loc2: case OP_set_loc3:
        *idx = op - OP_set_loc0; *kind = 2; return 1;
    case OP_get_arg: *idx = get_u16(p + 1); *kind = 0; return 2;
    case OP_put_arg: *idx = get_u16(p + 1); *kind = 1; return 2;
    case OP_set_arg: *idx = get_u16(p + 1); *kind = 2; return 2;
    case OP_get_arg0: case OP_get_arg1: case OP_get_arg2: case OP_get_arg3:
        *idx = op - OP_get_arg0; *kind = 0; return 2;
    case OP_put_arg0: case OP_put_arg1: case OP_put_arg2: case OP_put_arg3:
        *idx = op - OP_put_arg0; *kind = 1; return 2;
    case OP_set_arg0: case OP_set_arg1: case OP_set_arg2: case OP_set_arg3:
        *idx = op - OP_set_arg0; *kind = 2; return 2;
    default:
        return 0;
    }
}

/* a comparison of two small integers, as the condition of a MIR branch that is
   taken when the comparison is false; 0 if the opcode is not one */
/* where JSObject keeps its is_HTMLDDA bit, found at start-up (a bit-field has no offsetof) */
static int js_jit_htmldda_off = -1, js_jit_htmldda_mask;

static void js_jit_find_htmldda(void)
{
    JSObject o;
    const uint8_t *bytes = (const uint8_t *)&o;
    size_t i;
    memset(&o, 0, sizeof(o));
    o.is_HTMLDDA = 1;
    for (i = 0; i < sizeof(o); i++) {
        if (bytes[i]) {
            js_jit_htmldda_off = (int)i;
            js_jit_htmldda_mask = bytes[i];
            return;
        }
    }
}

/* to generic if the object in reg is an IsHTMLDDA object; tmp is clobbered */
static void jit_if_htmldda(JSJitGen *g, MIR_reg_t reg, MIR_reg_t tmp, MIR_label_t generic)
{
    if (js_jit_htmldda_off < 0) {
        G_EMIT(MIR_JMP, G_LAB(generic));
        return;
    }
    G_EMIT(MIR_LSH, G_REG(tmp), G_REG(reg), G_INT(16));
    G_EMIT(MIR_RSH, G_REG(tmp), G_REG(tmp), G_INT(16));
    G_EMIT(MIR_MOV, G_REG(tmp), MIR_new_mem_op(g->c, MIR_T_U8, js_jit_htmldda_off, tmp, 0, 1));
    G_EMIT(MIR_AND, G_REG(tmp), G_REG(tmp), G_INT(js_jit_htmldda_mask));
    G_EMIT(MIR_BNE, G_LAB(generic), G_REG(tmp), G_INT(0));
}

/* ==, !=, === and !== between values whose answer is their identity: integers,
   booleans, null, undefined and objects (null == undefined too). The answer, 0 or
   1, in res (t5 or t6); any other pair, as ints against booleans or a float, to
   generic. The values stay on the stack, with their references */
static void jit_eq_simple(JSJitGen *g, int op, MIR_reg_t a, MIR_reg_t b, MIR_reg_t res, MIR_label_t generic)
{
    MIR_label_t same = jit_new_label(g), done = jit_new_label(g), str = jit_new_label(g);
    MIR_label_t after = jit_new_label(g);
    MIR_reg_t t3 = g->t3, t4 = g->t4;
    bool loose = op == OP_eq || op == OP_neq, neg = op == OP_neq || op == OP_strict_neq;

    /* a tag of 0 to 3 or JS_TAG_OBJECT (0xffff): (tag + 1) & 0xffff is at most 4 */
    G_EMIT(MIR_URSH, G_REG(t3), G_REG(a), G_INT(48));
    G_EMIT(MIR_ADD, G_REG(res), G_REG(t3), G_INT(1));
    G_EMIT(MIR_AND, G_REG(res), G_REG(res), G_INT(0xffff));
    G_EMIT(MIR_UBGT, G_LAB(str), G_REG(res), G_INT(4));
    G_EMIT(MIR_URSH, G_REG(t4), G_REG(b), G_INT(48));
    G_EMIT(MIR_ADD, G_REG(res), G_REG(t4), G_INT(1));
    G_EMIT(MIR_AND, G_REG(res), G_REG(res), G_INT(0xffff));
    G_EMIT(MIR_UBGT, G_LAB(generic), G_REG(res), G_INT(4));
    G_EMIT(MIR_JMP, G_LAB(after));
    /* two flat strings (== and === alike): the same string, or different lengths,
       or two different atoms (an atom is the only string of its contents) decide;
       other pairs compare their characters in the helper */
    MIR_append_insn(g->c, g->func, str);
    G_EMIT(MIR_BNE, G_LAB(generic), G_REG(t3), G_INT((uint16_t)JS_TAG_STRING));
    G_EMIT(MIR_URSH, G_REG(t4), G_REG(b), G_INT(48));
    G_EMIT(MIR_BNE, G_LAB(generic), G_REG(t4), G_INT((uint16_t)JS_TAG_STRING));
    G_EMIT(MIR_BEQ, G_LAB(same), G_REG(a), G_REG(b));
    {
        MIR_label_t differ = jit_new_label(g);
        G_EMIT(MIR_LSH, G_REG(t3), G_REG(a), G_INT(16));
        G_EMIT(MIR_RSH, G_REG(t3), G_REG(t3), G_INT(16));
        G_EMIT(MIR_LSH, G_REG(t4), G_REG(b), G_INT(16));
        G_EMIT(MIR_RSH, G_REG(t4), G_REG(t4), G_INT(16));
        G_EMIT(MIR_MOV, G_REG(res), MIR_new_mem_op(g->c, MIR_T_U32, 0, t3, 0, 1));
        G_EMIT(MIR_XOR, G_REG(res), G_REG(res), MIR_new_mem_op(g->c, MIR_T_U32, 0, t4, 0, 1));
        G_EMIT(MIR_AND, G_REG(res), G_REG(res), G_INT(0x7fffffff));
        G_EMIT(MIR_BNE, G_LAB(differ), G_REG(res), G_INT(0));
        /* the same length: two string atoms (atom_type, the top 2 bits of the second
           word, JS_ATOM_TYPE_STRING) differ; the string of a symbol (its description)
           is an atom of another type, which can have the contents of a string atom */
        G_EMIT(MIR_MOV, G_REG(res), MIR_new_mem_op(g->c, MIR_T_U32, 4, t3, 0, 1));
        G_EMIT(MIR_URSH, G_REG(res), G_REG(res), G_INT(30));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(res), G_INT(JS_ATOM_TYPE_STRING));
        G_EMIT(MIR_MOV, G_REG(res), MIR_new_mem_op(g->c, MIR_T_U32, 4, t4, 0, 1));
        G_EMIT(MIR_URSH, G_REG(res), G_REG(res), G_INT(30));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(res), G_INT(JS_ATOM_TYPE_STRING));
        MIR_append_insn(g->c, g->func, differ);
        G_EMIT(MIR_MOV, G_REG(res), G_INT(neg));
        G_EMIT(MIR_JMP, G_LAB(done));
    }
    MIR_append_insn(g->c, g->func, after);
    if (loose) {
        MIR_label_t a_not_nullish = jit_new_label(g), both = jit_new_label(g), unequal = jit_new_label(g);
        G_EMIT(MIR_BEQ, G_LAB(same), G_REG(t3), G_REG(t4));
        /* null and undefined, in either order, are equal; an object is not equal to
           either, unless it is an IsHTMLDDA object; any other mix needs the conversions */
        G_EMIT(MIR_SUB, G_REG(res), G_REG(t3), G_INT(JS_TAG_NULL));
        G_EMIT(MIR_UBGT, G_LAB(a_not_nullish), G_REG(res), G_INT(JS_TAG_UNDEFINED - JS_TAG_NULL));
        G_EMIT(MIR_SUB, G_REG(res), G_REG(t4), G_INT(JS_TAG_NULL));
        G_EMIT(MIR_UBLE, G_LAB(both), G_REG(res), G_INT(JS_TAG_UNDEFINED - JS_TAG_NULL));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(t4), G_INT((uint16_t)JS_TAG_OBJECT));
        jit_if_htmldda(g, b, res, generic);
        G_EMIT(MIR_JMP, G_LAB(unequal));
        MIR_append_insn(g->c, g->func, a_not_nullish);
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(t3), G_INT((uint16_t)JS_TAG_OBJECT));
        G_EMIT(MIR_SUB, G_REG(res), G_REG(t4), G_INT(JS_TAG_NULL));
        G_EMIT(MIR_UBGT, G_LAB(generic), G_REG(res), G_INT(JS_TAG_UNDEFINED - JS_TAG_NULL));
        jit_if_htmldda(g, a, res, generic);
        MIR_append_insn(g->c, g->func, unequal);
        G_EMIT(MIR_MOV, G_REG(res), G_INT(neg));
        G_EMIT(MIR_JMP, G_LAB(done));
        MIR_append_insn(g->c, g->func, both);
        G_EMIT(MIR_MOV, G_REG(res), G_INT(!neg));
        G_EMIT(MIR_JMP, G_LAB(done));
    }
    MIR_append_insn(g->c, g->func, same);
    G_EMIT(neg ? MIR_NE : MIR_EQ, G_REG(res), G_REG(a), G_REG(b));
    MIR_append_insn(g->c, g->func, done);
}

static MIR_insn_code_t jit_cmp_false(int cmp)
{
    switch (cmp) {
    case OP_lt: return MIR_BGES;
    case OP_lte: return MIR_BGTS;
    case OP_gt: return MIR_BLES;
    case OP_gte: return MIR_BLTS;
    case OP_eq: case OP_strict_eq: return MIR_BNES;
    case OP_neq: case OP_strict_neq: return MIR_BEQS;
    default: return 0;
    }
}

/* the same comparison, as a MIR instruction that sets 1 or 0 */
static MIR_insn_code_t jit_cmp_set(int cmp)
{
    switch (cmp) {
    case OP_lt: return MIR_LTS;
    case OP_lte: return MIR_LES;
    case OP_gt: return MIR_GTS;
    case OP_gte: return MIR_GES;
    case OP_eq: case OP_strict_eq: return MIR_EQS;
    case OP_neq: case OP_strict_neq: return MIR_NES;
    default: return 0;
    }
}

/* a value just pushed in slot k (in reg) that the frame keeps alive (a local, an
   argument, a closure variable, this): borrowed, without its own reference, until
   an instruction keeps it or hands it over; owned at once before a jump target */
static void jit_push_borrowed(JSJitGen *g, MIR_reg_t reg, int next)
{
    if (next < g->b->byte_code_len && g->jt[next])
        jit_call_dup(g, reg);
    else
        g->out_kind = JK_BORROWED;
}

/* translates the instruction at pos; returns 0 if it fell through to the next one */
/* the double in d as a number JSValue in slot k, as js_number() makes it: an
   int when d is one (not -0), a float otherwise */
static void jit_store_number(JSJitGen *g, int k, MIR_reg_t d)
{
    MIR_label_t is_float = jit_new_label(g), done = jit_new_label(g);

    G_EMIT(MIR_D2I, G_REG(g->t4), G_REG(d));
    G_EMIT(MIR_EXT32, G_REG(g->t3), G_REG(g->t4));
    G_EMIT(MIR_BNE, G_LAB(is_float), G_REG(g->t3), G_REG(g->t4));
    G_EMIT(MIR_I2D, G_REG(g->d2), G_REG(g->t4));
    G_EMIT(MIR_DBNE, G_LAB(is_float), G_REG(g->d2), G_REG(d));
    {
        MIR_label_t not_zero = jit_new_label(g);
        G_EMIT(MIR_BNE, G_LAB(not_zero), G_REG(g->t4), G_INT(0));
        /* zero: -0 stays a float */
        G_EMIT(MIR_DMOV, G_DSLOT(k), G_REG(d));
        G_EMIT(MIR_MOV, G_REG(g->t3), G_MSLOT(k));
        G_EMIT(MIR_BLT, G_LAB(is_float), G_REG(g->t3), G_INT(0));
        MIR_append_insn(g->c, g->func, not_zero);
    }
    G_EMIT(MIR_UEXT32, G_REG(g->t4), G_REG(g->t4));
    G_EMIT(MIR_MOV, G_SLOT(k), G_REG(g->t4));
    G_EMIT(MIR_JMP, G_LAB(done));
    MIR_append_insn(g->c, g->func, is_float);
    jit_store_float(g, k, d);
    MIR_append_insn(g->c, g->func, done);
}

static JSValue js_math_min_max(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv, int magic);

/* a call (method: this under the function) with argc arguments. A C function of
   numbers, as most of Math is (cproto f_f or f_f_f, with number arguments), is
   called directly with doubles, and Math.min or Math.max of two ints is done
   here; anything else goes to js_jit_op_call(). These C functions cannot throw,
   look at the stack or allocate, so the frame that the call would push is not
   needed. */
static void jit_call(JSJitGen *g, int level, int next, int argc, int method)
{
    MIR_reg_t t1 = g->t1, t2 = g->t2;
    int fk = level - argc - 1, first = fk - method;

    if (argc == 1 || argc == 2) {
        MIR_label_t generic = jit_new_label(g), out = jit_new_label(g), minmax = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(fk));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
        G_EMIT(MIR_LSH, G_REG(g->t5), G_REG(t1), G_INT(16));
        G_EMIT(MIR_RSH, G_REG(g->t5), G_REG(g->t5), G_INT(16));
        G_EMIT(MIR_MOV, G_REG(g->t3),
               MIR_new_mem_op(g->c, MIR_T_U16, offsetof(JSObject, class_id), g->t5, 0, 1));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(g->t3), G_INT(JS_CLASS_C_FUNCTION));
        G_EMIT(MIR_MOV, G_REG(g->t3),
               MIR_new_mem_op(g->c, MIR_T_U8, offsetof(JSObject, u.cfunc.cproto), g->t5, 0, 1));
        G_EMIT(MIR_MOV, G_REG(g->t6), G_MEM(g->t5, offsetof(JSObject, u.cfunc.c_function)));
        if (argc == 2)
            G_EMIT(MIR_BEQ, G_LAB(minmax), G_REG(g->t3), G_INT(JS_CFUNC_generic_magic));
        G_EMIT(MIR_BNE, G_LAB(generic), G_REG(g->t3), G_INT(argc == 1 ? JS_CFUNC_f_f : JS_CFUNC_f_f_f));
        /* the arguments as doubles; a slot of raw bits gets its value back on the way out */
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - argc));
        if (argc == 1) {
            jit_load_number(g, level - 1, t2, g->d1, generic);
            MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 4, MIR_new_ref_op(g->c, g->j->proto_ff),
                                                             G_REG(g->t6), G_REG(g->d1), G_REG(g->d1)));
        } else {
            G_EMIT(MIR_MOV, G_REG(g->t4), G_SLOT(level - 1));
            G_EMIT(MIR_MOV, G_REG(t1), G_REG(g->t4));
            jit_load_numbers(g, level - 2, t2, t1, generic);
            MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 5, MIR_new_ref_op(g->c, g->j->proto_fff),
                                                             G_REG(g->t6), G_REG(g->d1), G_REG(g->d1), G_REG(g->d2)));
        }
        /* the function and this: numbers need no free */
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(fk));
        jit_free_slot(g, t1, fk);
        if (method) {
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(first));
            jit_free_slot(g, t1, first);
        }
        jit_store_number(g, first, g->d1);
        G_EMIT(MIR_JMP, G_LAB(out));
        if (argc == 2) {
            /* Math.min and Math.max of two ints */
            MIR_append_insn(g->c, g->func, minmax);
            G_EMIT(MIR_BNE, G_LAB(generic), G_REG(g->t6), G_UINT((uintptr_t)js_math_min_max));
            G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 2));
            G_EMIT(MIR_MOV, G_REG(g->t4), G_SLOT(level - 1));
            jit_need_ints(g, t2, g->t4, generic);
            G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t2));
            G_EMIT(MIR_EXT32, G_REG(g->t4), G_REG(g->t4));
            G_EMIT(MIR_MOV, G_REG(g->t3),
                   MIR_new_mem_op(g->c, MIR_T_I16, offsetof(JSObject, u.cfunc.magic), g->t5, 0, 1));
            {
                MIR_label_t is_max = jit_new_label(g), keep = jit_new_label(g);
                G_EMIT(MIR_BNE, G_LAB(is_max), G_REG(g->t3), G_INT(0));
                G_EMIT(MIR_BLE, G_LAB(keep), G_REG(t2), G_REG(g->t4));
                G_EMIT(MIR_MOV, G_REG(t2), G_REG(g->t4));
                G_EMIT(MIR_JMP, G_LAB(keep));
                MIR_append_insn(g->c, g->func, is_max);
                G_EMIT(MIR_BGE, G_LAB(keep), G_REG(t2), G_REG(g->t4));
                G_EMIT(MIR_MOV, G_REG(t2), G_REG(g->t4));
                MIR_append_insn(g->c, g->func, keep);
            }
            G_EMIT(MIR_UEXT32, G_REG(t2), G_REG(t2));
            G_EMIT(MIR_MOV, G_REG(g->t4), G_REG(t2));
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(fk));
            jit_free_slot(g, t1, fk);
            if (method) {
                G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(first));
                jit_free_slot(g, t1, first);
            }
            G_EMIT(MIR_MOV, G_SLOT(first), G_REG(g->t4));
            G_EMIT(MIR_JMP, G_LAB(out));
        }
        MIR_append_insn(g->c, g->func, generic);
        jit_helper(g, JIT_H_CALL, level, next, 2, G_INT(argc), G_INT(method));
        MIR_append_insn(g->c, g->func, out);
        return;
    }
    jit_helper(g, JIT_H_CALL, level, next, 2, G_INT(argc), G_INT(method));
}

static void jit_insn(JSJitGen *g, uint16_t *lv, int pos, int size, MIR_label_t *poll_bail, int *poll_target)
{
    const uint8_t *p = g->b->byte_code_buf + pos;
    int op = p[0], level = lv[pos], idx, kind, var;
    MIR_label_t bail = jit_new_label(g);
    int bail_used = 0;
    /* the slow path of an operator: its C function, then the next instruction */
    MIR_label_t slow = jit_new_label(g);
    int use_slow = 0;
    MIR_reg_t t1 = g->t1, t2 = g->t2;
    int next = pos + size;

    g->pos = pos;
    g->out_kind = 0;

    /* borrowed slots: an instruction that only pushes keeps them; one of those
       that read their operands without keeping them (and give them their own
       reference on the paths that hand them over) keeps those it consumes; every
       other instruction needs all of them owned */
    switch (op) {
    case OP_push_minus1: case OP_push_0: case OP_push_1: case OP_push_2: case OP_push_3:
    case OP_push_4: case OP_push_5: case OP_push_6: case OP_push_7:
    case OP_push_i8: case OP_push_i16: case OP_push_i32: case OP_push_const: case OP_push_const8:
    case OP_undefined: case OP_null: case OP_push_false: case OP_push_true:
    case OP_get_loc: case OP_get_loc8: case OP_get_loc0: case OP_get_loc1: case OP_get_loc2: case OP_get_loc3:
    case OP_get_arg: case OP_get_arg0: case OP_get_arg1: case OP_get_arg2: case OP_get_arg3:
    case OP_get_loc_check: case OP_push_this:
    case OP_get_var_ref: case OP_get_var_ref0: case OP_get_var_ref1:
    case OP_get_var_ref2: case OP_get_var_ref3:
        /* before a jump target, where the slots must be owned (every instruction
           ends with its jump to the next one) */
        if (next < g->b->byte_code_len && g->jt[next])
            jit_own_slots_now(g, level);
        break;
    case OP_get_field: case OP_get_length: case OP_lnot: case OP_neg:
    case OP_drop: case OP_is_null: case OP_is_undefined: case OP_is_undefined_or_null:
    case OP_if_false: case OP_if_true: case OP_if_false8: case OP_if_true8:
        jit_own_slots_now(g, level - 1);
        break;
    case OP_eq: case OP_neq: case OP_strict_eq: case OP_strict_neq:
    case OP_lt: case OP_lte: case OP_gt: case OP_gte: case OP_cmp_if_false8:
    case OP_add: case OP_sub: case OP_mul: case OP_div: case OP_mod:
    case OP_and: case OP_or: case OP_xor: case OP_shl: case OP_sar:
    case OP_get_array_el:
        jit_own_slots_now(g, level - 2);
        break;
    default:
        jit_own_slots_now(g, level);
        break;
    }

    /* the bailout of this instruction, after its code */
#define BAIL_LAB() (bail_used = 1, G_LAB(bail))
#define BAIL_HERE() G_EMIT(MIR_JMP, BAIL_LAB())
    var = jit_var_op(p, &idx, &kind);
    if (var) {
        MIR_op_t slot = var == 1 ? G_VAR(idx) : G_ARG(idx);
        if (kind == 0) {
            /* borrowed: the reference comes later, if the value is kept */
            G_EMIT(MIR_MOV, G_REG(t1), slot);
            G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
            if (next < g->b->byte_code_len && g->jt[next])
                jit_call_dup(g, t1);
            else
                g->out_kind = JK_BORROWED;
        } else {
            G_EMIT(MIR_MOV, G_REG(t2), slot);
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
            G_EMIT(MIR_MOV, var == 1 ? G_VAR(idx) : G_ARG(idx), G_REG(t1));
            if (kind == 2)
                jit_call_dup(g, t1);
            jit_call_free(g, t2);
        }
        goto next_insn;
    }
    switch (op) {
    case OP_push_minus1: case OP_push_0: case OP_push_1: case OP_push_2: case OP_push_3:
    case OP_push_4: case OP_push_5: case OP_push_6: case OP_push_7:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_MKVAL(JS_TAG_INT, op - OP_push_0)));
        g->out_kind = JK_PRIM;
        break;
    case OP_push_i8:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_MKVAL(JS_TAG_INT, (int8_t)p[1])));
        g->out_kind = JK_PRIM;
        break;
    case OP_push_i16:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_MKVAL(JS_TAG_INT, (int16_t)get_u16(p + 1))));
        g->out_kind = JK_PRIM;
        break;
    case OP_push_i32:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_MKVAL(JS_TAG_INT, (int32_t)get_u32(p + 1))));
        g->out_kind = JK_PRIM;
        break;
    case OP_push_const:
    case OP_push_const8: {
        JSValue v = g->b->cpool[op == OP_push_const ? get_u32(p + 1) : p[1]];
        if (JS_VALUE_HAS_REF_COUNT(v))
            goto bail_now;
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(v));
        g->out_kind = JK_PRIM;
        break;
    }
    case OP_undefined:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_UNDEFINED));
        g->out_kind = JK_PRIM | JK_UNDEF;
        break;
    case OP_null:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_NULL));
        g->out_kind = JK_PRIM | JK_NULL;
        break;
    case OP_push_false:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_FALSE));
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    case OP_push_true:
        G_EMIT(MIR_MOV, G_SLOT(level), G_UINT(JS_TRUE));
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    case OP_call0: case OP_call1: case OP_call2: case OP_call3:
        jit_call(g, level, next, op - OP_call0, 0);
        break;
    case OP_call:
        jit_call(g, level, next, get_u16(p + 1), 0);
        break;
    case OP_call_method:
        jit_call(g, level, next, get_u16(p + 1), 1);
        break;
    case OP_tail_call:
    case OP_tail_call_method: {
        /* a call, then return: the interpreter's tail call when the stack is deep */
        int argc = get_u16(p + 1), method = op == OP_tail_call_method;
        if (g->b->is_strict_mode) {
            MIR_label_t ok = jit_new_label(g);
            G_EMIT(MIR_MOV, G_REG(g->t3), G_MEM(g->f, offsetof(JSInterpFrame, local_buf)));
            G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->ctx, offsetof(JSContext, rt)));
            G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t4, offsetof(JSRuntime, tail_limit)));
            G_EMIT(MIR_UBGE, G_LAB(ok), G_REG(g->t3), G_REG(g->t4));
            jit_bail(g, pos, level);
            MIR_append_insn(g->c, g->func, ok);
        }
        jit_helper(g, JIT_H_CALL, level, next, 2, G_INT(argc), G_INT(method));
        G_EMIT(MIR_ADD, G_REG(g->t4), G_REG(g->stack),
               G_INT((int64_t)(level - argc - method) * sizeof(JSValue)));
        G_EMIT(MIR_MOV, G_MEM(g->f, offsetof(JSInterpFrame, jit_sp)), G_REG(g->t4));
        MIR_append_insn(g->c, g->func, MIR_new_ret_insn(g->c, 1, G_UINT((uintptr_t)&js_jit_return_op)));
        break;
    }
    case OP_get_field:
    case OP_get_field2: {
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        jit_ic_probe(g, t1, next, get_u32(p + 1), false, miss);
        G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t5, 0));
        jit_call_dup(g, t2);
        if (op == OP_get_field2) {
            G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t2));
        } else {
            G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(t2));
            jit_free_slot(g, t1, level - 1);
        }
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_helper(g, JIT_H_GET_FIELD, level, next, 1, G_INT(op == OP_get_field2), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_put_field: {
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        jit_ic_probe(g, t1, next, get_u32(p + 1), true, miss);
        G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t5, 0));
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_MEM(g->t5, 0), G_REG(g->t6));
        jit_call_free(g, t2);
        jit_call_free(g, t1);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_put_field_add(g, t1, level, next, out);
        jit_helper(g, JIT_H_PUT_FIELD, level, next, 0, G_INT(0), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_get_loc_field:
    case OP_get_arg_field: {
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), op == OP_get_loc_field ? G_VAR(p[5]) : G_ARG(p[5]));
        jit_ic_probe(g, t1, next, get_u32(p + 1), false, miss);
        G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t5, 0));
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t2));
        jit_call_dup(g, t2);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        G_EMIT(MIR_MOV, G_REG(t1), op == OP_get_loc_field ? G_VAR(p[5]) : G_ARG(p[5]));
        jit_helper(g, JIT_H_GET_LOC_FIELD, level, next, 1, G_REG(t1), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_get_var_undef:
    case OP_get_var: {
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g);
        jit_global_probe(g, next, get_u32(p + 1), false, miss);
        G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t5, 0));
        jit_call_dup(g, t2);
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t2));
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_helper(g, JIT_H_GET_VAR, level, next, 1, G_INT(op - OP_get_var_undef), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
        break;
    case OP_put_var:
    case OP_put_var_init:
        if (op == OP_put_var) {
            MIR_label_t miss = jit_new_label(g), out = jit_new_label(g);
            jit_global_probe(g, next, get_u32(p + 1), true, miss);
            G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t5, 0));
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
            G_EMIT(MIR_MOV, G_MEM(g->t5, 0), G_REG(t1));
            jit_call_free(g, t2);
            G_EMIT(MIR_JMP, G_LAB(out));
            MIR_append_insn(g->c, g->func, miss);
            jit_helper(g, JIT_H_PUT_VAR, level, next, 1, G_INT(0), G_INT(0));
            MIR_append_insn(g->c, g->func, out);
            break;
        }
        jit_helper(g, JIT_H_PUT_VAR, level, next, 1, G_INT(op - OP_put_var), G_INT(0));
        break;
    case OP_get_var_ref: case OP_get_var_ref0: case OP_get_var_ref1:
    case OP_get_var_ref2: case OP_get_var_ref3:
    case OP_put_var_ref: case OP_put_var_ref0: case OP_put_var_ref1:
    case OP_put_var_ref2: case OP_put_var_ref3:
    case OP_set_var_ref: case OP_set_var_ref0: case OP_set_var_ref1:
    case OP_set_var_ref2: case OP_set_var_ref3: {
        /* a closure variable: through var_refs[idx]->pvalue */
        int k = op == OP_get_var_ref || op == OP_put_var_ref || op == OP_set_var_ref ? get_u16(p + 1) :
            op <= OP_get_var_ref3 && op >= OP_get_var_ref0 ? op - OP_get_var_ref0 :
            op <= OP_put_var_ref3 && op >= OP_put_var_ref0 ? op - OP_put_var_ref0 : op - OP_set_var_ref0;
        int what = op == OP_get_var_ref || (op >= OP_get_var_ref0 && op <= OP_get_var_ref3) ? 0 :
            op == OP_put_var_ref || (op >= OP_put_var_ref0 && op <= OP_put_var_ref3) ? 1 : 2;
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->f, offsetof(JSInterpFrame, var_refs)));
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t4, (int64_t)k * sizeof(JSVarRef *)));
        G_EMIT(MIR_MOV, G_REG(g->t4), G_MEM(g->t4, offsetof(JSVarRef, pvalue)));
        if (what == 0) {
            G_EMIT(MIR_MOV, G_REG(t1), G_MEM(g->t4, 0));
            G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
            jit_push_borrowed(g, t1, next);
        } else {
            G_EMIT(MIR_MOV, G_REG(t2), G_MEM(g->t4, 0));
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
            G_EMIT(MIR_MOV, G_MEM(g->t4, 0), G_REG(t1));
            if (what == 2)
                jit_call_dup(g, t1);
            jit_call_free(g, t2);
        }
        break;
    }
    case OP_push_this:
        /* an object, or any value in strict mode: the interpreter does the rest */
        G_EMIT(MIR_MOV, G_REG(t1), G_MEM(g->f, offsetof(JSInterpFrame, this_obj)));
        if (!g->b->is_strict_mode) {
            G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
            G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
        }
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
        jit_push_borrowed(g, t1, next);
        break;
    case OP_set_loc_uninitialized:
        G_EMIT(MIR_MOV, G_REG(t2), G_VAR(get_u16(p + 1)));
        G_EMIT(MIR_MOV, G_VAR(get_u16(p + 1)), G_UINT(JS_UNINITIALIZED));
        jit_call_free(g, t2);
        break;
    case OP_get_loc_check:
        /* an uninitialized let throws: the interpreter does that */
        G_EMIT(MIR_MOV, G_REG(t1), G_VAR(get_u16(p + 1)));
        G_EMIT(MIR_BEQ, BAIL_LAB(), G_REG(t1), G_UINT(JS_UNINITIALIZED));
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
        jit_push_borrowed(g, t1, next);
        break;
    case OP_put_loc_check:
    case OP_put_loc_check_init:
        G_EMIT(MIR_MOV, G_REG(t2), G_VAR(get_u16(p + 1)));
        G_EMIT(op == OP_put_loc_check ? MIR_BEQ : MIR_BNE, BAIL_LAB(), G_REG(t2), G_UINT(JS_UNINITIALIZED));
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_VAR(get_u16(p + 1)), G_REG(t1));
        jit_call_free(g, t2);
        break;
    case OP_post_inc:
    case OP_post_dec:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(32));
        G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(g->t3), G_INT(0));
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_ADD, G_REG(t1), G_REG(t1), G_INT(op == OP_post_inc ? 1 : -1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
        break;
    case OP_get_loc0_loc1:
        G_EMIT(MIR_MOV, G_REG(t1), G_VAR(0));
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
        jit_call_dup(g, t1);
        G_EMIT(MIR_MOV, G_REG(t1), G_VAR(1));
        G_EMIT(MIR_MOV, G_SLOT(level + 1), G_REG(t1));
        jit_call_dup(g, t1);
        break;
    case OP_nop:
        break;
    case OP_drop:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        jit_free_slot(g, t1, level - 1);
        break;
    case OP_nip:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t2));
        jit_call_free(g, t1);
        break;
    case OP_dup:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_SLOT(level), G_REG(t1));
        jit_call_dup(g, t1);
        break;
    case OP_swap:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t2));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(t1));
        break;
    case OP_inc_loc:
    case OP_dec_loc:
        /* an integer that does not overflow */
        G_EMIT(MIR_MOV, G_REG(t1), G_VAR(p[1]));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(32));
        G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(g->t3), G_INT(0));
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_ADD, G_REG(t1), G_REG(t1), G_INT(op == OP_inc_loc ? 1 : -1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_VAR(p[1]), G_REG(t1));
        break;
    case OP_inc:
    case OP_dec:
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(32));
        G_EMIT(MIR_BNE, G_LAB(slow), G_REG(g->t3), G_INT(0));
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_ADD, G_REG(t1), G_REG(t1), G_INT(op == OP_inc ? 1 : -1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BNE, G_LAB(slow), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(t1));
        break;
    case OP_add_loc:
        G_EMIT(MIR_MOV, G_REG(t1), G_VAR(p[1]));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        bail_used = 1;
        jit_need_ints(g, t1, t2, bail);
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t2));
        G_EMIT(MIR_ADD, G_REG(t1), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BNE, BAIL_LAB(), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_VAR(p[1]), G_REG(t1));
        break;
    case OP_add:
    case OP_sub:
    case OP_mul:
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_need_ints(g, t1, t2, slow);
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t2));
        G_EMIT(op == OP_add ? MIR_ADD : op == OP_sub ? MIR_SUB : MIR_MUL, G_REG(t1), G_REG(t1), G_REG(t2));
        if (op == OP_mul) /* a zero result may be -0: the slow path decides */
            G_EMIT(MIR_BEQ, G_LAB(slow), G_REG(t1), G_INT(0));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BNE, G_LAB(slow), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
        break;
    case OP_and:
    case OP_or:
    case OP_xor:
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        /* a float whose integer part is an int32 too, as in x | 0 */
        jit_to_int32(g, level - 2, t1, slow);
        jit_to_int32(g, level - 1, t2, slow);
        G_EMIT(op == OP_and ? MIR_AND : op == OP_or ? MIR_OR : MIR_XOR, G_REG(t1), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
        break;
    case OP_shl:
    case OP_sar:
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_to_int32(g, level - 2, t1, slow);
        jit_to_int32(g, level - 1, t2, slow);
        G_EMIT(MIR_AND, G_REG(t2), G_REG(t2), G_INT(31));
        G_EMIT(op == OP_shl ? MIR_LSHS : MIR_RSHS, G_REG(t1), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
        break;
    case OP_eq: case OP_neq: case OP_strict_eq: case OP_strict_neq:
        if (((g->kind[level - 1] | g->kind[level - 2]) & (JK_NULL | JK_UNDEF)) &&
            (op == OP_strict_eq || op == OP_strict_neq || js_jit_htmldda_off >= 0)) {
            /* against null or undefined: the other value alone decides */
            int k = (g->kind[level - 1] & (JK_NULL | JK_UNDEF)) ? level - 2 : level - 1;
            int c = k == level - 2 ? level - 1 : level - 2;
            bool loose = op == OP_eq || op == OP_neq, neg = op == OP_neq || op == OP_strict_neq;
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(k));
            if (!loose) {
                G_EMIT(neg ? MIR_NE : MIR_EQ, G_REG(g->t6), G_REG(t1),
                       G_UINT((g->kind[c] & JK_NULL) ? JS_NULL : JS_UNDEFINED));
            } else {
                /* null, undefined, or an IsHTMLDDA object */
                MIR_label_t yes = jit_new_label(g), no = jit_new_label(g), done = jit_new_label(g);
                G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
                G_EMIT(MIR_SUB, G_REG(g->t4), G_REG(g->t3), G_INT(JS_TAG_NULL));
                G_EMIT(MIR_UBLE, G_LAB(yes), G_REG(g->t4), G_INT(JS_TAG_UNDEFINED - JS_TAG_NULL));
                G_EMIT(MIR_BNE, G_LAB(no), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
                jit_if_htmldda(g, t1, g->t4, yes);
                MIR_append_insn(g->c, g->func, no);
                G_EMIT(MIR_MOV, G_REG(g->t6), G_INT(neg));
                G_EMIT(MIR_JMP, G_LAB(done));
                MIR_append_insn(g->c, g->func, yes);
                G_EMIT(MIR_MOV, G_REG(g->t6), G_INT(!neg));
                MIR_append_insn(g->c, g->func, done);
            }
            G_EMIT(MIR_OR, G_REG(g->t6), G_REG(g->t6), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
            G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(g->t6));
            jit_free_slot(g, t1, k);
            g->out_kind = JK_PRIM | JK_BOOL;
            break;
        }
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_eq_simple(g, op, t1, t2, g->t6, slow);
        G_EMIT(MIR_OR, G_REG(g->t6), G_REG(g->t6), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(g->t6));
        jit_free_slot(g, t1, level - 2);
        jit_free_slot(g, t2, level - 1);
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
        use_slow = 1;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_need_ints(g, t1, t2, slow);
        G_EMIT(jit_cmp_set(op), G_REG(t1), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_OR, G_REG(t1), G_REG(t1), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    case OP_is_null: case OP_is_undefined: case OP_is_undefined_or_null:
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_URSH, G_REG(g->t6), G_REG(t1), G_INT(48));
        if (op == OP_is_undefined_or_null) {
            G_EMIT(MIR_SUB, G_REG(g->t6), G_REG(g->t6), G_INT(JS_TAG_NULL));
            G_EMIT(MIR_ULE, G_REG(g->t6), G_REG(g->t6), G_INT(JS_TAG_UNDEFINED - JS_TAG_NULL));
        } else {
            G_EMIT(MIR_EQ, G_REG(g->t6), G_REG(g->t6), G_INT(op == OP_is_null ? JS_TAG_NULL : JS_TAG_UNDEFINED));
        }
        G_EMIT(MIR_OR, G_REG(g->t6), G_REG(g->t6), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(g->t6));
        jit_free_slot(g, t1, level - 1);
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    case OP_lnot: {
        /* int, bool, null and undefined: their low half is zero when they are falsy
           (as the interpreter tests them); an object is truthy unless it is IsHTMLDDA */
        MIR_label_t generic = jit_new_label(g), out = jit_new_label(g), obj = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        if (g->kind[level - 1] & JK_BOOL) {
            G_EMIT(MIR_XOR, G_REG(t1), G_REG(t1), G_INT(1));
            G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(t1));
            g->out_kind = JK_PRIM | JK_BOOL;
            break;
        }
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
        G_EMIT(MIR_BEQ, G_LAB(obj), G_REG(g->t3), G_INT((uint16_t)JS_TAG_OBJECT));
        G_EMIT(MIR_UBGT, G_LAB(generic), G_REG(g->t3), G_INT(JS_TAG_UNDEFINED));
        G_EMIT(MIR_UEXT32, G_REG(g->t6), G_REG(t1));
        G_EMIT(MIR_EQ, G_REG(g->t6), G_REG(g->t6), G_INT(0));
        G_EMIT(MIR_OR, G_REG(g->t6), G_REG(g->t6), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(g->t6));
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, obj);
        jit_if_htmldda(g, t1, g->t6, generic);
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
        jit_free_slot(g, t1, level - 1);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, generic);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        g->out_kind = JK_PRIM | JK_BOOL;
        break;
    }
    case OP_div:
        if (jit_fb(g, pos) & JS_JIT_FB_FLOAT) {
            /* where the interpreter saw floats: in doubles, with a float result as
               the interpreter gives for two floats (two ints go to the helper, which
               gives an int when the quotient is one) */
            MIR_label_t generic = jit_new_label(g), out = jit_new_label(g);
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
            G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
            jit_need_not_ints(g, t1, t2, generic);
            jit_load_numbers(g, level - 2, t1, t2, generic);
            G_EMIT(MIR_DDIV, G_REG(g->d1), G_REG(g->d1), G_REG(g->d2));
            jit_store_float(g, level - 2, g->d1);
            G_EMIT(MIR_JMP, G_LAB(out));
            MIR_append_insn(g->c, g->func, generic);
            jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
            MIR_append_insn(g->c, g->func, out);
            break;
        }
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        break;
    case OP_neg: {
        /* an int other than 0 and INT32_MIN stays an int; any other number as a double */
        MIR_label_t generic = jit_new_label(g), out = jit_new_label(g), fl = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(32));
        G_EMIT(MIR_BNE, G_LAB(fl), G_REG(g->t3), G_INT(0));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t1));
        G_EMIT(MIR_BEQ, G_LAB(fl), G_REG(t2), G_INT(0));
        G_EMIT(MIR_BEQ, G_LAB(fl), G_REG(t2), G_INT(INT32_MIN));
        G_EMIT(MIR_NEG, G_REG(t2), G_REG(t2));
        G_EMIT(MIR_UEXT32, G_REG(t2), G_REG(t2));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(t2));
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, fl);
        jit_load_number(g, level - 1, t1, g->d1, generic);
        G_EMIT(MIR_DNEG, G_REG(g->d1), G_REG(g->d1));
        jit_store_float(g, level - 1, g->d1);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, generic);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_mod: {
        /* two ints, the first one not negative and the second one positive: an int */
        MIR_label_t generic = jit_new_label(g), out = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_need_ints(g, t1, t2, generic);
        G_EMIT(MIR_EXT32, G_REG(t1), G_REG(t1));
        G_EMIT(MIR_EXT32, G_REG(t2), G_REG(t2));
        G_EMIT(MIR_BLT, G_LAB(generic), G_REG(t1), G_INT(0));
        G_EMIT(MIR_BLE, G_LAB(generic), G_REG(t2), G_INT(0));
        G_EMIT(MIR_MOD, G_REG(t1), G_REG(t1), G_REG(t2));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, generic);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_pow: case OP_shr:
    case OP_plus: case OP_not:
    case OP_instanceof: case OP_typeof:
    case OP_object:
    case OP_apply_arguments:
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        break;
    case OP_get_length: {
        /* a string: the low 31 bits of its first word; an array: its length is its
           first property */
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g), not_str = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
        G_EMIT(MIR_BNE, G_LAB(not_str), G_REG(g->t3), G_INT((uint16_t)JS_TAG_STRING));
        G_EMIT(MIR_LSH, G_REG(g->t5), G_REG(t1), G_INT(16));
        G_EMIT(MIR_RSH, G_REG(g->t5), G_REG(g->t5), G_INT(16));
        G_EMIT(MIR_MOV, G_REG(g->t6), MIR_new_mem_op(g->c, MIR_T_U32, 0, g->t5, 0, 1));
        G_EMIT(MIR_AND, G_REG(g->t6), G_REG(g->t6), G_INT(0x7fffffff));
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(g->t6));
        jit_free_slot(g, t1, level - 1);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, not_str);
        jit_array_probe(g, t1, miss);
        G_EMIT(MIR_MOV, G_REG(g->t5), G_MEM(g->t5, offsetof(JSObject, prop)));
        G_EMIT(MIR_MOV, G_REG(g->t6), G_MEM(g->t5, offsetof(JSProperty, u.value)));
        jit_call_dup(g, g->t6);
        G_EMIT(MIR_MOV, G_SLOT(level - 1), G_REG(g->t6));
        jit_free_slot(g, t1, level - 1);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_get_array_el: {
        /* an element of an array, at a small integer below its count */
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g), typed = jit_new_label(g);
        MIR_label_t u8 = jit_new_label(g), i32 = jit_new_label(g), f32 = jit_new_label(g);
        MIR_label_t f64 = jit_new_label(g), got = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_element_probe2(g, t1, t2, miss, typed);
        G_EMIT(MIR_MOV, G_REG(g->t6), MIR_new_mem_op(g->c, MIR_T_I64, 0, g->t5, t2, sizeof(JSValue)));
        jit_call_dup(g, g->t6);
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(g->t6));
        jit_free_slot(g, t1, level - 2);
        G_EMIT(MIR_JMP, G_LAB(out));
        /* typed arrays, as js_get_fast_array_element() reads them */
        MIR_append_insn(g->c, g->func, typed);
        jit_typed_probe(g, t2, miss, u8, u8, i32, f32, f64, false);
        MIR_append_insn(g->c, g->func, u8);
        G_EMIT(MIR_MOV, G_REG(g->t6), MIR_new_mem_op(g->c, MIR_T_U8, 0, g->t5, t2, 1));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(g->t6));
        G_EMIT(MIR_JMP, G_LAB(got));
        MIR_append_insn(g->c, g->func, i32);
        G_EMIT(MIR_MOV, G_REG(g->t6), MIR_new_mem_op(g->c, MIR_T_U32, 0, g->t5, t2, 4));
        G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(g->t6));
        G_EMIT(MIR_JMP, G_LAB(got));
        MIR_append_insn(g->c, g->func, f32);
        G_EMIT(MIR_FMOV, G_REG(g->f1), MIR_new_mem_op(g->c, MIR_T_F, 0, g->t5, t2, 4));
        G_EMIT(MIR_F2D, G_REG(g->d1), G_REG(g->f1));
        jit_store_float(g, level - 2, g->d1);
        G_EMIT(MIR_JMP, G_LAB(got));
        MIR_append_insn(g->c, g->func, f64);
        G_EMIT(MIR_DMOV, G_REG(g->d1), MIR_new_mem_op(g->c, MIR_T_D, 0, g->t5, t2, 8));
        jit_store_float(g, level - 2, g->d1);
        MIR_append_insn(g->c, g->func, got);
        jit_free_slot(g, t1, level - 2);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_put_array_el: {
        MIR_label_t miss = jit_new_label(g), out = jit_new_label(g), typed = jit_new_label(g);
        MIR_label_t u8 = jit_new_label(g), i32 = jit_new_label(g), f32 = jit_new_label(g);
        MIR_label_t f64 = jit_new_label(g), put = jit_new_label(g);
        MIR_op_t el;
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 3));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 2));
        jit_element_probe2(g, t1, t2, miss, typed);
        el = MIR_new_mem_op(g->c, MIR_T_I64, 0, g->t5, t2, sizeof(JSValue));
        G_EMIT(MIR_MOV, G_REG(t2), el);
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        if (g->kind[level - 1] & JK_BORROWED)
            jit_call_dup(g, g->t6);
        /* the element's address again: t2 now holds the old value */
        G_EMIT(MIR_MOV, G_REG(g->t4), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_I64, 0, g->t5, g->t4, sizeof(JSValue)), G_REG(g->t6));
        jit_call_free(g, t2);
        jit_free_slot(g, t1, level - 3);
        G_EMIT(MIR_JMP, G_LAB(out));
        /* typed arrays, for a number value (Uint8ClampedArray rounds: the helper) */
        MIR_append_insn(g->c, g->func, typed);
        jit_typed_probe(g, t2, miss, u8, miss, i32, f32, f64, true);
        MIR_append_insn(g->c, g->func, u8);
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        jit_to_int32(g, level - 1, g->t6, miss);
        G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_U8, 0, g->t5, t2, 1), G_REG(g->t6));
        G_EMIT(MIR_JMP, G_LAB(put));
        MIR_append_insn(g->c, g->func, i32);
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        jit_to_int32(g, level - 1, g->t6, miss);
        G_EMIT(MIR_MOV, MIR_new_mem_op(g->c, MIR_T_U32, 0, g->t5, t2, 4), G_REG(g->t6));
        G_EMIT(MIR_JMP, G_LAB(put));
        MIR_append_insn(g->c, g->func, f32);
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        jit_load_number(g, level - 1, g->t6, g->d1, miss);
        G_EMIT(MIR_D2F, G_REG(g->f1), G_REG(g->d1));
        G_EMIT(MIR_FMOV, MIR_new_mem_op(g->c, MIR_T_F, 0, g->t5, t2, 4), G_REG(g->f1));
        G_EMIT(MIR_JMP, G_LAB(put));
        MIR_append_insn(g->c, g->func, f64);
        G_EMIT(MIR_MOV, G_REG(g->t6), G_SLOT(level - 1));
        jit_load_number(g, level - 1, g->t6, g->d1, miss);
        G_EMIT(MIR_DMOV, MIR_new_mem_op(g->c, MIR_T_D, 0, g->t5, t2, 8), G_REG(g->d1));
        MIR_append_insn(g->c, g->func, put);
        jit_free_slot(g, t1, level - 3);
        G_EMIT(MIR_JMP, G_LAB(out));
        MIR_append_insn(g->c, g->func, miss);
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        MIR_append_insn(g->c, g->func, out);
        break;
    }
    case OP_special_object:
        if (p[1] > OP_SPECIAL_OBJECT_HOME_OBJECT && p[1] != OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS)
            goto bail_now;
        if (p[1] != OP_SPECIAL_OBJECT_ARGUMENTS && p[1] != OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS &&
            p[1] != OP_SPECIAL_OBJECT_THIS_FUNC && p[1] != OP_SPECIAL_OBJECT_NEW_TARGET &&
            p[1] != OP_SPECIAL_OBJECT_HOME_OBJECT)
            goto bail_now;
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        break;
    case OP_call_constructor:
        jit_helper(g, JIT_H_CONSTRUCT, level, next, 1, G_INT(get_u16(p + 1)), G_INT(0));
        break;
    case OP_goto:
    case OP_goto16:
    case OP_goto8: {
        int target = op == OP_goto ? pos + 1 + (int32_t)get_u32(p + 1) :
            op == OP_goto16 ? pos + 1 + (int16_t)get_u16(p + 1) : pos + 1 + (int8_t)p[1];
        jit_branch(g, MIR_JMP, 0, pos, target, lv, level, poll_bail, poll_target);
        goto no_fall;
    }
    case OP_if_false:
    case OP_if_true:
    case OP_if_false8:
    case OP_if_true8: {
        int target = (op == OP_if_false || op == OP_if_true) ? pos + 1 + (int32_t)get_u32(p + 1) :
            pos + 1 + (int8_t)p[1];
        int on_false = op == OP_if_false || op == OP_if_false8;
        /* a boolean, an integer, null or undefined: its low 32 bits tell;
           anything else goes through JS_ToBoolFree() */
        MIR_label_t simple = jit_new_label(g), tested = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 1));
        if (g->kind[level - 1] & JK_BOOL) {
            /* a boolean: its low bit */
            G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
            jit_branch(g, on_false ? MIR_BEQ : MIR_BNE, t1, pos, target, lv, level, poll_bail, poll_target);
            break;
        }
        G_EMIT(MIR_URSH, G_REG(g->t3), G_REG(t1), G_INT(48));
        G_EMIT(MIR_UBLE, G_LAB(simple), G_REG(g->t3), G_INT(JS_TAG_UNDEFINED));
        if (g->kind[level - 1] & JK_BORROWED)
            jit_call_dup(g, t1); /* the call frees it */
        MIR_append_insn(g->c, g->func, MIR_new_call_insn(g->c, 5, MIR_new_ref_op(g->c, g->j->proto_bool),
                                                         MIR_new_ref_op(g->c, g->j->import_bool),
                                                         G_REG(t1), G_REG(g->ctx), G_REG(t1)));
        G_EMIT(MIR_JMP, G_LAB(tested));
        MIR_append_insn(g->c, g->func, simple);
        G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
        MIR_append_insn(g->c, g->func, tested);
        jit_branch(g, on_false ? MIR_BEQ : MIR_BNE, t1, pos, target, lv, level, poll_bail, poll_target);
        break;
    }
    case OP_cmp_if_false8: {
        int target = pos + 2 + (int8_t)p[2];
        MIR_insn_code_t code = jit_cmp_false(p[1]);
        if (!code)
            goto bail_now;
        MIR_label_t ints = jit_new_label(g), cmp_slow = jit_new_label(g);
        G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
        G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
        jit_need_ints(g, t1, t2, cmp_slow);
        G_EMIT(MIR_JMP, G_LAB(ints));
        /* two numbers: the comparison in doubles; any other values: the
           comparison's slow path leaves a boolean; then the same branch */
        MIR_append_insn(g->c, g->func, cmp_slow);
        {
            MIR_label_t generic = jit_new_label(g), test = jit_new_label(g);
            int cmp = p[1];
            MIR_insn_code_t dcode = cmp == OP_lt ? MIR_DLT : cmp == OP_lte ? MIR_DLE : cmp == OP_gt ? MIR_DGT :
                cmp == OP_gte ? MIR_DGE : (cmp == OP_eq || cmp == OP_strict_eq) ? MIR_DEQ : MIR_DNE;
            if (cmp == OP_eq || cmp == OP_neq || cmp == OP_strict_eq || cmp == OP_strict_neq) {
                MIR_label_t numbers = jit_new_label(g);
                jit_eq_simple(g, cmp, t1, t2, g->t6, numbers);
                jit_free_slot(g, t1, level - 2);
                jit_free_slot(g, t2, level - 1);
                G_EMIT(MIR_MOV, G_REG(t1), G_REG(g->t6));
                G_EMIT(MIR_JMP, G_LAB(test));
                MIR_append_insn(g->c, g->func, numbers);
            }
            if (jit_fb(g, pos) & JS_JIT_FB_FLOAT)
                jit_load_numbers(g, level - 2, t1, t2, generic);
            else
                G_EMIT(MIR_JMP, G_LAB(generic));
            G_EMIT(dcode, G_REG(t1), G_REG(g->d1), G_REG(g->d2));
            G_EMIT(MIR_JMP, G_LAB(test));
            MIR_append_insn(g->c, g->func, generic);
            jit_helper(g, JIT_H_GENERIC, level, pos + 2, 1, G_INT(cmp), G_INT(0));
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
            G_EMIT(MIR_UEXT32, G_REG(t1), G_REG(t1));
            MIR_append_insn(g->c, g->func, test);
        }
        G_EMIT(MIR_MOV, G_REG(t2), G_INT(0));
        jit_branch(g, MIR_BEQ, t1, pos, target, lv, level, poll_bail, poll_target);
        G_EMIT(MIR_JMP, G_LAB(g->labels[next]));
        MIR_append_insn(g->c, g->func, ints);
        if (target <= pos) {
            MIR_label_t stay = jit_new_label(g);
            /* the jump on false is backward: invert, then poll on the way back */
            G_EMIT(code == MIR_BGES ? MIR_BLTS : code == MIR_BGTS ? MIR_BLES : code == MIR_BLES ? MIR_BGTS :
                   code == MIR_BLTS ? MIR_BGES : code == MIR_BNES ? MIR_BEQS : MIR_BNES,
                   G_LAB(stay), G_REG(t1), G_REG(t2));
            jit_poll(g, target, poll_bail[0]);
            *poll_target = target;
            G_EMIT(MIR_JMP, G_LAB(g->labels[target]));
            MIR_append_insn(g->c, g->func, stay);
        } else {
            G_EMIT(code, G_LAB(g->labels[target]), G_REG(t1), G_REG(t2));
        }
        break;
    }
    default:
    bail_now:
        if (js_jit_debug)
            fprintf(stderr, "  bail at %d: op %d\n", pos, op);
        jit_bail(g, pos, level);
        goto no_fall;
    }
 next_insn:
    if (next < g->b->byte_code_len && lv[next] != 0xffff)
        G_EMIT(MIR_JMP, G_LAB(g->labels[next]));
    else
        jit_bail(g, next < g->b->byte_code_len ? next : pos, next < g->b->byte_code_len ? 0 : level);
 no_fall:
    if (use_slow) {
        MIR_append_insn(g->c, g->func, slow);
        if (op == OP_add || op == OP_sub || op == OP_mul ||
            op == OP_lt || op == OP_lte || op == OP_gt || op == OP_gte ||
            op == OP_eq || op == OP_neq || op == OP_strict_eq || op == OP_strict_neq) {
            /* two numbers, ints or floats: in doubles, as the interpreter does; only
               where the interpreter saw a float here (type feedback), since the
               code is long and a site of small integers never needs it */
            MIR_label_t generic = jit_new_label(g);
            G_EMIT(MIR_MOV, G_REG(t1), G_SLOT(level - 2));
            G_EMIT(MIR_MOV, G_REG(t2), G_SLOT(level - 1));
            if (jit_fb(g, pos) & JS_JIT_FB_FLOAT)
                jit_load_numbers(g, level - 2, t1, t2, generic);
            else
                G_EMIT(MIR_JMP, G_LAB(generic));
            if (op == OP_add || op == OP_sub || op == OP_mul) {
                G_EMIT(op == OP_add ? MIR_DADD : op == OP_sub ? MIR_DSUB : MIR_DMUL, G_REG(g->d1), G_REG(g->d1), G_REG(g->d2));
                jit_store_float(g, level - 2, g->d1);
            } else {
                MIR_insn_code_t code = op == OP_lt ? MIR_DLT : op == OP_lte ? MIR_DLE : op == OP_gt ? MIR_DGT :
                    op == OP_gte ? MIR_DGE : (op == OP_eq || op == OP_strict_eq) ? MIR_DEQ : MIR_DNE;
                G_EMIT(code, G_REG(t1), G_REG(g->d1), G_REG(g->d2));
                G_EMIT(MIR_OR, G_REG(t1), G_REG(t1), G_UINT(JS_MKVAL(JS_TAG_BOOL, 0)));
                G_EMIT(MIR_MOV, G_SLOT(level - 2), G_REG(t1));
            }
            G_EMIT(MIR_JMP, G_LAB(g->labels[next]));
            MIR_append_insn(g->c, g->func, generic);
        }
        jit_helper(g, JIT_H_GENERIC, level, next, 1, G_INT(op), G_INT(0));
        if (next < g->b->byte_code_len && lv[next] != 0xffff)
            G_EMIT(MIR_JMP, G_LAB(g->labels[next]));
        else
            jit_bail(g, next, level);
    }
    /* the fast path did not fit: the interpreter runs this instruction */
    if (bail_used) {
        MIR_append_insn(g->c, g->func, bail);
        jit_bail(g, pos, level);
    }
#undef BAIL_HERE
#undef BAIL_LAB
}

/* whether the translator can run this function at all */
static bool js_jit_eligible(JSFunctionBytecode *b)
{
    return b->func_kind == JS_FUNC_NORMAL && b->byte_code_len > 0 &&
        b->byte_code_len < 65536;
}

static JSJitCode *js_jit_compile(JSContext *ctx, JSFunctionBytecode *b)
{
    JSRuntime *rt = ctx->rt;
    JSJitState *j = js_jit_state(rt);
    JSJitGen gs = { 0 }, *g = &gs;
    jmp_buf jb;
    uint16_t *lv = NULL;
    JSJitCode *code = NULL;
    MIR_label_t *labels = NULL, poll_bail[1];
    MIR_label_t *entry_labels = NULL;
    int pos, i, n_entries, poll_target, *poll_targets = NULL, n_poll = 0;
    char name[32];
    MIR_var_t vars[4];
    MIR_type_t ret_type = MIR_T_I64;
    const uint8_t *bc = b->byte_code_buf;
    int len = b->byte_code_len;

    if (!j)
        return NULL;
    lv = js_jit_levels(rt, b);
    if (!lv)
        return NULL;
    code = js_mallocz_rt(rt, sizeof(*code));
    labels = js_mallocz_rt(rt, sizeof(labels[0]) * len);
    poll_targets = js_malloc_rt(rt, sizeof(int) * (len + 1));
    if (!code || !labels || !poll_targets)
        goto fail;

    /* the entries: the start, and every place where jsop_poll() can stop, which
       is the instruction after a branch, taken or not */
    code->entry_pc = js_malloc_rt(rt, sizeof(uint32_t) * (len + 1));
    code->entry_level = js_malloc_rt(rt, sizeof(uint16_t) * (len + 1));
    if (!code->entry_pc || !code->entry_level)
        goto fail;
    n_entries = 0;
    code->entry_pc[n_entries] = 0;
    code->entry_level[n_entries++] = 0;
    for (pos = 0; pos < len; pos += short_opcode_info(bc[pos]).size) {
        int op = bc[pos], size = short_opcode_info(op).size, k, cand[2];
        cand[0] = cand[1] = -1;
        if (lv[pos] == 0xffff)
            continue;
        if (op == OP_goto) cand[0] = pos + 1 + (int32_t)get_u32(bc + pos + 1);
        else if (op == OP_goto16) cand[0] = pos + 1 + (int16_t)get_u16(bc + pos + 1);
        else if (op == OP_goto8) cand[0] = pos + 1 + (int8_t)bc[pos + 1];
        else if (op == OP_if_false || op == OP_if_true) cand[0] = pos + 1 + (int32_t)get_u32(bc + pos + 1), cand[1] = pos + size;
        else if (op == OP_if_false8 || op == OP_if_true8) cand[0] = pos + 1 + (int8_t)bc[pos + 1], cand[1] = pos + size;
        else if (op == OP_cmp_if_false8) cand[0] = pos + 2 + (int8_t)bc[pos + 2], cand[1] = pos + size;
        for (k = 0; k < 2; k++) {
            int t = cand[k];
            if (t <= 0 || t >= len || lv[t] == 0xffff)
                continue;
            for (i = 0; i < n_entries && code->entry_pc[i] != (uint32_t)t; i++)
                ;
            if (i == n_entries) {
                code->entry_pc[n_entries] = t;
                code->entry_level[n_entries++] = lv[t];
            }
        }
    }
    code->entry_count = n_entries;

    js_jit_now = j;
    j->error = &jb;
    if (setjmp(jb)) {
        /* the context may hold an unfinished module: no more functions go there */
        if (j->cur)
            j->cur->compiled = JS_JIT_ARENA_FUNCS;
        goto fail;
    }
    if (j->cur && j->cur->compiled >= JS_JIT_ARENA_FUNCS) {
        JSJitArena *a = j->cur;
        j->cur = NULL;
        if (a->live == 0) {
            js_jit_free_arena(rt, j, a);
            js_jit_now = j;
            j->error = &jb;
            if (setjmp(jb))
                goto fail;
        } else {
            a->next = j->full;
            j->full = a;
        }
    }
    if (!j->cur && !(j->cur = js_jit_new_arena(rt, j)))
        goto fail;
    j->cur->compiled++;
    g->c = j->cur->mir;
    g->j = j;
    g->rt = rt;
    g->b = b;
    g->labels = labels;
    snprintf(name, sizeof(name), "m%d", j->module_count);
    MIR_new_module(g->c, name);
    j->proto_dup = MIR_new_proto(g->c, "p_dup", 0, NULL, 1, MIR_T_I64, "v");
    j->proto_free = MIR_new_proto(g->c, "p_free", 0, NULL, 2, MIR_T_P, "c", MIR_T_I64, "v");
    j->import_dup = MIR_new_import(g->c, "js_jit_dup");
    j->import_free = MIR_new_import(g->c, "js_jit_free");
    j->import_free_zero = MIR_new_import(g->c, "js_jit_free_zero");
    {
        MIR_type_t rt64 = MIR_T_I64;
        j->proto_poll = MIR_new_proto(g->c, "p_poll", 1, &rt64, 1, MIR_T_P, "c");
    }
    j->import_poll = MIR_new_import(g->c, "js_jit_poll");
    {
        MIR_type_t rt64 = MIR_T_I64;
        j->proto_bool = MIR_new_proto(g->c, "p_bool", 1, &rt64, 2, MIR_T_P, "c", MIR_T_I64, "v");
    }
    j->import_bool = MIR_new_import(g->c, "js_jit_to_bool");
    {
        MIR_type_t rd = MIR_T_D;
        j->proto_ff = MIR_new_proto(g->c, "p_ff", 1, &rd, 1, MIR_T_D, "x");
        j->proto_fff = MIR_new_proto(g->c, "p_fff", 1, &rd, 2, MIR_T_D, "x", MIR_T_D, "y");
    }
    {
        static const char *const arg_names[6] = { "a0", "a1", "a2", "a3", "a4", "a5" };
        MIR_type_t rt64 = MIR_T_I64;
        MIR_var_t hv[6];
        for (i = 0; i < 6; i++) {
            hv[i].type = MIR_T_I64;
            hv[i].name = arg_names[i];
        }
        for (i = 4; i <= 6; i++) {
            char pn[16];
            snprintf(pn, sizeof(pn), "p_h%d", i);
            j->proto_h[i] = MIR_new_proto_arr(g->c, pn, 1, &rt64, i, hv);
        }
        for (i = 0; i < JIT_H_COUNT; i++)
            j->import_h[i] = MIR_new_import(g->c, js_jit_helpers[i].name);
    }
    snprintf(name, sizeof(name), "f%d", j->module_count++);
    vars[0].name = "ctx"; vars[0].type = MIR_T_P;
    vars[1].name = "fr"; vars[1].type = MIR_T_P;
    vars[2].name = "vb"; vars[2].type = MIR_T_P;
    vars[3].name = "en"; vars[3].type = MIR_T_I64;
    g->func = MIR_new_func_arr(g->c, name, 1, &ret_type, 4, vars);
    g->ctx = MIR_reg(g->c, "ctx", g->func->u.func);
    g->f = MIR_reg(g->c, "fr", g->func->u.func);
    g->vars = MIR_reg(g->c, "vb", g->func->u.func);
    g->entry = MIR_reg(g->c, "en", g->func->u.func);
    g->stack = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "sb");
    g->args = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "ab");
    g->t1 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t1");
    g->t2 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t2");
    g->t3 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t3");
    g->t4 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t4");
    g->t5 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t5");
    g->t6 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, "t6");
    g->f1 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_F, "f1");
    g->d1 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_D, "d1");
    g->d2 = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_D, "d2");
    g->stack_size = b->stack_size;
    g->s = js_malloc_rt(rt, sizeof(MIR_reg_t) * (b->stack_size + 1));
    g->kind = js_mallocz_rt(rt, b->stack_size + 1);
    g->jt = js_mallocz_rt(rt, len + 1);
    if (!g->kind || !g->jt)
        goto fail;
    /* where a jump can arrive: the targets of the branches, the handlers and the
       return points of gosub (ret jumps there) */
    for (pos = 0; pos < len; pos += short_opcode_info(bc[pos]).size) {
        const JSOpCode *oi = &short_opcode_info(bc[pos]);
        int t = -1;
        switch (oi->fmt) {
        case OP_FMT_label8: t = pos + 1 + (int8_t)bc[pos + 1]; break;
        case OP_FMT_label16: t = pos + 1 + (int16_t)get_u16(bc + pos + 1); break;
        case OP_FMT_label: case OP_FMT_label_u16: t = pos + 1 + (int32_t)get_u32(bc + pos + 1); break;
        case OP_FMT_atom_label_u8: case OP_FMT_atom_label_u16: t = pos + 5 + (int32_t)get_u32(bc + pos + 5); break;
        default: break;
        }
        if (bc[pos] == OP_cmp_if_false8)
            t = pos + 2 + (int8_t)bc[pos + 2];
        if (t >= 0 && t < len)
            g->jt[t] = 1;
        if (bc[pos] == OP_gosub && pos + oi->size < len)
            g->jt[pos + oi->size] = 1;
    }
    for (i = 0; i < n_entries; i++)
        g->jt[code->entry_pc[i]] = 1;
    if (!g->s)
        goto fail;
    for (i = 0; i < b->stack_size; i++) {
        char rn[16];
        snprintf(rn, sizeof(rn), "s%d", i);
        g->s[i] = MIR_new_func_reg(g->c, g->func->u.func, MIR_T_I64, rn);
    }
    for (pos = 0; pos < len; pos += short_opcode_info(bc[pos]).size) {
        if (lv[pos] != 0xffff)
            labels[pos] = jit_new_label(g);
    }
    poll_bail[0] = jit_new_label(g);

    /* the prologue: the frame's stack and arguments, then the entry */
    G_EMIT(MIR_MOV, G_REG(g->stack), G_MEM(g->f, offsetof(JSInterpFrame, stack_buf)));
    G_EMIT(MIR_MOV, G_REG(g->args), G_MEM(g->f, offsetof(JSInterpFrame, arg_buf)));
    if (n_entries > 1) {
        MIR_op_t *ops = js_malloc_rt(rt, sizeof(MIR_op_t) * (n_entries + 1));
        if (!ops)
            goto fail;
        /* entry 0, the call, without the indirect jump */
        G_EMIT(MIR_BEQ, G_LAB(labels[code->entry_pc[0]]), G_REG(g->entry), G_INT(0));
        ops[0] = G_REG(g->entry);
        entry_labels = js_malloc_rt(rt, sizeof(MIR_label_t) * n_entries);
        if (!entry_labels) {
            js_free_rt(rt, ops);
            goto fail;
        }
        for (i = 0; i < n_entries; i++) {
            entry_labels[i] = code->entry_level[i] ? jit_new_label(g) : labels[code->entry_pc[i]];
            ops[i + 1] = G_LAB(entry_labels[i]);
        }
        MIR_append_insn(g->c, g->func, MIR_new_insn_arr(g->c, MIR_SWITCH, n_entries + 1, ops));
        js_free_rt(rt, ops);
        /* an entry from the interpreter with values on the stack: into the registers */
        for (i = 0; i < n_entries; i++) {
            if (!code->entry_level[i])
                continue;
            MIR_append_insn(g->c, g->func, entry_labels[i]);
            jit_sync_in(g, code->entry_level[i]);
            G_EMIT(MIR_JMP, G_LAB(labels[code->entry_pc[i]]));
        }
    } else {
        G_EMIT(MIR_JMP, G_LAB(labels[0]));
    }

    /* the instructions; the poll bailouts go to the interpreter at their target */
    for (pos = 0; pos < len; pos += short_opcode_info(bc[pos]).size) {
        if (lv[pos] == 0xffff)
            continue;
        MIR_append_insn(g->c, g->func, labels[pos]);
        if (g->jt[pos])
            memset(g->kind, 0, g->stack_size + 1);
        poll_bail[0] = jit_new_label(g);
        poll_target = -1;
        jit_insn(g, lv, pos, short_opcode_info(bc[pos]).size, poll_bail, &poll_target);
        {
            /* what the instruction pushed: unknown, but for what it said of the last one */
            const uint8_t *ip = bc + pos;
            const JSOpCode *oi = &short_opcode_info(*ip);
            int n_pop = oi->n_pop, lo, k, nx = pos + oi->size;
            if (oi->fmt == OP_FMT_npop || oi->fmt == OP_FMT_npop_u16)
                n_pop += get_u16(ip + 1);
            else if (oi->fmt == OP_FMT_npopx)
                n_pop += *ip - OP_call0;
            lo = lv[pos] - n_pop;
            if (lo < 0)
                lo = 0;
            for (k = lo; k < lo + oi->n_push && k <= g->stack_size; k++)
                g->kind[k] = 0;
            if (oi->n_push > 0 && lo + oi->n_push - 1 <= g->stack_size)
                g->kind[lo + oi->n_push - 1] = g->out_kind;
            (void)nx;
        }
        if (poll_target >= 0) {
            MIR_append_insn(g->c, g->func, poll_bail[0]);
            jit_bail(g, poll_target, lv[poll_target]);
        }
    }
    (void)n_poll; (void)poll_targets; (void)entry_labels;

    /* the labels that no path appended, as dead labels at the end */
    for (i = 0; i < g->made_count; i++) {
        MIR_label_t l = g->made[i];
        if (!l->insn_link.prev && !l->insn_link.next && DLIST_HEAD(MIR_insn_t, g->func->u.func->insns) != l)
            MIR_append_insn(g->c, g->func, l);
    }
    MIR_finish_func(g->c);
    MIR_finish_module(g->c);
    if (js_jit_debug && getenv("WIRCH_JIT_DUMP"))
        MIR_output_item(g->c, stderr, g->func);
    MIR_load_module(g->c, DLIST_TAIL(MIR_module_t, *MIR_get_module_list(g->c)));
    code->level = j->next_level > j->level ? j->next_level : j->level;
    if (code->level != j->level)
        MIR_gen_set_optimize_level(g->c, code->level);
    MIR_link(g->c, MIR_set_gen_interface, NULL);
    code->fn = MIR_gen(g->c, g->func);
    if (code->level != j->level)
        MIR_gen_set_optimize_level(g->c, j->level);
    code->arena = j->cur;
    j->cur->live++;
    if (!code->fn)
        goto fail;
    js_free_rt(rt, labels);
    js_free_rt(rt, poll_targets);
    js_free_rt(rt, entry_labels);
    js_free_rt(rt, g->s);
    js_free_rt(rt, g->kind);
    js_free_rt(rt, g->jt);
    js_free_rt(rt, g->made);
    js_free_rt(rt, lv);
    return code;
 fail:
    if (code) {
        js_free_rt(rt, code->entry_pc);
        js_free_rt(rt, code->entry_level);
        js_free_rt(rt, code);
    }
    js_free_rt(rt, labels);
    js_free_rt(rt, poll_targets);
    js_free_rt(rt, entry_labels);
    js_free_rt(rt, g->s);
    js_free_rt(rt, g->kind);
    js_free_rt(rt, g->jt);
    js_free_rt(rt, g->made);
    js_free_rt(rt, lv);
    return NULL;
}

/* b->jit is NULL before a try, (void *)1 after a failed one */
static JSJitCode *js_jit_get(JSContext *ctx, JSFunctionBytecode *b)
{
    JSJitCode *c = b->jit;

    if (c == (void *)1)
        return NULL;
    if (c) {
        bool hot = c->level < 2 && b->jit_calls >= JS_JIT_HOT_CALLS;
        if (likely(!hot && (b->jit_changes < JS_JIT_RECOMPILE_CHANGES || b->jit_recompiles >= JS_JIT_RECOMPILES)))
            return c;
        /* the feedback changed under the code: a new compile, with the old code kept
           until the function goes, since a call may still be running in it */
        {
            JSJitCode *nc;
            JSJitState *j = ctx->rt->jit;
            b->jit_changes = 0;
            if (!hot)
                b->jit_recompiles++;
            b->jit = NULL;
            /* a hot function, or one that was hot already, at level 2 */
            if (j && (hot || c->level >= 2))
                j->next_level = 2;
            nc = js_jit_compile(ctx, b);
            if (j)
                j->next_level = 0;
            if (hot)
                c->level = 2; /* not again, even if this compile failed */
            if (!nc) {
                b->jit = c;
                return c;
            }
            nc->older = c;
            b->jit = nc;
            if (js_jit_debug)
                fprintf(stderr, "jit: %s recompiled at level %d (%d)\n", JS_AtomGetStr(ctx, (char[64]){0}, 64, b->func_name), nc->level, b->jit_recompiles);
            return nc;
        }
    }
    if (!js_jit_eligible(b)) {
        b->jit = (void *)1;
        return NULL;
    }
    if (js_jit_debug) {
        /* WIRCH_JIT_ONLY=name compiles only the functions of that name, to find the one that loses */
        /* or WIRCH_JIT_ONLY=#n only the n-th function that comes to be compiled, counting from 0 */
        static int count;
        const char *only = getenv("WIRCH_JIT_ONLY");
        char buf[64];
        int n = count++;
        if (only && (only[0] == '#' ? atoi(only + 1) != n
                                    : strcmp(only, JS_AtomGetStr(ctx, buf, sizeof(buf), b->func_name)) != 0)) {
            b->jit = (void *)1;
            return NULL;
        }
    }
    c = js_jit_compile(ctx, b);
    b->jit = c ? (void *)c : (void *)1;
    if (js_jit_debug)
        fprintf(stderr, "jit: %s line=%d len=%d at=%p %s %s\n", JS_AtomGetStr(ctx, (char[64]){0}, 64, b->func_name), b->line_num, b->byte_code_len, c ? (void *)c->fn : NULL,
                c ? "compiled" : "failed", c ? "" : ((JSJitState *)ctx->rt->jit ? ((JSJitState *)ctx->rt->jit)->message : "no state"));
    return c;
}

/* at the start of a call, from js_call_frame(): the instruction where the
   interpreter goes on, or NULL to run the function in the interpreter */
static uint8_t *js_jit_call(JSContext *ctx, JSInterpFrame *f, JSValue *var_buf)
{
    JSFunctionBytecode *b = f->b;
    JSJitCode *c = b->jit;

    if (!c) {
        /* WIRCH_JIT=all compiles a function at its first call, but the code of a
           script or an eval only when it is hot, at a loop: it runs once */
        if ((ctx->rt->jit_mode == 1 || b->func_name == JS_ATOM__eval_) && ++b->jit_calls < JS_JIT_CALLS)
            return NULL;
        c = js_jit_get(ctx, b);
    } else if (unlikely(b->jit_changes >= JS_JIT_RECOMPILE_CHANGES) ||
               (c != (void *)1 && c->level < 2 && ++b->jit_calls >= JS_JIT_HOT_CALLS)) {
        c = js_jit_get(ctx, b);
    }
    if (!c || c == (void *)1)
        return NULL;
    {
        uint8_t *r = c->fn(ctx, f, var_buf, 0);
        js_jit_count_exit(r);
        return r;
    }
}

/* at the head of a loop, from jsop_poll(): enters the machine code if it has an
   entry at pc with the same stack */
static JS_OP_FN(jsop_jit_osr)
{
    JSFunctionBytecode *b = f->b;
    JSJitCode *c = b->jit;
    int i, off = pc - b->byte_code_buf, level = sp - f->stack_buf;

    if (c == (void *)1)
        BREAK;
    if (c && b->jit_changes && b->jit_recompiles < JS_JIT_RECOMPILES) {
        /* the code left a loop for new type feedback (js_jit_poll): a new compile now,
           even for a single change, since the loop may run long in this one call */
        if (b->jit_changes < JS_JIT_RECOMPILE_CHANGES)
            b->jit_changes = JS_JIT_RECOMPILE_CHANGES;
        c = js_jit_get(ctx, b);
    }
    if (!c && !(c = js_jit_get(ctx, b)))
        BREAK;
    for (i = 1; i < c->entry_count; i++) {
        if (c->entry_pc[i] == (uint32_t)off) {
            if (c->entry_level[i] != level)
                BREAK;
            pc = c->fn(ctx, f, var_buf, i);
            js_jit_count_exit(pc);
            sp = f->jit_sp;
            if (unlikely(f->throwing))
                __attribute__((musttail)) return js_op_step(ctx, sp, pc, f, var_buf);
            __attribute__((musttail)) return js_op_table[*pc](ctx, sp, pc + 1, f, var_buf);
        }
    }
    BREAK;
}

#undef G_REG
#undef G_INT
#undef G_UINT
#undef G_MEM
#undef G_LAB
#undef G_EMIT
#undef G_SLOT
#undef G_VAR
#undef G_ARG
#undef G_DSLOT
