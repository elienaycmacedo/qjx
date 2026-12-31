/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
/* WARNING: obj is freed */
JSValue JS_Throw(JSContext *ctx, JSValue obj)
{
    JSRuntime *rt = ctx->rt;
    JS_FreeValue(ctx, rt->current_exception);
    rt->current_exception = obj;
    return JS_EXCEPTION;
}

/* return the pending exception (cannot be called twice). */
JSValue JS_GetException(JSContext *ctx)
{
    JSValue val;
    JSRuntime *rt = ctx->rt;
    val = rt->current_exception;
    rt->current_exception = JS_UNINITIALIZED;
    return val;
}

bool JS_HasException(JSContext *ctx)
{
    return !JS_IsUninitialized(ctx->rt->current_exception);
}

static void dbuf_put_leb128(DynBuf *s, uint32_t v)
{
    uint32_t a;
    for(;;) {
        a = v & 0x7f;
        v >>= 7;
        if (v != 0) {
            dbuf_putc(s, a | 0x80);
        } else {
            dbuf_putc(s, a);
            break;
        }
    }
}

static void dbuf_put_sleb128(DynBuf *s, int32_t v1)
{
    uint32_t v = v1;
    dbuf_put_leb128(s, (2 * v) ^ -(v >> 31));
}

static int get_leb128(uint32_t *pval, const uint8_t *buf,
                      const uint8_t *buf_end)
{
    const uint8_t *ptr = buf;
    uint32_t v, a, i;
    v = 0;
    for(i = 0; i < 5; i++) {
        if (unlikely(ptr >= buf_end))
            break;
        a = *ptr++;
        v |= (a & 0x7f) << (i * 7);
        if (!(a & 0x80)) {
            *pval = v;
            return ptr - buf;
        }
    }
    *pval = 0;
    return -1;
}

static int get_sleb128(int32_t *pval, const uint8_t *buf,
                       const uint8_t *buf_end)
{
    int ret;
    uint32_t val;
    ret = get_leb128(&val, buf, buf_end);
    if (ret < 0) {
        *pval = 0;
        return -1;
    }
    *pval = (val >> 1) ^ -(val & 1);
    return ret;
}

static int find_line_num(JSContext *ctx, JSFunctionBytecode *b,
                         uint32_t pc_value, int *col)
{
    const uint8_t *p_end, *p;
    int new_line_num, new_col_num, line_num, col_num, pc, ret;
    int32_t v;
    unsigned int op;

    *col = 1;
    p = b->pc2line_buf;
    if (!p)
        goto fail;
    p_end = p + b->pc2line_len;
    pc = 0;
    line_num = b->line_num;
    col_num = b->col_num;
    while (p < p_end) {
        op = *p++;
        if (op == 0) {
            uint32_t val;
            ret = get_leb128(&val, p, p_end);
            if (ret < 0)
                goto fail;
            pc += val;
            p += ret;
            ret = get_sleb128(&v, p, p_end);
            if (ret < 0)
                goto fail;
            p += ret;
            new_line_num = line_num + v;
        } else {
            op -= PC2LINE_OP_FIRST;
            pc += (op / PC2LINE_RANGE);
            new_line_num = line_num + (op % PC2LINE_RANGE) + PC2LINE_BASE;
        }
        ret = get_sleb128(&v, p, p_end);
        if (ret < 0)
            goto fail;
        p += ret;
        new_col_num = col_num + v;
        if (pc_value < pc)
            break;
        line_num = new_line_num;
        col_num = new_col_num;
    }
    *col = col_num;
    return line_num;
fail:
    /* no position inside the function */
    *col = b->col_num;
    return b->line_num;
}

/* in order to avoid executing arbitrary code during the stack trace
   generation, we only look at simple 'name' properties containing a
   string. */
static const char *get_func_name(JSContext *ctx, JSValueConst func)
{
    JSProperty *pr;
    JSShapeProperty *prs;
    JSValue val;

    if (JS_VALUE_GET_TAG(func) != JS_TAG_OBJECT)
        return NULL;
    prs = find_own_property(&pr, JS_VALUE_GET_OBJ(func), JS_ATOM_name);
    if (!prs)
        return NULL;
    if ((prs->flags & JS_PROP_TMASK) != JS_PROP_NORMAL)
        return NULL;
    val = pr->u.value;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_STRING)
        return NULL;
    return JS_ToCString(ctx, val);
}

