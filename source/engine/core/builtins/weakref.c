/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
static void js_weakref_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSWeakRefData *wrd = JS_GetOpaque(val, JS_CLASS_WEAK_REF);
    if (!wrd || wrd == &js_weakref_sentinel)
        return;

    /* Delete weak ref */
    JSWeakRefRecord **pwr, *wr;

    pwr = get_first_weak_ref(wrd->target);
    for(;;) {
        wr = *pwr;
        assert(wr != NULL);
        if (wr->kind == JS_WEAK_REF_KIND_WEAK_REF && wr->u.weak_ref_data == wrd)
            break;
        pwr = &wr->next_weak_ref;
    }
    *pwr = wr->next_weak_ref;
    js_free_rt(rt, wrd);
    js_free_rt(rt, wr);
}

static JSValue js_weakref_constructor(JSContext *ctx, JSValueConst new_target,
                                      int argc, JSValueConst *argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "calling WeakRef constructor without new is invalid");
    JSValueConst arg = argv[0];
    if (!is_valid_weakref_target(arg))
        return JS_ThrowTypeError(ctx, "First argument to WeakRef should be an object or a non-registered symbol");
    return js_weakref_new(ctx, new_target, arg);
}

static JSValue js_weakref_new(JSContext *ctx, JSValueConst new_target,
                              JSValueConst arg)
{
    // TODO(saghul): short-circuit if the refcount is 1?
    JSValue obj = js_create_from_ctor(ctx, new_target, JS_CLASS_WEAK_REF);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    JSWeakRefData *wrd = js_malloc(ctx, sizeof(*wrd));
    if (!wrd) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JSWeakRefRecord *wr = js_malloc(ctx, sizeof(*wr));
    if (!wr) {
        JS_FreeValue(ctx, obj);
        js_free(ctx, wrd);
        return JS_EXCEPTION;
    }
    wrd->target = arg;
    wrd->obj = obj;
    wr->kind = JS_WEAK_REF_KIND_WEAK_REF;
    wr->u.weak_ref_data = wrd;
    insert_weakref_record(arg, wr);

    JS_SetOpaqueInternal(obj, wrd);
    return obj;
}

static JSValue js_weakref_get(JSValueConst wref)
{
    JSWeakRefData *wrd = JS_GetOpaque(wref, JS_CLASS_WEAK_REF);
    if (!wrd || wrd == &js_weakref_sentinel)
        return JS_UNDEFINED;
    return js_dup(wrd->target);
}

static JSValue js_weakref_deref(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    if (!JS_GetOpaque2(ctx, this_val, JS_CLASS_WEAK_REF))
        return JS_EXCEPTION;
    return js_weakref_get(this_val);
}

static const JSCFunctionListEntry js_weakref_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_deref], 0, js_weakref_deref ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "WeakRef", JS_PROP_CONFIGURABLE ),
};

static const JSClassShortDef js_weakref_class_def[] = {
    { JS_ATOM_WeakRef, js_weakref_finalizer, NULL }, /* JS_CLASS_WEAK_REF */
};

typedef struct JSFinRecEntry {
    struct list_head link;
    JSValueConst target;
    JSValue held_val;
    JSValue token;
    JSValue cb;
    JSContext *ctx;
} JSFinRecEntry;

typedef struct JSFinalizationRegistryData {
    struct list_head entries;
    JSContext *ctx;
    JSValue cb;
} JSFinalizationRegistryData;

static void delete_finrec_weakref(JSRuntime *rt, JSFinRecEntry *fre)
{
    JSWeakRefRecord **pwr, *wr;

    pwr = get_first_weak_ref(fre->target);
    for(;;) {
        wr = *pwr;
        assert(wr != NULL);
        if (wr->kind == JS_WEAK_REF_KIND_FINALIZATION_REGISTRY_ENTRY && wr->u.fin_rec_entry == fre)
            break;
        pwr = &wr->next_weak_ref;
    }
    *pwr = wr->next_weak_ref;
    js_free_rt(rt, wr);
}

