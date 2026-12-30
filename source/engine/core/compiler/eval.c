/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
static JSValue JS_EvalFunctionInternal(JSContext *ctx, JSValue fun_obj,
                                       JSValueConst this_obj,
                                       JSVarRef **var_refs, JSStackFrame *sf)
{
    JSValue ret_val;
    uint32_t tag;

    tag = JS_VALUE_GET_TAG(fun_obj);
    if (tag == JS_TAG_FUNCTION_BYTECODE) {
        fun_obj = js_closure(ctx, fun_obj, var_refs, sf);
        ret_val = JS_CallFree(ctx, fun_obj, this_obj, 0, NULL);
    } else if (tag == JS_TAG_MODULE) {
        JSModuleDef *m;
        m = JS_VALUE_GET_PTR(fun_obj);
        /* the module refcount should be >= 2 */
        JS_FreeValue(ctx, fun_obj);
        if (js_create_module_function(ctx, m) < 0)
            goto fail;
        if (js_link_module(ctx, m) < 0)
            goto fail;
        ret_val = js_evaluate_module(ctx, m);
        if (JS_IsException(ret_val)) {
        fail:
            return JS_EXCEPTION;
        }
    } else {
        JS_FreeValue(ctx, fun_obj);
        ret_val = JS_ThrowTypeError(ctx, "bytecode function expected");
    }
    return ret_val;
}

JSValue JS_EvalFunction(JSContext *ctx, JSValue fun_obj)
{
    return JS_EvalFunctionInternal(ctx, fun_obj, ctx->global_obj, NULL, NULL);
}

#ifndef QJS_DISABLE_PARSER

/* 'input' must be zero terminated i.e. input[input_len] = '\0'. */
/* `export_name` and `input` may be pure ASCII or UTF-8 encoded */
/* `pcjs` is NULL, or says how to read the source (TS_CJS_x) and, when the
   imports of a module are all types, receives TS_CJS_TYPES. *pesm tells if
   there was syntax of an ES module, *puses what a CommonJS one refers to. */
