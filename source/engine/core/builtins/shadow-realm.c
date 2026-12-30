/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
/* spec: GetWrappedValue. 'ctx' is the realm that receives the value */
static JSValue js_get_wrapped_value(JSContext *ctx, JSValueConst val)
{
    if (!JS_IsObject(val))
        return js_dup(val);
    if (!JS_IsFunction(ctx, val))
        return JS_ThrowTypeError(ctx, "only primitives and functions can cross a ShadowRealm boundary");
    return js_wrapped_function_create(ctx, val);
}

static JSValue js_wrapped_function_call(JSContext *caller_ctx, JSValueConst func_obj,
                                        JSValueConst this_val,
                                        int argc, JSValueConst *argv, int flags)
{
    JSWrappedFunction *s = JS_VALUE_GET_OBJ(func_obj)->u.opaque;
    JSContext *ctx = s->realm, *target_realm;
    JSValue *args, this_arg, ret, val;
    int i, count = 0;

    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    target_realm = JS_GetFunctionRealm(ctx, s->target);
    if (!target_realm)
        return JS_EXCEPTION;
    args = js_malloc(ctx, sizeof(args[0]) * max_int(argc, 1));
    if (!args)
        return JS_EXCEPTION;
    ret = JS_EXCEPTION;
    for (i = 0; i < argc; i++) {
        args[i] = js_get_wrapped_value(target_realm, argv[i]);
        if (JS_IsException(args[i]))
            goto fail;
        count++;
    }
    this_arg = js_get_wrapped_value(target_realm, this_val);
    if (JS_IsException(this_arg))
        goto fail;
    val = JS_Call(ctx, s->target, this_arg, argc, vc(args));
    JS_FreeValue(ctx, this_arg);
    if (JS_IsException(val))
        goto fail;
    ret = js_get_wrapped_value(ctx, val);
    JS_FreeValue(ctx, val);
    goto done;
 fail:
    /* the error must be of the realm of the wrapped function */
    ret = js_shadow_realm_rethrow(ctx, JS_TYPE_ERROR);
 done:
    for (i = 0; i < count; i++)
        JS_FreeValue(ctx, args[i]);
    js_free(ctx, args);
    return ret;
}