/* Note: it is important that no exception is returned by this function */
static bool can_add_backtrace(JSValueConst obj)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_DOM_EXCEPTION)
        return false;
    if (find_own_property1(p, JS_ATOM_stack))
        return false;
    return true;
}

/* Note: it is important that no exception is returned by this function */
static bool can_store_error_stack(JSValueConst obj)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_ERROR)
        return false;
    if (!JS_IsUndefined(p->u.object_data))
        return false;
    if (find_own_property1(p, JS_ATOM_stack))
        return false;
    return true;
}

#define JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL (1 << 0)
/* only taken into account if filename is provided */
#define JS_BACKTRACE_FLAG_SINGLE_LEVEL     (1 << 1)
#define JS_BACKTRACE_FLAG_FILTER_FUNC      (1 << 2)
/* filter_func is the new.target: skip the constructors of its chain */
#define JS_BACKTRACE_FLAG_NEW_TARGET       (1 << 3)

static int JS_DefineAutoInitProperty(JSContext *ctx, JSValueConst this_obj,
                                     JSAtom prop, JSAutoInitIDEnum id,
                                     void *opaque, int flags);

/* 'name' or 'message' as shown in the first line of the stack: only data
   properties count, so that no user code runs. JS_NULL if there is none. */
static JSValue js_error_stack_field(JSContext *ctx, JSObject *p, JSAtom prop,
                                    int depth)
{
    JSShapeProperty *prs;
    JSProperty *pr;

    for (; p && depth > 0; p = p->shape->proto, depth--) {
        prs = find_own_property(&pr, p, prop);
        if (!prs || (prs->flags & JS_PROP_TMASK) != JS_PROP_NORMAL)
            continue;
        if (JS_IsObject(pr->u.value) || (prop == JS_ATOM_name && JS_IsUndefined(pr->u.value)))
            break;
        return JS_ToString(ctx, pr->u.value);
    }
    return JS_NULL;
}

/* own 'stack' of an error: "Name: message", then the frames */
static JSValue js_error_stack_init(JSContext *ctx, JSObject *p)
{
    JSValue name, msg, frames;

    /* the name comes from the error or from its direct prototype */
    name = js_error_stack_field(ctx, p, JS_ATOM_name, 2);
    if (JS_IsException(name))
        return name;
    if (JS_IsNull(name))
        name = JS_AtomToString(ctx, JS_ATOM_Error);
    msg = js_error_stack_field(ctx, p, JS_ATOM_message, 1);
    if (JS_IsException(msg)) {
        JS_FreeValue(ctx, name);
        return msg;
    }
    if (JS_IsNull(msg))
        msg = js_empty_string(ctx->rt);
    if (!JS_IsEmptyString(name) && !JS_IsEmptyString(msg))
        name = JS_ConcatString3(ctx, "", name, ": ");
    msg = JS_ConcatString(ctx, name, msg);
    if (JS_IsException(msg))
        return msg;
    frames = p->u.object_data;
    p->u.object_data = JS_NULL;
    if (!JS_IsString(frames)) {
        JS_FreeValue(ctx, frames);
        return msg;
    }
    if (JS_IsEmptyString(frames)) {
        JS_FreeValue(ctx, frames);
        return msg;
    }
    return JS_ConcatString(ctx, JS_ConcatString3(ctx, "", msg, "\n"), frames);
}

/* own error stack mode: takes ownership of 'stack' */
static void js_error_set_own_stack(JSContext *ctx, JSValueConst obj, JSValue stack,
                                   bool prepared)
{
    JSObject *p = JS_VALUE_GET_OBJ(obj);
    int flags = JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE;

    if (p->class_id == JS_CLASS_ERROR && !prepared) {
        if (find_own_property1(p, JS_ATOM_stack) &&
            JS_DeleteProperty(ctx, obj, JS_ATOM_stack, 0) <= 0)
            goto done;
        if (!p->extensible)
            goto done;
        JS_FreeValue(ctx, p->u.object_data);
        p->u.object_data = stack;
        JS_DefineAutoInitProperty(ctx, obj, JS_ATOM_stack, JS_AUTOINIT_ID_PROP,
                                  NULL, flags);
        return;
    }
    if (!prepared) {
        JSValue s = js_new_string8(ctx, JS_IsEmptyString(stack) ? "Error" : "Error\n");
        stack = JS_ConcatString(ctx, s, stack);
    }
    if (JS_IsException(stack))
        stack = JS_NULL;
    if (p->class_id == JS_CLASS_ERROR) {
        JS_FreeValue(ctx, p->u.object_data);
        p->u.object_data = JS_NULL;
    }
    JS_DefinePropertyValue(ctx, obj, JS_ATOM_stack, stack, flags);
    return;
 done:
    JS_FreeValue(ctx, stack);
}