static void js_finrec_free(JSRuntime *rt, JSFinRecEntry *fre)
{
    JS_FreeValueRT(rt, fre->held_val);
    JS_FreeValueRT(rt, fre->token);
    JS_FreeValueRT(rt, fre->cb);
    js_free_context(fre->ctx);
    js_free_rt(rt, fre);
}

static void js_finrec_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSFinalizationRegistryData *frd = JS_GetOpaque(val, JS_CLASS_FINALIZATION_REGISTRY);
    if (frd) {
        struct list_head *el, *el1;
        /* first pass to remove the weak ref entries and avoid having them modified
           by freeing a token / held value. */
        list_for_each_safe(el, el1, &frd->entries) {
            JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
            delete_finrec_weakref(rt, fre);
        }
        /* second pass to actually free all objects. */
        list_for_each_safe(el, el1, &frd->entries) {
            JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
            list_del(&fre->link);
            js_finrec_free(rt, fre);
        }
        JS_FreeValueRT(rt, frd->cb);
        js_free_rt(rt, frd);
    }
}

static void js_finrec_mark(JSRuntime *rt, JSValueConst val,
                           JS_MarkFunc *mark_func)
{
    JSFinalizationRegistryData *frd = JS_GetOpaque(val, JS_CLASS_FINALIZATION_REGISTRY);
    if (frd) {
        JS_MarkValue(rt, frd->cb, mark_func);
        struct list_head *el;
        list_for_each(el, &frd->entries) {
            JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
            JS_MarkValue(rt, fre->held_val, mark_func);
            JS_MarkValue(rt, fre->token, mark_func);
            JS_MarkValue(rt, fre->cb, mark_func);
            mark_func(rt, &fre->ctx->header);
        }
    }
}

static JSValue js_finrec_constructor(JSContext *ctx, JSValueConst new_target,
                                     int argc, JSValueConst *argv)
{
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "calling FinalizationRegistry constructor without new is invalid");
    JSValueConst cb = argv[0];
    if (check_callback(ctx, cb, "First argument to FinalizationRegistry should be a function"))
        return JS_EXCEPTION;
    JSValue obj = js_create_from_ctor(ctx, new_target, JS_CLASS_FINALIZATION_REGISTRY);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    JSFinalizationRegistryData *frd = js_malloc(ctx, sizeof(*frd));
    if (!frd) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    init_list_head(&frd->entries);
    frd->ctx = ctx;
    frd->cb = js_dup(cb);
    JS_SetOpaqueInternal(obj, frd);
    return obj;
}

static JSValue js_finrec_register(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    JSFinalizationRegistryData *frd = JS_GetOpaque2(ctx, this_val, JS_CLASS_FINALIZATION_REGISTRY);
    if (!frd)
        return JS_EXCEPTION;

    JSValueConst target = argv[0];
    JSValueConst held_val = argv[1];
    // The function length needs to return 2, so the 3rd argument won't be initialized.
    JSValueConst token = argc > 2 ? argv[2] : JS_UNDEFINED;

    if (!is_valid_weakref_target(target))
        return JS_ThrowTypeError(ctx, "invalid target");
    if (js_same_value(ctx, target, this_val))
        return JS_UNDEFINED;
    if (!JS_IsUndefined(held_val) && js_same_value(ctx, target, held_val))
        return JS_ThrowTypeError(ctx, "held value cannot be the target");
    if (!JS_IsUndefined(token) && !is_valid_weakref_target(token))
        return JS_ThrowTypeError(ctx, "invalid unregister token");

    JSFinRecEntry *fre = js_malloc(ctx, sizeof(*fre));
    if (!fre)
        return JS_EXCEPTION;
    JSWeakRefRecord *wr = js_malloc(ctx, sizeof(*wr));
    if (!wr) {
        js_free(ctx, fre);
        return JS_EXCEPTION;
    }
    fre->cb = js_dup(frd->cb);
    fre->ctx = js_dup_context(frd->ctx);
    fre->target = target;
    fre->held_val = js_dup(held_val);
    fre->token = js_dup(token);
    list_add_tail(&fre->link, &frd->entries);
    wr->kind = JS_WEAK_REF_KIND_FINALIZATION_REGISTRY_ENTRY;
    wr->u.fin_rec_entry = fre;
    insert_weakref_record(target, wr);

    return JS_UNDEFINED;
}