static JSValue js_eval_source(JSContext *ctx, JSValueConst this_obj,
                              const char *input, size_t input_len,
                              const char *filename, int line, int flags, int scope_idx,
                              int *pcjs, bool *pesm, int *puses, JSValue *pconflict)
{
    JSParseState s1, *s = &s1;
    int err, eval_type;
    JSValue fun_obj, ret_val;
    JSStackFrame *sf;
    JSVarRef **var_refs;
    JSFunctionBytecode *b;
    JSFunctionDef *fd;
    JSModuleDef *m;
    bool is_strict_mode;
    JSValue imports = JS_UNDEFINED;
    int jsx_reqs = 0;

    js_parse_init(ctx, s, input, input_len, filename, line);
    for (const uint8_t *p = s->buf_start; p < s->buf_end; p++) {
        if (*p >= 0x80) {
            s->has_wide = true;
            break;
        }
    }
    s->dyn_params_end = ctx->rt->dyn_params_end;
    ctx->rt->dyn_params_end = 0;
    s->cjs_conflict = pconflict;
    s->cjs = pcjs && *pcjs != TS_CJS_ESM ? *pcjs : TS_CJS_NONE;
    s->ts = (flags & JS_EVAL_FLAG_TYPESCRIPT) != 0;
    s->ts_declaration = s->ts && (flags & JS_EVAL_FLAG_TS_DECLARATION) != 0;
    s->ts_legacy_decorators = s->ts && (flags & JS_EVAL_FLAG_TS_LEGACY_DECORATORS) != 0;
    s->ts_decorator_metadata = s->ts_legacy_decorators && (flags & JS_EVAL_FLAG_TS_DECORATOR_METADATA) != 0;
    s->ts_assign_fields = s->ts && (flags & JS_EVAL_FLAG_TS_ASSIGN_CLASS_FIELDS) != 0;
    s->ts_loose_nulls = s->ts && (flags & JS_EVAL_FLAG_TS_LOOSE_NULLS) != 0;
    s->jsx = (flags & JS_EVAL_FLAG_JSX) != 0;
    s->jsx_opt.dev = (flags & JS_EVAL_FLAG_JSX_DEV) != 0;
    skip_shebang(&s->buf_ptr, s->buf_end);

    eval_type = flags & JS_EVAL_TYPE_MASK;
    m = NULL;
    if (eval_type == JS_EVAL_TYPE_DIRECT) {
        JSObject *p;
        sf = ctx->rt->current_stack_frame;
        assert(sf != NULL);
        assert(JS_VALUE_GET_TAG(sf->cur_func) == JS_TAG_OBJECT);
        p = JS_VALUE_GET_OBJ(sf->cur_func);
        assert(js_class_has_bytecode(p->class_id));
        b = p->u.func.function_bytecode;
        var_refs = p->u.func.var_refs;
        is_strict_mode = b->is_strict_mode;
    } else {
        sf = NULL;
        b = NULL;
        var_refs = NULL;
        /* tsc puts "use strict" at the top of every file that it does not
           emit as an ES module, so TypeScript is always strict */
        is_strict_mode = (flags & JS_EVAL_FLAG_STRICT) != 0 || s->ts;
        if (eval_type == JS_EVAL_TYPE_MODULE && !s->cjs) {
            JSAtom module_name = JS_NewAtom(ctx, filename);
            if (module_name == JS_ATOM_NULL)
                return JS_EXCEPTION;
            m = js_new_module_def(ctx, module_name);
            if (!m)
                return JS_EXCEPTION;
            m->ts = s->ts;
            m->ts_metadata = s->ts_decorator_metadata;
            is_strict_mode = true;
        }
    }
    fd = js_new_function_def(ctx, NULL, !s->cjs, false, filename, line, 1);
    if (!fd)
        goto fail1;
    s->cur_func = fd;
    fd->eval_type = eval_type;
    fd->has_this_binding = (eval_type != JS_EVAL_TYPE_DIRECT);
    fd->backtrace_barrier = ((flags & JS_EVAL_FLAG_BACKTRACE_BARRIER) != 0);
    if (eval_type == JS_EVAL_TYPE_DIRECT) {
        fd->new_target_allowed = b->new_target_allowed;
        fd->super_call_allowed = b->super_call_allowed;
        fd->super_allowed = b->super_allowed;
        fd->arguments_allowed = b->arguments_allowed;
    } else {
        fd->new_target_allowed = false;
        fd->super_call_allowed = false;
        fd->super_allowed = false;
        fd->arguments_allowed = true;
    }
    fd->is_strict_mode = is_strict_mode;
    fd->func_name = JS_DupAtom(ctx, JS_ATOM__eval_);
    if (s->cjs && ts_cjs_init(s))
        goto fail;
    if (pcjs && !s->cjs && ts_esm_names_init(ctx, fd))
        goto fail;
    if (b) {
        if (add_closure_variables(ctx, fd, b, scope_idx))
            goto fail;
    }
    fd->module = m;
    fd->ts = s->ts;
    fd->ts_hoist = pcjs != NULL;
    if (m != NULL || (flags & JS_EVAL_FLAG_ASYNC)) {
        fd->in_function_body = true;
        fd->func_kind = JS_FUNC_ASYNC;
    }
    s->is_module = (m != NULL);
    s->allow_html_comments = !s->is_module;

    push_scope(s); /* body scope */
    fd->body_scope = fd->scope_level;

    err = js_parse_program(s) || js_annexb_functions(ctx, fd);
    if (!err)
        fd->text = expr_notes_finish(s, eval_type == JS_EVAL_TYPE_DIRECT ||
                                     eval_type == JS_EVAL_TYPE_INDIRECT);
    js_free_rt(ctx->rt, s->notes);
    s->notes = NULL;
    s->note_count = s->note_size = 0;
    js_free(ctx, s->ts_erased);
    s->ts_erased = NULL;
    s->ts_erased_count = 0;
    if (err) {
    fail:
        JS_FreeAtom(ctx, s->ts_eq_name);
        s->ts_eq_name = JS_ATOM_NULL;
        free_token(s, &s->token);
        js_free_function_def(ctx, fd);
        if (pesm)
            *pesm = s->esm;
        goto fail1;
    }
    if (pesm)
        *pesm = s->esm || fd->has_await;

    if (m != NULL)
        m->has_tla = fd->has_await;
    ts_export_equals_end(s, fd);
    ts_elide_aliases(ctx, fd);
    if (s->ts && m)
        ts_drop_shadowed_imports(ctx, fd);
    if (ts_apply_moves(ctx, fd))
        goto fail;
    if (s->cjs) {
        fd->ts_cjs_uses = &s->cjs_uses;
        if (ts_cjs_finish(s, &imports))
            goto fail;
    } else if (s->jsx_opt.used) {
        if (m)
            jsx_reqs = m->req_module_entries_count;
        if (ts_jsx_add_imports(s))
            goto fail;
        jsx_reqs = m->req_module_entries_count - jsx_reqs;
    }

    /* create the function object and all the enclosed functions */
    fun_obj = js_create_function(ctx, fd);
    if (JS_IsException(fun_obj)) {
        JS_FreeValue(ctx, imports);
        goto fail1;
    }
    if (s->cjs) {
        *puses = s->cjs_uses;
        return ts_cjs_closure(ctx, fun_obj, imports, s->cjs_uses);
    }
    /* Could add a flag to avoid resolution if necessary */
    if (m) {
        m->func_obj = fun_obj;
        if (s->ts && ts_elide_imports(ctx, m, fun_obj))
            goto fail1;
        if (pcjs && !*pesm) {
            if (s->ts && *pcjs != TS_CJS_ESM &&
                m->req_module_entries_count == jsx_reqs) {
                /* it only imported types */
                *pcjs = TS_CJS_TYPES;
                goto fail1;
            }
            *pesm = m->req_module_entries_count > 0;
        }
        /* the host links a module that has an owner */
        if (!JS_IsObject(ctx->rt->script_owner) && js_resolve_module(ctx, m) < 0)
            goto fail1;
        fun_obj = JS_NewModuleValue(ctx, m);
    }
    if (flags & JS_EVAL_FLAG_COMPILE_ONLY) {
        ret_val = fun_obj;
    } else {
        ret_val = JS_EvalFunctionInternal(ctx, fun_obj, this_obj, var_refs, sf);
    }
    return ret_val;
 fail1:
    if (m) {
        // modules that were resolved while this one was being resolved
        // (import cycles) may point to it
        js_unresolve_modules(ctx, m);
        js_free_module_def(ctx, m);
    }
    return JS_EXCEPTION;
}