static bool js_in_proto_chain(JSValueConst obj, JSValueConst val)
{
    JSObject *p;

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return false;
    for (p = JS_VALUE_GET_OBJ(obj); p; p = p->shape->proto) {
        if (p == JS_VALUE_GET_OBJ(val))
            return true;
    }
    return false;
}

/* own error stack mode: frame of the runtime itself, a native function
   called by it, or a native function of the host named with its prefix (the
   one that runs a timer's callback) */
static bool js_is_hidden_frame(JSContext *ctx, JSStackFrame *sf)
{
    const char *hide = ctx->rt->own_error_stack;
    JSObject *p;
    JSAtomStruct *a;
    JSAtom file;

    if (!hide || !*hide)
        hide = "wirch:";
    if (!js_class_has_bytecode(JS_VALUE_GET_OBJ(sf->cur_func)->class_id)) {
        const char *name = get_func_name(ctx, sf->cur_func);
        bool own = name && !strncmp(name, hide, strlen(hide));
        JS_FreeCString(ctx, name);
        if (own)
            return true;
    }
    while (sf && !js_class_has_bytecode(JS_VALUE_GET_OBJ(sf->cur_func)->class_id))
        sf = sf->prev_frame;
    if (!sf)
        return false;
    p = JS_VALUE_GET_OBJ(sf->cur_func);
    file = p->u.func.function_bytecode->filename;
    if (!file || __JS_AtomIsTaggedInt(file))
        return false;
    a = ctx->rt->atom_array[file];
    return !a->is_wide_char && a->len >= strlen(hide) &&
        !memcmp(str8(a), hide, strlen(hide));
}

/* the function that runs the static blocks and the fields of a class, in code
   that is not in the source (the call of a static block) */
static bool js_is_class_init_frame(JSContext *ctx, JSStackFrame *sf)
{
    JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
    JSFunctionBytecode *b;
    int col;

    if (!js_class_has_bytecode(p->class_id) || !sf->cur_pc)
        return false;
    b = p->u.func.function_bytecode;
    return find_line_num(ctx, b, sf->cur_pc - b->byte_code_buf - 1, &col) == 0;
}

/* the body of a module or of a script, and not CommonJS (it has parameters) or
   eval ("<input>"): as in Bun, its frame has only the position */
static bool js_is_file_frame(JSContext *ctx, JSFunctionBytecode *b)
{
    JSAtomStruct *a;

    if (b->arg_count || !b->filename || __JS_AtomIsTaggedInt(b->filename))
        return false;
    a = ctx->rt->atom_array[b->filename];
    return a->is_wide_char || a->len == 0 || str8(a)[0] != '<';
}

static bool js_is_async_function_frame(JSStackFrame *sf)
{
    JSObject *p;

    p = JS_VALUE_GET_OBJ(sf->cur_func);
    if (!js_class_has_bytecode(p->class_id))
        return false;
    if (!sf->cur_gc_obj)
        return false;
    return JS_GC_OBJ_TYPE_ASYNC_FUNCTION == JS_GC_TYPE(sf->cur_gc_obj);
}

// find the async function that's awaiting a promise from the
// async funtion in |sf|, or NULL if there is more than one awaiter
static JSStackFrame *js_async_caller_frame(JSStackFrame *sf)
{
    JSPromiseFunctionData *fd;
    JSPromiseReactionData *rd;
    JSAsyncFunctionData *s;
    struct list_head *head;
    JSPromiseData *pd;
    JSObject *p;

    if (!js_is_async_function_frame(sf))
        return NULL;
    s = container_of(sf->cur_gc_obj, JSAsyncFunctionData, header);
    fd = JS_GetOpaque(s->resolving_funcs[0], JS_CLASS_PROMISE_RESOLVE_FUNCTION);
    if (!fd)
        return NULL;
    pd = JS_GetOpaque(fd->promise, JS_CLASS_PROMISE);
    if (!pd || pd->promise_state != JS_PROMISE_PENDING)
        return NULL;
    head = &pd->promise_reactions[0];
    if (list_empty(head) || head->next->next != head) // exactly one awaiter
        return NULL;
    rd = list_entry(head->next, JSPromiseReactionData, link);
    if (JS_VALUE_GET_TAG(rd->handler) != JS_TAG_OBJECT)
        return NULL;
    p = JS_VALUE_GET_OBJ(rd->handler);
    if (p->class_id != JS_CLASS_ASYNC_FUNCTION_RESOLVE)
        return NULL;
    s = p->u.async_function_data;
    if (!s->is_active)
        return NULL;
    return &s->func_state.frame;
}