static JSValue js_shadow_realm_constructor(JSContext *ctx, JSValueConst new_target,
                                           int argc, JSValueConst *argv)
{
    JSRuntime *rt = ctx->rt;
    JSContext *realm;
    JSValue obj;

    obj = js_create_from_ctor(ctx, new_target, JS_CLASS_SHADOW_REALM);
    if (JS_IsException(obj))
        return obj;
    JS_VALUE_GET_OBJ(obj)->u.opaque = NULL;
    realm = JS_NewContext(rt);
    if (!realm) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    JS_VALUE_GET_OBJ(obj)->u.opaque = realm;
    if (rt->shadow_realm_func &&
        rt->shadow_realm_func(realm, rt->shadow_realm_opaque) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSContext *js_shadow_realm_get(JSContext *ctx, JSValueConst this_val)
{
    return JS_GetOpaque2(ctx, this_val, JS_CLASS_SHADOW_REALM);
}

static JSValue js_shadow_realm_evaluate(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv)
{
    JSContext *realm = js_shadow_realm_get(ctx, this_val);
    JSValue val, ret;

    if (!realm)
        return JS_EXCEPTION;
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "the source text must be a string");
    val = js_eval_string(realm, realm->global_obj, argv[0],
                         JS_EVAL_TYPE_INDIRECT | JS_EVAL_FLAG_COMPILE_ONLY, -1);
    if (JS_IsException(val))
        return js_shadow_realm_rethrow(ctx, JS_SYNTAX_ERROR);
    val = JS_EvalFunctionInternal(realm, val, realm->global_obj, NULL, NULL);
    if (JS_IsException(val))
        return js_shadow_realm_rethrow(ctx, JS_TYPE_ERROR);
    ret = js_get_wrapped_value(ctx, val);
    JS_FreeValue(ctx, val);
    return ret;
}

/* These two run as jobs of the other realm: func_data[0] is a function of the
   one that called importValue(). The module is loaded: get func_data[1] */
static JSValue js_shadow_realm_import_fulfilled(JSContext *ctx, JSValueConst this_val,
                                                int argc, JSValueConst *argv, int magic,
                                                JSValueConst *func_data)
{
    JSValue val, ret;
    JSAtom name;
    int present;

    ctx = JS_GetFunctionRealm(ctx, func_data[0]);
    name = JS_ValueToAtom(ctx, func_data[1]);
    if (name == JS_ATOM_NULL)
        return JS_EXCEPTION;
    present = JS_GetOwnProperty(ctx, NULL, argv[0], name);
    if (present <= 0) {
        if (!present)
            JS_ThrowTypeErrorAtom(ctx, "the module has no export '%s'", name);
        val = JS_EXCEPTION;
    } else {
        val = JS_GetProperty(ctx, argv[0], name);
    }
    JS_FreeAtom(ctx, name);
    if (JS_IsException(val))
        return js_shadow_realm_rethrow(ctx, JS_TYPE_ERROR);
    ret = js_get_wrapped_value(ctx, val);
    JS_FreeValue(ctx, val);
    return ret;
}

static JSValue js_shadow_realm_import_rejected(JSContext *ctx, JSValueConst this_val,
                                               int argc, JSValueConst *argv, int magic,
                                               JSValueConst *func_data)
{
    ctx = JS_GetFunctionRealm(ctx, func_data[0]);
    JS_Throw(ctx, js_dup(argv[0]));
    return js_shadow_realm_rethrow(ctx, JS_TYPE_ERROR);
}

static JSValue js_shadow_realm_import_value(JSContext *ctx, JSValueConst this_val,
                                            int argc, JSValueConst *argv)
{
    JSContext *realm = js_shadow_realm_get(ctx, this_val);
    JSValue specifier, basename_val = JS_NULL, inner, inner_funcs[2];
    JSValue promise = JS_EXCEPTION, funcs[2], capability[2];
    JSValueConst args[6];
    JSStackFrame *sf;
    int ret;

    if (!realm)
        return JS_EXCEPTION;
    specifier = JS_ToString(ctx, argv[0]);
    if (JS_IsException(specifier))
        return JS_EXCEPTION;
    if (!JS_IsString(argv[1])) {
        JS_FreeValue(ctx, specifier);
        return JS_ThrowTypeError(ctx, "the export name must be a string");
    }
    /* relative to the script or module that calls */
    for (sf = ctx->rt->current_stack_frame; sf; sf = sf->prev_frame) {
        JSObject *p;
        if (JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT)
            continue;
        p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (js_class_has_bytecode(p->class_id)) {
            basename_val = JS_AtomToString(ctx, p->u.func.function_bytecode->filename);
            break;
        }
    }
    if (JS_IsException(basename_val))
        goto done;
    inner = JS_NewPromiseCapability(realm, inner_funcs);
    if (JS_IsException(inner))
        goto done;
    args[0] = inner_funcs[0];
    args[1] = inner_funcs[1];
    args[2] = basename_val;
    args[3] = specifier;
    args[4] = JS_UNDEFINED;
    args[5] = js_int32(JS_IMPORT_PHASE_EVALUATION);
    ret = JS_EnqueueJob(realm, js_dynamic_import_job, 6, args);
    JS_FreeValue(realm, inner_funcs[0]);
    JS_FreeValue(realm, inner_funcs[1]);
    if (ret == 0) {
        args[0] = ctx->promise_ctor;
        args[1] = argv[1];
        funcs[0] = JS_NewCFunctionData(ctx, js_shadow_realm_import_fulfilled, 1, 0, 2, args);
        funcs[1] = JS_NewCFunctionData(ctx, js_shadow_realm_import_rejected, 1, 0, 1, args);
        promise = JS_NewPromiseCapability(ctx, capability);
        if (!JS_IsException(promise)) {
            /* not js_promise_then(), which would use the Promise of the realm */
            if (JS_IsException(funcs[0]) || JS_IsException(funcs[1]) ||
                perform_promise_then(ctx, inner, vc(funcs), vc(capability))) {
                JS_FreeValue(ctx, promise);
                promise = JS_EXCEPTION;
            }
            JS_FreeValue(ctx, capability[0]);
            JS_FreeValue(ctx, capability[1]);
        }
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(realm, inner);
 done:
    JS_FreeValue(ctx, basename_val);
    JS_FreeValue(ctx, specifier);
    return promise;
}

static const JSCFunctionListEntry js_shadow_realm_proto_funcs[] = {
    JS_CFUNC_DEF("evaluate", 1, js_shadow_realm_evaluate ),
    JS_CFUNC_DEF("importValue", 2, js_shadow_realm_import_value ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "ShadowRealm", JS_PROP_CONFIGURABLE ),
};

static int JS_AddIntrinsicShadowRealm(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSValue obj;

    if (!JS_IsRegisteredClass(rt, JS_CLASS_SHADOW_REALM)) {
        if (init_class_range(rt, js_shadow_realm_class_def, JS_CLASS_SHADOW_REALM,
                             countof(js_shadow_realm_class_def)))
            return -1;
        rt->class_array[JS_CLASS_WRAPPED_FUNCTION].call = js_wrapped_function_call;
    }
    obj = JS_NewCConstructor(ctx, JS_CLASS_SHADOW_REALM, "ShadowRealm",
                             js_shadow_realm_constructor, 0, JS_CFUNC_constructor, 0,
                             JS_UNDEFINED,
                             NULL, 0,
                             js_shadow_realm_proto_funcs, countof(js_shadow_realm_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);
    return 0;
}

static void reset_weak_ref(JSRuntime *rt, JSWeakRefRecord **first_weak_ref)
{
    JSWeakRefRecord *wr, *wr_next;
    JSWeakRefData *wrd;
    JSMapRecord *mr;
    JSMapState *s;
    JSFinRecEntry *fre;

    /* first pass to remove the records from the WeakMap/WeakSet
       lists */
    for(wr = *first_weak_ref; wr != NULL; wr = wr->next_weak_ref) {
        switch(wr->kind) {
        case JS_WEAK_REF_KIND_MAP:
            mr = wr->u.map_record;
            s = mr->map;
            assert(s->is_weak);
            assert(!mr->empty); /* no iterator on WeakMap/WeakSet */
            map_unlink_record(s, mr);
            list_del(&mr->link);
            s->record_count--;
            break;
        case JS_WEAK_REF_KIND_WEAK_REF:
            wrd = wr->u.weak_ref_data;
            wrd->target = JS_UNDEFINED;
            break;
        case JS_WEAK_REF_KIND_FINALIZATION_REGISTRY_ENTRY:
            fre = wr->u.fin_rec_entry;
            list_del(&fre->link);
            break;
        default:
            abort();
        }
    }

    /* second pass to free the values to avoid modifying the weak
       reference list while traversing it. */
    for(wr = *first_weak_ref; wr != NULL; wr = wr_next) {
        wr_next = wr->next_weak_ref;
        switch(wr->kind) {
        case JS_WEAK_REF_KIND_MAP:
            mr = wr->u.map_record;
            JS_FreeValueRT(rt, mr->value);
            js_free_rt(rt, mr);
            break;
        case JS_WEAK_REF_KIND_WEAK_REF:
            wrd = wr->u.weak_ref_data;
            JS_SetOpaqueInternal(wrd->obj, &js_weakref_sentinel);
            js_free_rt(rt, wrd);
            break;
        case JS_WEAK_REF_KIND_FINALIZATION_REGISTRY_ENTRY: {
            fre = wr->u.fin_rec_entry;
            /**
             * During the GC sweep phase the held object might be
             * collected first (free_mark set). Also skip if the
             * callback or held value are part of a cycle being
             * collected (header.mark is set for objects on
             * tmp_obj_list during gc_free_cycles).
             */
            bool enqueue = !rt->in_free;
            if (enqueue && JS_IsObject(fre->held_val)) {
                JSObject *p = JS_VALUE_GET_OBJ(fre->held_val);
                if (p->free_mark || JS_GC_MARK(p))
                    enqueue = false;
            }
            if (enqueue && JS_IsObject(fre->cb)) {
                JSObject *p = JS_VALUE_GET_OBJ(fre->cb);
                if (p->free_mark || JS_GC_MARK(p))
                    enqueue = false;
            }
            if (enqueue) {
                JSValueConst args[2];
                args[0] = fre->cb;
                args[1] = fre->held_val;
                /* not in the async context of what happens to be running */
                js_enqueue_job(fre->ctx, js_finrec_job, 2, args, safe_const(JS_UNDEFINED));
            }
            js_finrec_free(rt, fre);
            break;
        }
        default:
            abort();
        }
        js_free_rt(rt, wr);
    }

    *first_weak_ref = NULL; /* fail safe */
}

static bool is_valid_weakref_target(JSValueConst val)
{
    switch (JS_VALUE_GET_TAG(val)) {
    case JS_TAG_OBJECT:
        break;
    case JS_TAG_SYMBOL: {
        // Per spec: prohibit symbols registered with Symbol.for()
        JSAtomStruct *p = JS_VALUE_GET_PTR(val);
        if (p->atom_type != JS_ATOM_TYPE_GLOBAL_SYMBOL)
            break;
        // fallthru
    }
    default:
        return false;
    }

    return true;
}

static void insert_weakref_record(JSValueConst target,
                                  struct JSWeakRefRecord *wr)
{
    JSWeakRefRecord **pwr = get_first_weak_ref(target);
    /* Add the weak reference */
    wr->next_weak_ref = *pwr;
    *pwr = wr;
}

/* CallSite */

static void js_callsite_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSCallSiteData *csd = JS_GetOpaque(val, JS_CLASS_CALL_SITE);
    if (csd) {
        JS_FreeValueRT(rt, csd->filename);
        JS_FreeValueRT(rt, csd->func);
        JS_FreeValueRT(rt, csd->func_name);
        js_free_rt(rt, csd);
    }
}

static void js_callsite_mark(JSRuntime *rt, JSValueConst val,
                             JS_MarkFunc *mark_func)
{
    JSCallSiteData *csd = JS_GetOpaque(val, JS_CLASS_CALL_SITE);
    if (csd) {
        JS_MarkValue(rt, csd->filename, mark_func);
        JS_MarkValue(rt, csd->func, mark_func);
        JS_MarkValue(rt, csd->func_name, mark_func);
    }
}

static JSValue js_new_callsite(JSContext *ctx, JSCallSiteData *csd) {
    JSValue obj = js_create_from_ctor(ctx, JS_UNDEFINED, JS_CLASS_CALL_SITE);
    if (JS_IsException(obj))
        return JS_EXCEPTION;

    JSCallSiteData *csd1 = js_malloc(ctx, sizeof(*csd));
    if (!csd1) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }

    // csd1 takes ownership
    memcpy(csd1, csd, sizeof(*csd));
    csd->filename = JS_UNDEFINED;
    csd->func = JS_UNDEFINED;
    csd->func_name = JS_UNDEFINED;

    JS_SetOpaqueInternal(obj, csd1);

    return obj;
}

static void js_new_callsite_data(JSContext *ctx, JSCallSiteData *csd, JSStackFrame *sf)
{
    const char *func_name_str;
    JSObject *p;

    csd->constructor = sf->is_constructor;
    p = JS_VALUE_GET_OBJ(sf->cur_func);
    // Do not hand out functions that script cannot obtain otherwise and
    // that are not meant to be called by it: the engine's own closures
    // (promise reactions, async generator continuations, ...) and the
    // body of a module, which is async bytecode in a plain function
    // object and only runs correctly through js_async_function_call().
    if (p->class_id == JS_CLASS_C_FUNCTION_DATA ||
        (p->class_id == JS_CLASS_BYTECODE_FUNCTION &&
         p->u.func.function_bytecode->func_kind != JS_FUNC_NORMAL)) {
        csd->func = JS_UNDEFINED;
    } else {
        csd->func = js_dup(sf->cur_func);
    }
    /* func_name_str is UTF-8 encoded if needed */
    func_name_str = get_func_name(ctx, sf->cur_func);
    if (!func_name_str || func_name_str[0] == '\0' ||
        (ctx->rt->own_error_stack && !strcmp(func_name_str, "<eval>")))
        csd->func_name = JS_NULL;
    else
        csd->func_name = JS_NewString(ctx, func_name_str);
    JS_FreeCString(ctx, func_name_str);
    if (JS_IsException(csd->func_name))
        csd->func_name = JS_NULL;

    if (js_class_has_bytecode(p->class_id)) {
        JSFunctionBytecode *b = p->u.func.function_bytecode;
        int line_num1, col_num1;
        line_num1 = find_line_num(ctx, b,
                                  sf->cur_pc - b->byte_code_buf - 1,
                                  &col_num1);
        csd->native = false;
        csd->line_num = line_num1;
        csd->col_num = col_num1;
        csd->filename = JS_AtomToString(ctx, b->filename);
        if (JS_IsException(csd->filename)) {
            csd->filename = JS_NULL;
            JS_FreeValue(ctx, JS_GetException(ctx)); // Clear exception.
        }
    } else {
        csd->native = true;
        csd->line_num = -1;
        csd->col_num = -1;
        csd->filename = JS_NULL;
    }
}