/* A SyntaxError may only mean that the source is of the other format; a lack of
   stack or memory does not. */
static bool ts_cjs_is_syntax_error(JSContext *ctx, JSValueConst err)
{
    return JS_IsError(err) &&
        JS_VALUE_GET_OBJ(err)->shape->proto ==
        JS_VALUE_GET_OBJ(ctx->native_error_proto[JS_SYNTAX_ERROR]);
}

static JSValue js_eval_source_cjs(JSContext *ctx, JSValueConst this_obj,
                                  const char *input, size_t input_len,
                                  const char *filename, int line, int flags, int scope_idx,
                                  JSValue *pconflict)
{
    JSValue ret, err = JS_UNDEFINED;
    bool esm = false;
    int cjs = TS_CJS_BODY, uses = 0;

    if ((flags & JS_EVAL_TYPE_MASK) != JS_EVAL_TYPE_MODULE ||
        !(flags & JS_EVAL_FLAG_COMPILE_ONLY))
        return JS_ThrowTypeError(ctx, "invalid flags for a CommonJS module");
    ret = js_eval_source(ctx, this_obj, input, input_len, filename, line,
                         flags, scope_idx, &cjs, &esm, &uses, pconflict);
    if (JS_IsException(ret)) {
        bool was_esm = esm;
        /* An ES module can also fail before its first import or export, on
           `const module = ...` for one. Then this error is the one to report
           if the source is not an ES module either. */
        err = JS_GetException(ctx);
        if (!ts_cjs_is_syntax_error(ctx, err))
            return JS_Throw(ctx, err);
        cjs = TS_CJS_NONE;
        esm = false;
        ret = js_eval_source(ctx, this_obj, input, input_len, filename, line,
                             flags, scope_idx, &cjs, &esm, &uses, pconflict);
        if (cjs == TS_CJS_TYPES) {
            JS_FreeValue(ctx, err);
            err = JS_UNDEFINED;
            uses = 0;
            ret = js_eval_source(ctx, this_obj, input, input_len, filename, line,
                                 flags, scope_idx, &cjs, &esm, &uses, pconflict);
            if (JS_IsException(ret))
                return ret;
        } else if (esm) {
            JS_FreeValue(ctx, err);
            return ret;
        } else {
            if (!JS_IsException(ret)) {
                /* not one: it cannot stay loaded */
                js_unresolve_modules(ctx, JS_VALUE_GET_PTR(ret));
                js_free_module_def(ctx, JS_VALUE_GET_PTR(ret));
                return JS_Throw(ctx, err);
            }
            ret = JS_GetException(ctx);
            if (!ts_cjs_is_syntax_error(ctx, ret)) {
                JS_FreeValue(ctx, err);
                return JS_Throw(ctx, ret);
            }
            /* it stopped at an import or export */
            JS_FreeValue(ctx, was_esm ? err : ret);
            return JS_Throw(ctx, was_esm ? ret : err);
        }
    }

    /* it fits CommonJS: does it need it? *pconflict says why it does not fit,
       if so it can only be an ES module */
    if ((uses & TS_CJS_USES_MODULE) ||
        ((uses & TS_CJS_USES_REQUIRE) && !(flags & JS_EVAL_FLAG_FILE_ESM)) ||
        ((flags & JS_EVAL_FLAG_FILE_CJS) && !(uses & TS_CJS_USES_META))) {
    is_cjs:
        if (JS_IsUndefined(*pconflict))
            return ret;
        JS_FreeValue(ctx, ret);
        ret = *pconflict;
        *pconflict = JS_UNDEFINED;
        return JS_Throw(ctx, ret);
    }
    cjs = TS_CJS_ESM;
    esm = false;
    err = js_eval_source(ctx, this_obj, input, input_len, filename, line,
                         flags, scope_idx, &cjs, &esm, &uses, pconflict);
    if (JS_IsException(err) && !esm) {
        err = JS_GetException(ctx);
        if (ts_cjs_is_syntax_error(ctx, err)) {
            /* it only works in sloppy mode */
            JS_FreeValue(ctx, err);
            goto is_cjs;
        }
        err = JS_Throw(ctx, err);
    }
    JS_FreeValue(ctx, ret);
    return err;
}