/* if filename != NULL, an additional level is added with the filename
   and line number information (used for parse error). */
static void build_backtrace(JSContext *ctx, JSValueConst error_val,
                            JSValueConst filter_func, const char *filename,
                            int line_num, int col_num, int backtrace_flags)
{
    JSStackFrame *sf, *sf_start, *sf_next, *sf_async;
    JSValue stack, prepare, saved_exception, error_obj;
    DynBuf dbuf;
    const char *func_name_str;
    const char *str1;
    JSObject *p;
    JSFunctionBytecode *b;
    bool is_top, backtrace_barrier, has_prepare, has_filter_func;
    bool is_async, in_async;
    JSRuntime *rt;
    JSCallSiteData csd[64];
    uint32_t i;
    double d;
    int stack_trace_limit;

    rt = ctx->rt;
    if (rt->in_build_stack_trace)
        return;
    rt->in_build_stack_trace = true;
    error_obj = js_dup(error_val);

    // Save exception because conversion to double may fail.
    saved_exception = JS_GetException(ctx);

    // Extract stack trace limit.
    // Ignore error since it sets d to NAN anyway.
    // coverity[check_return]
    JS_ToFloat64(ctx, &d, ctx->error_stack_trace_limit);
    if (isnan(d) || d < 0.0 ||
        (rt->own_error_stack && !JS_IsNumber(ctx->error_stack_trace_limit)))
        stack_trace_limit = 0;
    else if (d > INT32_MAX)
        stack_trace_limit = INT32_MAX;
    else
        stack_trace_limit = fabs(d);

    // Restore current exception.
    JS_Throw(ctx, saved_exception);
    saved_exception = JS_UNINITIALIZED;

    stack_trace_limit = min_int(stack_trace_limit, countof(csd));
    stack_trace_limit = max_int(stack_trace_limit, 0);
    has_prepare = false;
    has_filter_func = backtrace_flags & JS_BACKTRACE_FLAG_FILTER_FUNC;
    i = 0;

    if (!JS_IsNull(ctx->error_ctor)) {
        has_prepare = JS_IsFunction(ctx, ctx->error_prepare_stack);
        if (has_prepare)
            prepare = js_dup(ctx->error_prepare_stack);
    }

    if (has_prepare) {
        saved_exception = JS_GetException(ctx);
        if (stack_trace_limit == 0)
            goto done;
        if (filename)
            js_new_callsite_data2(ctx, &csd[i++], filename, line_num, col_num);
    } else {
        js_dbuf_init(ctx, &dbuf);
        if (stack_trace_limit == 0)
            goto done;
        if (filename) {
            i++;
            dbuf_printf(&dbuf, "    at %s", filename);
            if (line_num != -1)
                dbuf_printf(&dbuf, ":%d:%d", line_num, col_num);
            dbuf_putc(&dbuf, '\n');
        }
    }

    if (filename && (backtrace_flags & JS_BACKTRACE_FLAG_SINGLE_LEVEL))
        goto done;

    sf_start = rt->current_stack_frame;

    /* Find the frame we want to start from. Note that when a filter is used the filter
       function will be the first, but we also specify we want to skip the first one. */
    if (has_filter_func) {
        for (sf = sf_start; sf != NULL && i < stack_trace_limit; sf = sf->prev_frame) {
            if (js_same_value(ctx, sf->cur_func, filter_func)) {
                sf_start = sf;
                break;
            }
        }
        if (!sf && rt->own_error_stack && JS_IsFunction(ctx, filter_func))
            sf_start = NULL;
    }

    // find async functions that are awaiting the outermost async function's
    // promise; don't run JS code here, it can change the promise graph
    sf_async = NULL;
    in_async = false;
    for (sf = sf_start; sf != NULL && i < stack_trace_limit; sf = sf_next) {
        is_async = in_async;
        if (in_async) {
            sf_next = js_async_caller_frame(sf);
        } else {
            if (js_is_async_function_frame(sf))
                sf_async = sf;
            sf_next = sf->prev_frame;
            if (!sf_next && sf_async) {
                sf_next = js_async_caller_frame(sf_async);
                in_async = true;
            }
        }

        if (backtrace_flags & JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL) {
            backtrace_flags &= ~JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL;
            continue;
        }

        if (backtrace_flags & JS_BACKTRACE_FLAG_NEW_TARGET) {
            if (rt->own_error_stack && sf->is_constructor &&
                js_in_proto_chain(filter_func, sf->cur_func))
                continue;
            backtrace_flags &= ~JS_BACKTRACE_FLAG_NEW_TARGET;
        }
        if (js_is_hidden_frame(ctx, sf) || js_is_class_init_frame(ctx, sf))
            continue;

        p = JS_VALUE_GET_OBJ(sf->cur_func);
        b = NULL;
        backtrace_barrier = false;

        if (js_class_has_bytecode(p->class_id)) {
            b = p->u.func.function_bytecode;
            backtrace_barrier = b->backtrace_barrier;
        }

        if (has_prepare) {
            js_new_callsite_data(ctx, &csd[i], sf);
        } else {
            /* func_name_str is UTF-8 encoded if needed */
            func_name_str = get_func_name(ctx, sf->cur_func);
            if (!func_name_str || func_name_str[0] == '\0' ||
                (rt->own_error_stack && !strcmp(func_name_str, "<eval>")))
                str1 = "<anonymous>";
            else
                str1 = func_name_str;
            is_top = rt->own_error_stack && b && sf->cur_pc &&
                b->func_name == JS_ATOM__eval_ && js_is_file_frame(ctx, b);
            if (rt->own_error_stack && str1 == func_name_str && b &&
                (!strncmp(str1, "get ", 4) || !strncmp(str1, "set ", 4)))
                str1 += 4;
            dbuf_putstr(&dbuf, is_async ? "    at async " : "    at ");
            if (rt->own_error_stack && sf->is_constructor)
                dbuf_putstr(&dbuf, "new ");
            if (!is_top)
                dbuf_putstr(&dbuf, str1);
            JS_FreeCString(ctx, func_name_str);

            if (b && sf->cur_pc) {
                const char *atom_str;
                int line_num1, col_num1;
                uint32_t pc;

                pc = sf->cur_pc - b->byte_code_buf - 1;
                line_num1 = find_line_num(ctx, b, pc, &col_num1);
                atom_str = b->filename ? JS_AtomToCString(ctx, b->filename) : NULL;
                dbuf_printf(&dbuf, is_top ? "%s" : " (%s", atom_str ? atom_str : "<null>");
                JS_FreeCString(ctx, atom_str);
                if (line_num1 != -1)
                    dbuf_printf(&dbuf, ":%d:%d", line_num1, col_num1);
                if (!is_top)
                    dbuf_putc(&dbuf, ')');
            } else if (b) {
                // FIXME(bnoordhuis) Missing `sf->cur_pc = pc` in bytecode
                // handler in JS_CallInternal. Almost never user observable
                // except with intercepting JS proxies that throw exceptions.
                dbuf_printf(&dbuf, " (missing)");
            } else {
                dbuf_printf(&dbuf, " (native)");
            }
            dbuf_putc(&dbuf, '\n');
        }
        i++;

        /* stop backtrace if JS_EVAL_FLAG_BACKTRACE_BARRIER was used */
        if (backtrace_barrier)
            break;
    }
 done:
    if (has_prepare) {
        int j = 0, k;
        stack = JS_NewArray(ctx);
        if (JS_IsException(stack)) {
            stack = JS_NULL;
        } else {
            for (; j < i; j++) {
                JSValue v = js_new_callsite(ctx, &csd[j]);
                if (JS_IsException(v))
                    break;
                if (JS_DefinePropertyValueUint32(ctx, stack, j, v, JS_PROP_C_W_E) < 0)
                    break;
            }
        }
        // Clear the csd's we didn't use in case of error.
        for (k = j; k < i; k++) {
            JS_FreeValue(ctx, csd[k].filename);
            JS_FreeValue(ctx, csd[k].func);
            JS_FreeValue(ctx, csd[k].func_name);
        }
        JSValueConst args[] = {
            error_obj,
            stack,
        };
        JSValue stack2 = JS_Call(ctx, prepare, ctx->error_ctor, countof(args), args);
        JS_FreeValue(ctx, stack);
        if (JS_IsException(stack2))
            stack = JS_NULL;
        else
            stack = stack2;
        JS_FreeValue(ctx, prepare);
        JS_Throw(ctx, saved_exception);
    } else {
        if (rt->own_error_stack && dbuf.size)
            dbuf.size--; /* no final newline */
        if (dbuf_error(&dbuf))
            stack = JS_NULL;
        else
            stack = JS_NewStringLen(ctx, (char *)dbuf.buf, dbuf.size);
        dbuf_free(&dbuf);
    }

    if (JS_IsUndefined(ctx->error_back_trace))
        ctx->error_back_trace = js_dup(stack);
    if (rt->own_error_stack) {
        if (stack_trace_limit == 0 || JS_IsException(stack) ||
            !(has_filter_func || can_store_error_stack(error_obj)))
            JS_FreeValue(ctx, stack);
        else
            js_error_set_own_stack(ctx, error_obj, stack, has_prepare);
    } else if (has_filter_func) {
        // Error.captureStackTrace(): own property, target need not be an Error
        JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_stack, stack,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    } else if (can_store_error_stack(error_obj)) {
        /* genuine Error instance: store as the [[ErrorData]] stack value */
        p = JS_VALUE_GET_OBJ(error_obj);
        JS_FreeValue(ctx, p->u.object_data);
        p->u.object_data = stack;
    } else if (can_add_backtrace(error_obj)) {
        /* DOMException and the like keep an own "stack" data property */
        JS_DefinePropertyValue(ctx, error_obj, JS_ATOM_stack, stack,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    } else {
        JS_FreeValue(ctx, stack);
    }

    JS_FreeValue(ctx, error_obj);
    rt->in_build_stack_trace = false;
}

JSValue JS_NewError(JSContext *ctx)
{
    JSValue obj = JS_NewObjectClass(ctx, JS_CLASS_ERROR);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    build_backtrace(ctx, obj, JS_UNDEFINED, NULL, 0, 0, 0);
    return obj;
}

static JSValue JS_MakeError2(JSContext *ctx, JSErrorEnum error_num,
                             bool add_backtrace, const char *message)
{
    JSValue obj, msg;

    if (error_num == JS_PLAIN_ERROR) {
        obj = JS_NewObjectClass(ctx, JS_CLASS_ERROR);
    } else {
        obj = JS_NewObjectProtoClass(ctx, ctx->native_error_proto[error_num],
                                     JS_CLASS_ERROR);
    }
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    msg = JS_NewString(ctx, message);
    if (JS_IsException(msg))
        msg = JS_NewString(ctx, "Invalid error message");
    if (!JS_IsException(msg)) {
        JS_DefinePropertyValue(ctx, obj, JS_ATOM_message, msg,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    if (add_backtrace)
        build_backtrace(ctx, obj, JS_UNDEFINED, NULL, 0, 0, 0);
    return obj;
}

static JSValue JS_PRINTF_FORMAT_ATTR(4, 0)
JS_MakeError(JSContext *ctx, JSErrorEnum error_num, bool add_backtrace,
             JS_PRINTF_FORMAT const char *fmt, va_list ap)
{
    char buf[256];

    vsnprintf(buf, sizeof(buf), fmt, ap);
    return JS_MakeError2(ctx, error_num, add_backtrace, buf);
}

/* fmt and arguments may be pure ASCII or UTF-8 encoded contents */
static JSValue JS_PRINTF_FORMAT_ATTR(4, 0)
JS_ThrowError2(JSContext *ctx, JSErrorEnum error_num, bool add_backtrace,
               JS_PRINTF_FORMAT const char *fmt, va_list ap)
{
    JSValue obj;

    obj = JS_MakeError(ctx, error_num, add_backtrace, fmt, ap);
    if (unlikely(JS_IsException(obj))) {
        /* out of memory: throw JS_NULL to avoid recursing */
        obj = JS_NULL;
    }
    return JS_Throw(ctx, obj);
}

static JSValue JS_PRINTF_FORMAT_ATTR(3, 0)
JS_ThrowError(JSContext *ctx, JSErrorEnum error_num,
              JS_PRINTF_FORMAT const char *fmt, va_list ap)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf;
    bool add_backtrace;

    /* the backtrace is added later if called from a bytecode function */
    sf = rt->current_stack_frame;
    add_backtrace = !rt->in_out_of_memory &&
        (!sf || (JS_GetFunctionBytecode(sf->cur_func) == NULL));
    return JS_ThrowError2(ctx, error_num, add_backtrace, fmt, ap);
}

static JSValue js_symbol_toString(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv);

#include "quickts_message.h"

#define JS_ERROR_MAP(X)     \
    X(Internal, INTERNAL)   \
    X(Plain, PLAIN)         \
    X(Range, RANGE)         \
    X(Reference, REFERENCE) \
    X(Syntax, SYNTAX)       \
    X(Type, TYPE)           \

#define X(lc, uc)   \
    JSValue JS_PRINTF_FORMAT_ATTR(2, 3)                                 \
    JS_New##lc##Error(JSContext *ctx,                                   \
                      JS_PRINTF_FORMAT const char *fmt, ...)            \
    {                                                                   \
        JSValue val;                                                    \
        va_list ap;                                                     \
                                                                        \
        va_start(ap, fmt);                                              \
        val = JS_MakeError(ctx, JS_##uc##_ERROR,                        \
                           /*add_backtrace*/true, fmt, ap);             \
        va_end(ap);                                                     \
        if (JS_##uc##_ERROR == JS_INTERNAL_ERROR)                       \
            js_set_uncatchable_error(val, true);                        \
        return val;                                                     \
    }                                                                   \
    JSValue JS_PRINTF_FORMAT_ATTR(2, 3)                                 \
    JS_Throw##lc##Error(JSContext *ctx,                                 \
                        JS_PRINTF_FORMAT const char *fmt, ...)          \
    {                                                                   \
        JSValue val;                                                    \
        va_list ap;                                                     \
                                                                        \
        va_start(ap, fmt);                                              \
        val = JS_ThrowError(ctx, JS_##uc##_ERROR, fmt, ap);             \
        va_end(ap);                                                     \
        if (JS_##uc##_ERROR == JS_INTERNAL_ERROR)                       \
            js_set_uncatchable_error(ctx->rt->current_exception, true); \
        return val;                                                     \
    }                                                                   \

JS_ERROR_MAP(X)

#undef X
#undef JS_ERROR_MAP

static int JS_PRINTF_FORMAT_ATTR(3, 4) JS_ThrowTypeErrorOrFalse(JSContext *ctx, int flags, JS_PRINTF_FORMAT const char *fmt, ...)
{
    va_list ap;

    if ((flags & JS_PROP_THROW) ||
        ((flags & JS_PROP_THROW_STRICT) && is_strict_mode(ctx))) {
        va_start(ap, fmt);
        JS_ThrowError(ctx, JS_TYPE_ERROR, fmt, ap);
        va_end(ap);
        return -1;
    } else {
        return false;
    }
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif // __GNUC__
static JSValue JS_ThrowTypeErrorAtom(JSContext *ctx, const char *fmt, JSAtom atom)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    JS_AtomGetStr(ctx, buf, sizeof(buf), atom);
    return JS_ThrowTypeError(ctx, fmt, buf);
}

static JSValue JS_ThrowSyntaxErrorAtom(JSContext *ctx, const char *fmt, JSAtom atom)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    JS_AtomGetStr(ctx, buf, sizeof(buf), atom);
    return JS_ThrowSyntaxError(ctx, fmt, buf);
}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop // ignored "-Wformat-nonliteral"
#endif // __GNUC__

static bool js_atom_is_private(JSContext *ctx, JSAtom atom)
{
    return !__JS_AtomIsTaggedInt(atom) &&
        (ctx->rt->atom_array[atom]->atom_type == JS_ATOM_TYPE_PRIVATE ||
         (ctx->rt->atom_array[atom]->atom_type == JS_ATOM_TYPE_STRING &&
          ctx->rt->atom_array[atom]->len > 0 && string_get(ctx->rt->atom_array[atom], 0) == '#'));
}

static int JS_ThrowTypeErrorReadOnly(JSContext *ctx, int flags, JSAtom atom)
{
    if ((flags & JS_PROP_THROW) ||
        ((flags & JS_PROP_THROW_STRICT) && is_strict_mode(ctx))) {
        /* only private methods have a name with # */
        JS_ThrowTypeError(ctx, js_atom_is_private(ctx, atom) ? "Trying to access an undefined private setter" :
                          "Attempted to assign to readonly property.");
        return -1;
    } else {
        return false;
    }
}

JSValue JS_ThrowOutOfMemory(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    if (!rt->in_out_of_memory) {
        size_t limit = rt->malloc_state.malloc_limit;

        rt->in_out_of_memory = true;
        /* at the limit of JS_SetMemoryLimit() there is no room for the error
           itself, and `null` would be thrown */
        if (limit != 0 && limit < SIZE_MAX - 16384)
            rt->malloc_state.malloc_limit = (limit > rt->malloc_state.malloc_size ?
                                             limit : rt->malloc_state.malloc_size) + 16384;
        JS_ThrowInternalError(ctx, "out of memory");
        /* a script can recover from it, unlike from the other internal errors */
        js_set_uncatchable_error(rt->current_exception, false);
        /* some room, so that the `catch` that gets the error can run. Only a
           few times, or a loop of them could go past the limit */
        if (limit != 0 && limit < SIZE_MAX - 65536 && rt->oom_grants < 8) {
            rt->oom_grants++;
            limit += limit / 32 > 65536 ? 65536 : limit / 32 < 16384 ? 16384 : limit / 32;
        }
        rt->malloc_state.malloc_limit = limit;
        rt->in_out_of_memory = false;
    }
    return JS_EXCEPTION;
}

static JSValue JS_ThrowStackOverflow(JSContext *ctx)
{
    return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded.");
}

static JSValue JS_ThrowTypeErrorNotAConstructor(JSContext *ctx,
                                                JSValueConst func_obj)
{
    return js_throw_not_constructor(ctx, func_obj);
}

static JSValue JS_ThrowTypeErrorNotAFunction(JSContext *ctx, JSValueConst func)
{
    return js_throw_not_function(ctx, func);
}

/* a property of null or undefined was read */
static JSValue js_throw_get_property(JSContext *ctx, JSValueConst obj, JSAtom prop)
{
    const char *what = JS_IsNull(obj) ? "null" : "undefined";
    char buf[ATOM_GET_STR_BUF_SIZE];

    if ((prop == JS_ATOM_Symbol_iterator || prop == JS_ATOM_Symbol_asyncIterator) &&
        js_throw_not_object(ctx, JS_NOTE_ITER, obj))
        return JS_EXCEPTION;
    if (js_throw_not_object(ctx, JS_NOTE_GET, obj))
        return JS_EXCEPTION;
    return JS_ThrowTypeError(ctx, "%s is not an object (reading '%s')", what,
                             JS_AtomGetStr(ctx, buf, sizeof(buf), prop));
}

static JSValue JS_ThrowTypeErrorNotAnObject(JSContext *ctx)
{
    return JS_ThrowTypeError(ctx, "not an object");
}

static JSValue JS_ThrowTypeErrorNotASymbol(JSContext *ctx)
{
    return JS_ThrowTypeError(ctx, "not a symbol");
}

static JSValue JS_ThrowReferenceErrorNotDefined(JSContext *ctx, JSAtom name)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    return JS_ThrowReferenceError(ctx, "%s is not defined",
                                  JS_AtomGetStr(ctx, buf, sizeof(buf), name));
}

static JSValue JS_ThrowReferenceErrorUninitialized(JSContext *ctx, JSAtom name)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    if (name == JS_ATOM_this)
        return JS_ThrowReferenceError(ctx, "'super()' must be called in derived constructor before accessing |this| or returning non-object.");
    if (name == JS_ATOM_NULL)
        return JS_ThrowReferenceError(ctx, "Cannot access uninitialized variable.");
    return JS_ThrowReferenceError(ctx, "Cannot access '%s' before initialization.",
                                  JS_AtomGetStr(ctx, buf, sizeof(buf), name));
}