static JSValue js_finrec_unregister(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSFinalizationRegistryData *frd = JS_GetOpaque2(ctx, this_val, JS_CLASS_FINALIZATION_REGISTRY);
    if (!frd)
        return JS_EXCEPTION;

    JSValueConst token = argv[0];
    if (!is_valid_weakref_target(token))
        return JS_ThrowTypeError(ctx, "invalid unregister token");

    struct list_head *el, *el1;
    struct list_head removed;
    bool found;

    // First pass: unlink the matching entries and drop their weak
    // references. Freeing a held value can free the target of another
    // entry of this registry, which would otherwise unlink and free that
    // entry while we iterate.
    init_list_head(&removed);
    list_for_each_safe(el, el1, &frd->entries) {
        JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
        if (js_same_value(ctx, fre->token, token)) {
            list_del(&fre->link);
            delete_finrec_weakref(ctx->rt, fre);
            list_add_tail(&fre->link, &removed);
        }
    }
    found = !list_empty(&removed);
    // Second pass: free them. Nothing else can reach 'removed'.
    list_for_each_safe(el, el1, &removed) {
        JSFinRecEntry *fre = list_entry(el, JSFinRecEntry, link);
        list_del(&fre->link);
        js_finrec_free(ctx->rt, fre);
    }

    return js_bool(found);
}

static const JSCFunctionListEntry js_finrec_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_register], 2, js_finrec_register ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_unregister], 1, js_finrec_unregister ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "FinalizationRegistry", JS_PROP_CONFIGURABLE ),
};

static const JSClassShortDef js_finrec_class_def[] = {
    { JS_ATOM_FinalizationRegistry, js_finrec_finalizer, js_finrec_mark }, /* JS_CLASS_FINALIZATION_REGISTRY */
};

static JSValue js_finrec_job(JSContext *ctx, int argc, JSValueConst *argv)
{
    return JS_Call(ctx, argv[0], JS_UNDEFINED, 1, &argv[1]);
}

int JS_AddIntrinsicWeakRef(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSValue obj;

    /* WeakRef */
    if (!JS_IsRegisteredClass(rt, JS_CLASS_WEAK_REF)) {
        if (init_class_range(rt, js_weakref_class_def, JS_CLASS_WEAK_REF,
                             countof(js_weakref_class_def)))
            return -1;
    }
    obj = JS_NewCConstructor(ctx, JS_CLASS_WEAK_REF, "WeakRef",
                             js_weakref_constructor, 1, JS_CFUNC_constructor_or_func, 0,
                             JS_UNDEFINED,
                             NULL, 0,
                             js_weakref_proto_funcs, countof(js_weakref_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);

    /* FinalizationRegistry */
    if (!JS_IsRegisteredClass(rt, JS_CLASS_FINALIZATION_REGISTRY)) {
        if (init_class_range(rt, js_finrec_class_def, JS_CLASS_FINALIZATION_REGISTRY,
                             countof(js_finrec_class_def)))
            return -1;
    }
    obj = JS_NewCConstructor(ctx, JS_CLASS_FINALIZATION_REGISTRY, "FinalizationRegistry",
                             js_finrec_constructor, 1, JS_CFUNC_constructor_or_func, 0,
                             JS_UNDEFINED,
                             NULL, 0,
                             js_finrec_proto_funcs, countof(js_finrec_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);
    return 0;
}

/* ShadowRealm */

void JS_SetShadowRealmFunc(JSRuntime *rt, JSShadowRealmFunc *func, void *opaque)
{
    rt->shadow_realm_func = func;
    rt->shadow_realm_opaque = opaque;
}

static void js_shadow_realm_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSContext *realm = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (realm)
        JS_FreeContext(realm);
}

static void js_shadow_realm_mark(JSRuntime *rt, JSValueConst val,
                                 JS_MarkFunc *mark_func)
{
    JSContext *realm = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (realm)
        mark_func(rt, &realm->header);
}

static void js_wrapped_function_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSWrappedFunction *s = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (s) {
        JS_FreeValueRT(rt, s->target);
        js_free_context(s->realm);
        js_free_rt(rt, s);
    }
}