/* A source in UTF-16, with its byte order mark, as tsc and Bun read it: the
   bytes FF FE or FE FF cannot start UTF-8 text. Returns the text in UTF-8,
   without the mark, ending with a null byte; NULL if out of memory. */
static char *js_utf16_source(JSContext *ctx, const char *input, size_t input_len,
                             size_t *plen)
{
    const uint8_t *p = (const uint8_t *)input + 2;
    size_t n = (input_len - 2) / 2, i, len = 0;
    bool le = (uint8_t)input[0] == 0xFF;
    uint8_t *buf;

    buf = js_malloc(ctx, n * 3 + 1);
    if (!buf)
        return NULL;
    for (i = 0; i < n; i++) {
        uint32_t c = le ? p[2 * i] | p[2 * i + 1] << 8 : p[2 * i] << 8 | p[2 * i + 1];
        if (is_hi_surrogate(c) && i + 1 < n) {
            uint32_t d = le ? p[2 * i + 2] | p[2 * i + 3] << 8 : p[2 * i + 2] << 8 | p[2 * i + 3];
            if (is_lo_surrogate(d)) {
                c = from_surrogate(c, d);
                i++;
            }
        }
        if (is_surrogate(c))
            c = 0xFFFD;
        len += utf8_encode(buf + len, c);
    }
    buf[len] = '\0';
    *plen = len;
    return (char *)buf;
}