static JSValue JS_ThrowReferenceErrorUninitialized2(JSContext *ctx,
                                                    JSFunctionBytecode *b,
                                                    int idx, bool is_ref)
{
    JSAtom atom = JS_ATOM_NULL;
    if (is_ref) {
        atom = b->closure_var[idx].var_name;
    } else {
        /* not present if the function is stripped and contains no eval() */
        if (b->vardefs)
            atom = b->vardefs[b->arg_count + idx].var_name;
    }
    return JS_ThrowReferenceErrorUninitialized(ctx, atom);
}

static void JS_ThrowInterrupted(JSContext *ctx)
{
    JS_ThrowInternalError(ctx, "interrupted");
    JS_SetUncatchableError(ctx, ctx->rt->current_exception);
}

static no_inline __exception int __js_poll_interrupts(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    ctx->interrupt_counter = JS_INTERRUPT_COUNTER_INIT;
    if (rt->interrupt_handler) {
        if (rt->interrupt_handler(ctx, rt->interrupt_opaque)) {
            JS_ThrowInterrupted(ctx);
            return -1;
        }
    }
    return 0;
}

static inline __exception int js_poll_interrupts(JSContext *ctx)
{
    if (unlikely(--ctx->interrupt_counter <= 0)) {
        return __js_poll_interrupts(ctx);
    } else {
        return 0;
    }
}