static void js_wrapped_function_mark(JSRuntime *rt, JSValueConst val,
                                     JS_MarkFunc *mark_func)
{
    JSWrappedFunction *s = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (s) {
        JS_MarkValue(rt, s->target, mark_func);
        mark_func(rt, &s->realm->header);
    }
}

static const JSClassShortDef js_shadow_realm_class_def[] = {
    { JS_ATOM_Object, js_shadow_realm_finalizer, js_shadow_realm_mark }, /* JS_CLASS_SHADOW_REALM */
    { JS_ATOM_Function, js_wrapped_function_finalizer, js_wrapped_function_mark }, /* JS_CLASS_WRAPPED_FUNCTION */
};

/* No object may cross the boundary: the pending exception, of whatever realm,
   becomes a new error of 'ctx' with the same message, when it can be read
   without running code */
static JSValue js_shadow_realm_rethrow(JSContext *ctx, JSErrorEnum type)
{
    JSValue err, ret;
    JSPropertyDescriptor desc;
    JSObject *p;
    const char *str = NULL;

    err = JS_GetException(ctx);
    if (JS_IsUncatchableError(err))
        return JS_Throw(ctx, err);
    if (JS_IsObject(err)) {
        p = JS_VALUE_GET_OBJ(err);
        if (p->class_id == JS_CLASS_ERROR &&
            JS_GetOwnPropertyInternal(ctx, &desc, p, JS_ATOM_message) > 0) {
            if (JS_IsString(desc.value))
                str = JS_ToCString(ctx, desc.value);
            js_free_desc(ctx, &desc);
        }
    } else if (JS_IsString(err)) {
        str = JS_ToCString(ctx, err);
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    if (type == JS_SYNTAX_ERROR)
        ret = JS_ThrowSyntaxError(ctx, "%s", str ? str : "invalid source text");
    else
        ret = JS_ThrowTypeError(ctx, "%s", str ? str : "exception in another realm");
    JS_FreeCString(ctx, str);
    JS_FreeValue(ctx, err);
    return ret;
}

/* spec: WrappedFunctionCreate, with CopyNameAndLength */
static JSValue js_wrapped_function_create(JSContext *ctx, JSValueConst target)
{
    JSWrappedFunction *s;
    JSValue obj, val;
    double d = 0;
    int ret;

    obj = JS_NewObjectProtoClass(ctx, ctx->function_proto, JS_CLASS_WRAPPED_FUNCTION);
    if (JS_IsException(obj))
        return obj;
    JS_VALUE_GET_OBJ(obj)->u.opaque = NULL;
    s = js_malloc(ctx, sizeof(*s));
    if (!s)
        goto exception;
    s->target = js_dup(target);
    s->realm = js_dup_context(ctx);
    JS_VALUE_GET_OBJ(obj)->u.opaque = s;

    ret = JS_GetOwnProperty(ctx, NULL, target, JS_ATOM_length);
    if (ret < 0)
        goto fail;
    if (ret) {
        val = JS_GetProperty(ctx, target, JS_ATOM_length);
        if (JS_IsException(val))
            goto fail;
        if (JS_IsNumber(val)) {
            JS_ToFloat64(ctx, &d, val);
            d = isnan(d) ? 0 : trunc(d);
            if (d <= 0)
                d = 0; /* also converts -0 */
        }
        JS_FreeValue(ctx, val);
    }
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_length, js_number(d),
                               JS_PROP_CONFIGURABLE) < 0)
        goto exception;
    val = JS_GetProperty(ctx, target, JS_ATOM_name);
    if (JS_IsException(val))
        goto fail;
    if (!JS_IsString(val)) {
        JS_FreeValue(ctx, val);
        val = JS_AtomToString(ctx, JS_ATOM_empty_string);
    }
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_name, val, JS_PROP_CONFIGURABLE) < 0)
        goto exception;
    return obj;
 fail:
    JS_FreeValue(ctx, obj);
    return js_shadow_realm_rethrow(ctx, JS_TYPE_ERROR);
 exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