static JSValue __JS_EvalInternal(JSContext *ctx, JSValueConst this_obj,
                                 const char *input, size_t input_len,
                                 const char *filename, int line, int flags, int scope_idx)
{
    JSValue ret, conflict = JS_UNDEFINED;

    if (input_len >= 2 && (((uint8_t)input[0] == 0xFF && (uint8_t)input[1] == 0xFE) ||
                           ((uint8_t)input[0] == 0xFE && (uint8_t)input[1] == 0xFF))) {
        size_t len;
        char *text = js_utf16_source(ctx, input, input_len, &len);
        if (!text)
            return JS_EXCEPTION;
        ret = __JS_EvalInternal(ctx, this_obj, text, len, filename, line, flags, scope_idx);
        js_free(ctx, text);
        return ret;
    }
    if (!(flags & JS_EVAL_FLAG_COMMONJS))
        return js_eval_source(ctx, this_obj, input, input_len, filename, line,
                              flags, scope_idx, NULL, NULL, NULL, NULL);
    ret = js_eval_source_cjs(ctx, this_obj, input, input_len, filename, line,
                             flags, scope_idx, &conflict);
    JS_FreeValue(ctx, conflict);
    return ret;
}

#endif // QJS_DISABLE_PARSER

/* the indirection is needed to make 'eval' optional */
static JSValue JS_EvalInternal(JSContext *ctx, JSValueConst this_obj,
                               const char *input, size_t input_len,
                               const char *filename, int line, int flags, int scope_idx)
{
    JSRuntime *rt = ctx->rt;

    if (unlikely(!ctx->eval_internal)) {
        return JS_ThrowTypeError(ctx, "eval is not supported");
    }
    if (!rt->current_stack_frame) {
        JS_FreeValueRT(rt, ctx->error_back_trace);
        ctx->error_back_trace = JS_UNDEFINED;
    }
    return ctx->eval_internal(ctx, this_obj, input, input_len, filename, line,
                              flags, scope_idx);
}

// returns a string, JS_UNDEFINED if |obj| has no code, or JS_EXCEPTION
static JSValue js_get_code_for_eval(JSContext *ctx, JSValueConst obj)
{
    JSRuntime *rt = ctx->rt;
    JSValue code;

    if (!JS_IsObject(obj) || !rt->dynamic_code_hooks.get_code_for_eval)
        return JS_UNDEFINED;
    code = rt->dynamic_code_hooks.get_code_for_eval(ctx, obj,
                                                    rt->dynamic_code_hooks_opaque);
    if (JS_IsException(code) || JS_IsString(code) || JS_IsUndefined(code))
        return code;
    JS_FreeValue(ctx, code);
    return JS_ThrowTypeError(ctx, "get_code_for_eval returned a non-string");
}

static void JS_PRINTF_FORMAT_ATTR(2, 3)
js_throw_eval_error(JSContext *ctx, JS_PRINTF_FORMAT const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    JS_ThrowError(ctx, JS_EVAL_ERROR, fmt, ap);
    va_end(ap);
}

static int js_ensure_can_compile(JSContext *ctx, const JSCompileInfo *info)
{
    JSRuntime *rt = ctx->rt;

    if (!rt->dynamic_code_hooks.ensure_can_compile)
        return 0;
    if (!rt->dynamic_code_hooks.ensure_can_compile(ctx, info,
                                                   rt->dynamic_code_hooks_opaque))
        return 0;
    // the hook should have thrown, throw an EvalError like browsers do
    if (!JS_HasException(ctx))
        js_throw_eval_error(ctx, "Code generation from strings disallowed for this context");
    return -1;
}

static JSValue js_eval_string(JSContext *ctx, JSValueConst this_obj,
                              JSValueConst val, int flags, int scope_idx)
{
    JSValue ret;
    const char *str;
    size_t len;

    str = JS_ToCStringLen(ctx, &len, val);
    if (!str)
        return JS_EXCEPTION;
    ret = JS_EvalInternal(ctx, this_obj, str, len, "<input>", 1, flags, scope_idx);
    JS_FreeCString(ctx, str);
    return ret;
}

// PerformEval from the spec
static JSValue JS_EvalObject(JSContext *ctx, JSValueConst this_obj,
                             JSValueConst val, int flags, int scope_idx)
{
    JSCompileInfo info;
    JSValue code, ret;

    code = JS_UNDEFINED;
    if (!JS_IsString(val)) {
        code = js_get_code_for_eval(ctx, val);
        if (JS_IsException(code))
            return JS_EXCEPTION;
        if (JS_IsUndefined(code))
            return js_dup(val);
    }
    info = (JSCompileInfo){
        .type = JS_COMPILE_INDIRECT_EVAL,
        .code_string = JS_IsUndefined(code) ? val : code,
        .body_string = JS_IsUndefined(code) ? val : code,
        .body_arg = val,
    };
    if ((flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_DIRECT)
        info.type = JS_COMPILE_DIRECT_EVAL;
    if (js_ensure_can_compile(ctx, &info)) {
        JS_FreeValue(ctx, code);
        return JS_EXCEPTION;
    }
    ret = js_eval_string(ctx, this_obj, info.code_string, flags, scope_idx);
    JS_FreeValue(ctx, code);
    return ret;
}

JSValue JS_EvalThis(JSContext *ctx, JSValueConst this_obj,
                    const char *input, size_t input_len,
                    const char *filename, int eval_flags)
{
    JSEvalOptions options = {
        .version = JS_EVAL_OPTIONS_VERSION,
        .filename = filename,
        .line_num = 1,
        .eval_flags = eval_flags
    };
    return JS_EvalThis2(ctx, this_obj, input, input_len, &options);
}

JSValue JS_EvalThis2(JSContext *ctx, JSValueConst this_obj,
                     const char *input, size_t input_len,
                     JSEvalOptions *options)
{
    const char *filename = "<unnamed>";
    int line = 1;
    int eval_flags = 0;
    if (options) {
        if (options->version != JS_EVAL_OPTIONS_VERSION)
            return JS_ThrowInternalError(ctx, "bad JSEvalOptions version");
        if (options->filename)
            filename = options->filename;
        if (options->line_num != 0)
            line = options->line_num;
        eval_flags = options->eval_flags;
    }
    JSValue ret;

    assert((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_GLOBAL ||
           (eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE);
    ret = JS_EvalInternal(ctx, this_obj, input, input_len, filename, line,
                          eval_flags, -1);
    return ret;
}

JSValue JS_Eval(JSContext *ctx, const char *input, size_t input_len,
                const char *filename, int eval_flags)
{
    JSEvalOptions options = {
        .version = JS_EVAL_OPTIONS_VERSION,
        .filename = filename,
        .line_num = 1,
        .eval_flags = eval_flags
    };
    return JS_EvalThis2(ctx, ctx->global_obj, input, input_len, &options);
}

JSValue JS_Eval2(JSContext *ctx, const char *input, size_t input_len, JSEvalOptions *options)
{
    return JS_EvalThis2(ctx, ctx->global_obj, input, input_len, options);
}

int JS_LinkModule(JSContext *ctx, JSValueConst obj)
{
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
        JSModuleDef *m = JS_VALUE_GET_PTR(obj);
        if (js_create_module_function(ctx, m) < 0 || js_link_module(ctx, m) < 0)
            return -1;
    }
    return 0;
}

int JS_ResolveModule(JSContext *ctx, JSValueConst obj)
{
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
        JSModuleDef *m = JS_VALUE_GET_PTR(obj);
        if (js_resolve_module(ctx, m) < 0) {
            js_free_modules(ctx, JS_FREE_MODULE_NOT_RESOLVED);
            return -1;
        }
    }
    return 0;
}

/*******************************************************************/
/* object list */

typedef struct {
    JSObject *obj;
    uint32_t hash_next; /* -1 if no next entry */
} JSObjectListEntry;

/* XXX: reuse it to optimize weak references */
typedef struct {
    JSObjectListEntry *object_tab;
    int object_count;
    int object_size;
    uint32_t *hash_table;
    uint32_t hash_size;
} JSObjectList;

