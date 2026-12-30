/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
#ifdef QJS_ENABLE_NAPI

// every addon has an env of its own
struct napi_env__ {
    struct list_head link;          // JSRuntime.napi_envs
    // like in node, the env keeps its context alive so that finalizers
    // have a context to work with; NULL after the embedder has freed it
    JSContext *ctx;
    struct list_head retained;      // napi_ref and napi_deferred
    struct list_head externals;     // NapiExternal with a live object
    struct list_head finalizers;    // NapiExternal waiting for its callback
    int ref_count;                  // one, plus env functions and externals
    bool job_pending;               // see js_napi_finalize_job()
    napi_extended_error_info last_err;
    void *data;                     // see napi_set_instance_data()
    napi_finalize finalize_cb;
    void *finalize_hint;
};

struct napi_value__ {
    JSValue v;
};

typedef struct NapiHandles {
    struct NapiHandles *prev;
    struct napi_value__ vals[32];
    uint8_t used;
} NapiHandles;

typedef struct NapiHandleScope {
    struct list_head link; // JSContext.napi_scopes
    NapiHandles *head, last;
    bool escaped;
} NapiHandleScope;

typedef struct NapiRetained {
    struct list_head link;  // napi_env.retained
    JSRuntime *rt;
    uint32_t count;         // napi_ref: v[0] is strong if > 0, else a WeakRef
    JSValue v[2];           // napi_deferred: the resolve and reject functions
} NapiRetained;

typedef struct NapiFunction {
    napi_env env;
    napi_callback cb;
    void *data;
} NapiFunction;

typedef struct NapiExternal {
    struct list_head link;  // napi_env.externals or napi_env.finalizers
    napi_env env;
    void *data;
    napi_finalize cb;
    void *hint;
} NapiExternal;

struct napi_callback_info__ {
    size_t argc;
    JSValueConst *argv;
    struct napi_value__ this_val;
    struct napi_value__ new_target;
    struct napi_value__ undefined;  // for arguments that were not passed
    void *data;
};

static napi_status js_napi_err(napi_env env, napi_status err)
{
    // like node, a NULL |env| is just another invalid argument
    if (env)
        env->last_err.error_code = err;
    return err;
}

static napi_status js_napi_ret(napi_env env, int ret)
{
    return js_napi_err(env, ret < 0 ? napi_pending_exception : napi_ok);
}

static napi_status js_napi_ret_bool(napi_env env, int ret, bool *result)
{
    if (ret >= 0 && result)
        *result = ret;
    return js_napi_ret(env, ret);
}

static napi_status js_root_in_scope(napi_env env, NapiHandleScope *s,
                                    napi_value *slot, JSValue v)
{
    JSContext *ctx = env->ctx;
    NapiHandles *h = s->head;

    if (JS_IsException(v))
        return js_napi_err(env, napi_pending_exception);
    if (h->used == countof(h->vals)) {
        h = js_malloc(ctx, sizeof(*h));
        if (!h) {
            JS_FreeValue(ctx, v);
            return js_napi_err(env, napi_pending_exception);
        }
        h->used = 0;
        h->prev = s->head;
        s->head = h;
    }
    *slot = &h->vals[h->used++];
    (*slot)->v = v;
    return js_napi_err(env, napi_ok);
}

static napi_status js_root(napi_env env, napi_value *slot, JSValue v)
{
    JSContext *ctx = env->ctx;
    if (list_empty(&ctx->napi_scopes)) {
        JS_FreeValue(ctx, v);
        JS_ThrowInternalError(ctx, "no handle scope");
        return js_napi_err(env, napi_pending_exception);
    }
    NapiHandleScope *s;
    s = list_entry(ctx->napi_scopes.next, NapiHandleScope, link);
    return js_root_in_scope(env, s, slot, v);
}

static void js_napi_open_handle_scope(JSContext *ctx, NapiHandleScope *scope)
{
    scope->last.prev = NULL;
    scope->last.used = 0;
    scope->head = &scope->last;
    scope->escaped = false;
    list_add(&scope->link, &ctx->napi_scopes);
}

static void js_napi_close_handle_scope(JSContext *ctx, NapiHandleScope *scope)
{
    NapiHandles *h, *prev;
    int i;

    list_del(&scope->link);
    for (h = scope->head; h; h = prev) {
        prev = h->prev;
        for (i = 0; i < h->used; i++)
            JS_FreeValue(ctx, h->vals[i].v);
        if (prev)
            js_free(ctx, h);
    }
}

static NapiRetained *js_napi_retain(napi_env env)
{
    JSContext *ctx = env->ctx;
    NapiRetained *r = js_malloc(ctx, sizeof(*r));
    if (!r)
        return NULL;
    r->rt = ctx->rt;
    r->count = 0;
    r->v[0] = JS_UNDEFINED;
    r->v[1] = JS_UNDEFINED;
    list_add_tail(&r->link, &env->retained);
    return r;
}

static void js_napi_clear_retained(NapiRetained *r)
{
    list_del(&r->link);
    init_list_head(&r->link);
    JS_FreeValueRT(r->rt, r->v[0]);
    JS_FreeValueRT(r->rt, r->v[1]);
    r->v[0] = JS_UNDEFINED;
    r->v[1] = JS_UNDEFINED;
}

static void js_napi_release(NapiRetained *r)
{
    js_napi_clear_retained(r);
    js_free_rt(r->rt, r);
}

static napi_env js_napi_new_env(JSContext *ctx)
{
    napi_env env = js_mallocz(ctx, sizeof(*env));
    if (!env)
        return NULL;
    env->ctx = js_dup_context(ctx);
    env->ref_count = 1;
    init_list_head(&env->retained);
    init_list_head(&env->externals);
    init_list_head(&env->finalizers);
    list_add_tail(&env->link, &ctx->rt->napi_envs);
    return env;
}

static void js_napi_unref_env(JSRuntime *rt, napi_env env)
{
    if (--env->ref_count == 0)
        js_free_rt(rt, env);
}

static void js_napi_call_finalizer(napi_env env, napi_finalize cb,
                                   void *data, void *hint)
{
    JSContext *ctx = env->ctx;
    NapiHandleScope scope;

    js_napi_open_handle_scope(ctx, &scope);
    js_napi_err(env, napi_ok);
    cb(env, data, hint);
    js_napi_close_handle_scope(ctx, &scope);
}

static void js_napi_run_finalizers(napi_env env)
{
    JSContext *ctx = env->ctx;
    NapiExternal *e;

    // stop when a finalizer throws so the caller can report it
    while (!list_empty(&env->finalizers) && !JS_HasException(ctx)) {
        e = list_entry(env->finalizers.next, NapiExternal, link);
        list_del(&e->link);
        js_napi_call_finalizer(env, e->cb, e->data, e->hint);
        js_napi_unref_env(ctx->rt, env);
        js_free(ctx, e);
    }
}

static JSValue js_napi_finalize_job(JSContext *ctx, int argc,
                                    JSValueConst *argv);

static void js_napi_schedule_finalizers(napi_env env)
{
    if (env->job_pending || list_empty(&env->finalizers))
        return;
    if (!JS_EnqueueJob(env->ctx, js_napi_finalize_job, 0, NULL))
        env->job_pending = true;
}

static JSValue js_napi_finalize_job(JSContext *ctx, int argc,
                                    JSValueConst *argv)
{
    struct list_head *el;
    napi_env env;

    list_for_each(el, &ctx->rt->napi_envs) {
        env = list_entry(el, struct napi_env__, link);
        if (env->ctx != ctx || !env->job_pending)
            continue;
        env->job_pending = false;
        js_napi_run_finalizers(env);
        if (JS_HasException(ctx)) {
            js_napi_schedule_finalizers(env);
            return JS_EXCEPTION;
        }
    }
    return JS_UNDEFINED;
}

static void js_napi_defer_finalizer(JSRuntime *rt, NapiExternal *e)
{
    napi_env env = e->env;

    list_del(&e->link);
    if (e->cb && env->ctx) {
        // addon code must not run inside the garbage collector
        list_add_tail(&e->link, &env->finalizers);
        js_napi_schedule_finalizers(env);
        return;
    }
    // only external ArrayBuffers outlive their env; per Node-API their
    // finalizers must not call back into the engine
    if (e->cb)
        e->cb(env, e->data, e->hint);
    js_napi_unref_env(rt, env);
    js_free_rt(rt, e);
}

static int js_napi_finalize_env(napi_env env)
{
    JSContext *ctx = env->ctx;
    napi_finalize cb;
    NapiExternal *e;
    int n;

    n = 0;
    while (!list_empty(&env->externals)) {
        e = list_entry(env->externals.next, NapiExternal, link);
        // the object is still alive, an empty link means "finalized"
        list_del(&e->link);
        init_list_head(&e->link);
        cb = e->cb;
        e->cb = NULL;
        if (!cb)
            continue;
        js_napi_call_finalizer(env, cb, e->data, e->hint);
        JS_FreeValue(ctx, JS_GetException(ctx));
        n++;
    }
    while (!list_empty(&env->finalizers)) {
        js_napi_run_finalizers(env);
        JS_FreeValue(ctx, JS_GetException(ctx));
        n++;
    }
    return n;
}

static void js_napi_free_envs(JSRuntime *rt, JSContext *ctx)
{
    struct list_head *el, *el1, *el2, *el3;
    napi_finalize cb;
    JSJobEntry *job;
    napi_env env;
    int n;

    // finalizers can create more work, also for other envs
    do {
        n = 0;
        list_for_each(el, &rt->napi_envs) {
            env = list_entry(el, struct napi_env__, link);
            if (ctx && ctx != env->ctx)
                continue;
            n += js_napi_finalize_env(env);
        }
        if (n > 0)
            continue;
        // like in node, instance data goes last
        list_for_each(el, &rt->napi_envs) {
            env = list_entry(el, struct napi_env__, link);
            if (ctx && ctx != env->ctx)
                continue;
            cb = env->finalize_cb;
            env->finalize_cb = NULL;
            if (!cb)
                continue;
            js_napi_call_finalizer(env, cb, env->data, env->finalize_hint);
            JS_FreeValue(env->ctx, JS_GetException(env->ctx));
            n++;
        }
    } while (n > 0);
    // jobs don't keep their context alive
    list_for_each_safe(el, el1, &rt->job_list) {
        job = list_entry(el, JSJobEntry, link);
        if (job->job_func != js_napi_finalize_job)
            continue;
        if (ctx && ctx != job->ctx)
            continue;
        list_del(&job->link);
        js_free_rt(rt, job);
    }
    list_for_each_safe(el, el1, &rt->napi_envs) {
        env = list_entry(el, struct napi_env__, link);
        if (ctx && ctx != env->ctx)
            continue;
        // the addon may never delete them, don't leak the values
        list_for_each_safe(el2, el3, &env->retained)
            js_napi_clear_retained(list_entry(el2, NapiRetained, link));
        list_del(&env->link);
        js_free_context(env->ctx);
        env->ctx = NULL;
        js_napi_unref_env(rt, env);
    }
}

static void js_napi_free_context(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;

    // an embedder can free a context from a class finalizer but addon
    // finalizers must not run inside the garbage collector. The envs
    // then stay around until js_napi_free_runtime()
    if (rt->gc_phase == JS_GC_PHASE_NONE)
        js_napi_free_envs(rt, ctx);
}

static void js_napi_free_runtime(JSRuntime *rt)
{
    js_napi_free_envs(rt, /*ctx*/NULL);
    JS_FreeAtomRT(rt, rt->napi_wrap_atom);
    JS_FreeAtomRT(rt, rt->napi_tag_atom);
}

static void js_napi_function_finalizer(JSRuntime *rt, JSValueConst val)
{
    NapiFunction *f = JS_GetOpaque(val, rt->napi_function_class_id);
    js_napi_unref_env(rt, f->env);
    js_free_rt(rt, f);
}

static JSValue js_napi_function_call(JSContext *ctx, JSValueConst func_obj,
                                     JSValueConst this_val, int argc,
                                     JSValueConst *argv, int flags)
{
    JSRuntime *rt = ctx->rt;
    NapiFunction *f = JS_GetOpaque(func_obj, rt->napi_function_class_id);
    struct napi_callback_info__ ci;
    napi_env env = f->env;
    JSValue obj, rval;
    NapiHandleScope scope;
    napi_value res;

    if (!env->ctx)
        return JS_ThrowTypeError(ctx, "addon context was freed");
    // handles live in the addon's context, *not* the caller's
    ctx = env->ctx;
    obj = JS_UNDEFINED;
    ci.undefined.v = JS_UNDEFINED;
    ci.new_target.v = JS_UNDEFINED;
    // QuickJS passes new.target as |this| when calling a constructor
    if (flags & JS_CALL_FLAG_CONSTRUCTOR) {
        ci.new_target.v = unsafe_unconst(this_val);
        obj = js_create_from_ctor(ctx, this_val, JS_CLASS_OBJECT);
        if (JS_IsException(obj))
            return obj;
        this_val = obj;
    }
    ci.argc = argc;
    ci.argv = argv;
    ci.this_val.v = unsafe_unconst(this_val);
    ci.data = f->data;
    js_napi_open_handle_scope(ctx, &scope);
    js_napi_err(env, napi_ok);
    res = f->cb(env, &ci);
    if (JS_HasException(ctx)) {
        rval = JS_EXCEPTION;
    } else if (res && (JS_IsUndefined(ci.new_target.v) ||
                       JS_IsObject(res->v))) {
        rval = js_dup(res->v);
    } else {
        rval = js_dup(obj);
    }
    js_napi_close_handle_scope(ctx, &scope);
    JS_FreeValue(ctx, obj);
    return rval;
}

static void js_napi_external_finalizer(JSRuntime *rt, JSValueConst val)
{
    js_napi_defer_finalizer(rt, JS_GetOpaque(val, rt->napi_external_class_id));
}

static int js_napi_init_classes(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSClassID func_id, ext_id;

    if (rt->napi_function_class_id)
        return 0;
    func_id = 0;
    ext_id = 0;
    JS_NewClassID(rt, &func_id);
    JS_NewClassID(rt, &ext_id);
    if (JS_NewClass(rt, func_id, &(JSClassDef){
            .class_name = "Function",
            .finalizer = js_napi_function_finalizer,
            .call = js_napi_function_call,
        }))
        goto fail;
    if (JS_NewClass(rt, ext_id, &(JSClassDef){
            .class_name = "Object",
            .finalizer = js_napi_external_finalizer,
        }))
        goto fail;
    rt->napi_function_class_id = func_id;
    rt->napi_external_class_id = ext_id;
    return 0;
fail:
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

static JSValue js_napi_new_function(napi_env env, JSAtom name,
                                    napi_callback cb, void *data,
                                    bool constructor)
{
    JSContext *ctx = env->ctx;
    NapiFunction *f;
    JSValue obj, proto;

    if (js_napi_init_classes(ctx))
        return JS_EXCEPTION;
    f = js_malloc(ctx, sizeof(*f));
    if (!f)
        return JS_EXCEPTION;
    obj = JS_NewObjectProtoClass(ctx, ctx->function_proto,
                                 ctx->rt->napi_function_class_id);
    if (JS_IsException(obj)) {
        js_free(ctx, f);
        return obj;
    }
    f->env = env;
    f->cb = cb;
    f->data = data;
    env->ref_count++;
    JS_SetOpaque(obj, f);
    js_function_set_properties(ctx, obj, name, 0);
    // like in node, where napi functions are constructors
    if (constructor) {
        proto = JS_NewObject(ctx);
        if (JS_IsException(proto))
            goto fail;
        if (JS_SetConstructor2(ctx, obj, proto, JS_PROP_WRITABLE,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
            JS_FreeValue(ctx, proto);
            goto fail;
        }
        JS_FreeValue(ctx, proto);
        JS_SetConstructorBit(ctx, obj, true);
    }
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static NapiExternal *js_napi_alloc_external(napi_env env, void *data,
                                            napi_finalize cb, void *hint)
{
    NapiExternal *e = js_malloc(env->ctx, sizeof(*e));
    if (!e)
        return NULL;
    init_list_head(&e->link);
    e->env = env;
    e->data = data;
    e->cb = cb;
    e->hint = hint;
    return e;
}

static JSValue js_napi_new_external(napi_env env, void *data,
                                    napi_finalize cb, void *hint)
{
    JSContext *ctx = env->ctx;
    NapiExternal *e;
    JSValue obj;

    if (js_napi_init_classes(ctx))
        return JS_EXCEPTION;
    e = js_napi_alloc_external(env, data, cb, hint);
    if (!e)
        return JS_EXCEPTION;
    obj = JS_NewObjectProtoClass(ctx, ctx->class_proto[JS_CLASS_OBJECT],
                                 ctx->rt->napi_external_class_id);
    if (JS_IsException(obj)) {
        js_free(ctx, e);
        return obj;
    }
    env->ref_count++;
    list_add_tail(&e->link, &env->externals);
    JS_SetOpaque(obj, e);
    return obj;
}

static NapiExternal *js_napi_get_external(JSRuntime *rt, JSValueConst val)
{
    NapiExternal *e = JS_GetOpaque(val, rt->napi_external_class_id);
    // see js_napi_finalize_env(), |e->data| is gone
    if (e && list_empty(&e->link))
        return NULL;
    return e;
}

static JSAtom js_napi_new_private_atom(JSContext *ctx)
{
    JSValue sym;
    JSAtom atom;

    sym = JS_NewSymbolFromAtom(ctx, JS_ATOM_empty_string, JS_ATOM_TYPE_PRIVATE);
    if (JS_IsException(sym))
        return JS_ATOM_NULL;
    atom = JS_ValueToAtom(ctx, sym);
    JS_FreeValue(ctx, sym);
    return atom;
}

static JSAtom js_napi_private_atom(JSContext *ctx, JSAtom *patom)
{
    if (*patom == JS_ATOM_NULL)
        *patom = js_napi_new_private_atom(ctx);
    return *patom;
}

static JSValue *js_napi_get_private(JSValueConst obj, JSAtom atom)
{
    JSProperty *pr;

    if (!JS_IsObject(obj) || atom == JS_ATOM_NULL)
        return NULL;
    if (!find_own_property(&pr, JS_VALUE_GET_OBJ(obj), atom))
        return NULL;
    return &pr->u.value;
}

static int js_napi_set_private(JSContext *ctx, JSValueConst obj, JSAtom atom,
                               JSValue val)
{
    JSProperty *pr;

    // *not* JS_DefineProperty(): proxy traps must not see |atom| and |val|,
    // and non-extensible objects can be wrapped and tagged too
    pr = add_property(ctx, JS_VALUE_GET_OBJ(obj), atom,
                      JS_PROP_CONFIGURABLE); // napi_remove_wrap() deletes it
    if (!pr) {
        JS_FreeValue(ctx, val);
        return -1;
    }
    pr->u.value = val;
    return 0;
}

static NapiExternal *js_napi_get_wrap(JSRuntime *rt, JSValueConst obj)
{
    JSValue *pval = js_napi_get_private(obj, rt->napi_wrap_atom);
    if (!pval)
        return NULL;
    return js_napi_get_external(rt, *pval);
}

static napi_status js_napi_attach(napi_env env, napi_value obj, JSAtom atom,
                                  void *data, napi_finalize cb, void *hint,
                                  napi_ref *result)
{
    JSContext *ctx = env->ctx;
    napi_status status;
    NapiExternal *e;
    napi_ref ref;
    JSValue ext;

    ref = NULL;
    if (result) {
        status = napi_create_reference(env, obj, 0, &ref);
        if (status != napi_ok)
            return status;
    }
    // the finalizer is queued when |obj| is garbage collected; |cb| is
    // set last because it must not run when attaching fails
    ext = js_napi_new_external(env, data, /*cb*/NULL, hint);
    if (JS_IsException(ext))
        goto exception;
    e = JS_GetOpaque(ext, ctx->rt->napi_external_class_id);
    if (js_napi_set_private(ctx, obj->v, atom, ext))
        goto exception;
    e->cb = cb;
    if (result)
        *result = ref;
    return js_napi_err(env, napi_ok);
exception:
    if (ref)
        js_napi_release(ref);
    return js_napi_err(env, napi_pending_exception);
}

static JSAtom js_napi_name_atom(JSContext *ctx, const char *s, size_t len)
{
    if (!s)
        return JS_DupAtom(ctx, JS_ATOM_empty_string);
    if (len == NAPI_AUTO_LENGTH)
        len = strlen(s);
    return JS_NewAtomLen(ctx, s, len);
}

NAPI_EXTERN
napi_status napi_get_last_error_info(napi_env env,
                                     const napi_extended_error_info **result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    // the same messages as node, some tests match on them
    static const char *const errors[] = {
        [napi_ok]                       = NULL,
        [napi_invalid_arg]              = "Invalid argument",
        [napi_object_expected]          = "An object was expected",
        [napi_string_expected]          = "A string was expected",
        [napi_name_expected]            = "A string or symbol was expected",
        [napi_function_expected]        = "A function was expected",
        [napi_number_expected]          = "A number was expected",
        [napi_boolean_expected]         = "A boolean was expected",
        [napi_array_expected]           = "An array was expected",
        [napi_generic_failure]          = "Unknown failure",
        [napi_pending_exception]        = "An exception is pending",
        [napi_cancelled]                = "The async work item was cancelled",
        [napi_escape_called_twice]      =
            "napi_escape_handle already called on scope",
        [napi_handle_scope_mismatch]    = "Invalid handle scope usage",
        [napi_callback_scope_mismatch]  = "Invalid callback scope usage",
        [napi_queue_full]               = "Thread-safe function queue is full",
        [napi_closing]                  =
            "Thread-safe function handle is closing",
        [napi_bigint_expected]          = "A bigint was expected",
        [napi_date_expected]            = "A date was expected",
        [napi_arraybuffer_expected]     = "An arraybuffer was expected",
        [napi_detachable_arraybuffer_expected] =
            "A detachable arraybuffer was expected",
        [napi_would_deadlock]           = "Main thread would deadlock",
        [napi_no_external_buffers_allowed] =
            "External buffers are not allowed",
        [napi_cannot_run_js]            = "Cannot run JavaScript",
    };
    napi_extended_error_info *e = &env->last_err;
    if (e->error_code >= 0 && e->error_code < countof(errors)) {
        e->error_message = errors[e->error_code];
    } else {
        e->error_message = "Unknown failure";
    }
    *result = e;
    return napi_ok;
}

NAPI_EXTERN
napi_status napi_get_undefined(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, JS_UNDEFINED);
}

NAPI_EXTERN
napi_status napi_get_null(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, JS_NULL);
}

NAPI_EXTERN
napi_status napi_get_global(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_GetGlobalObject(ctx));
}

NAPI_EXTERN
napi_status napi_get_boolean(napi_env env, bool value, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, value ? JS_TRUE : JS_FALSE);
}

NAPI_EXTERN
napi_status napi_create_object(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_NewObject(ctx));
}

NAPI_EXTERN
napi_status napi_create_array(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_NewArray(ctx));
}

NAPI_EXTERN
napi_status napi_create_array_with_length(napi_env env, size_t length,
                                          napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    // like node, which passes it as an int to v8::Array::New()
    int len = max_int(0, (int)length);
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return js_napi_err(env, napi_pending_exception);
    if (JS_SetLength(ctx, arr, len) < 0) {
        JS_FreeValue(ctx, arr);
        return js_napi_err(env, napi_pending_exception);
    }
    return js_root(env, result, arr);
}

NAPI_EXTERN
napi_status napi_create_double(napi_env env, double value, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, js_number(value));
}

NAPI_EXTERN
napi_status napi_create_int32(napi_env env, int32_t value, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, js_int32(value));
}

NAPI_EXTERN
napi_status napi_create_uint32(napi_env env, uint32_t value, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, js_uint32(value));
}

NAPI_EXTERN
napi_status napi_create_int64(napi_env env, int64_t value, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_root(env, result, js_int64(value));
}

static napi_status js_napi_create_string(napi_env env, int encoding,
                                         const void *str, size_t length,
                                         napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    const uint16_t *s16;
    JSValue v;

    if (!str && length)
        return js_napi_err(env, napi_invalid_arg);
    s16 = str;
    if (length == NAPI_AUTO_LENGTH) {
        if (encoding == 16) {
            for (length = 0; s16[length]; length++)
                continue;
        } else {
            length = strlen(str);
        }
    }
    if (length > INT32_MAX)
        return js_napi_err(env, napi_invalid_arg);
    if (!str) {
        v = js_empty_string(ctx->rt);
    } else if (encoding == 1) {
        v = js_new_string8_len(ctx, str, length);
    } else if (encoding == 8) {
        v = JS_NewStringLen(ctx, str, length);
    } else {
        v = JS_NewStringUTF16(ctx, s16, length);
    }
    return js_root(env, result, v);
}

NAPI_EXTERN
napi_status napi_create_string_latin1(napi_env env, const char *str,
                                      size_t length, napi_value *result)
{
    return js_napi_create_string(env, 1, str, length, result);
}

NAPI_EXTERN
napi_status napi_create_string_utf8(napi_env env, const char *str,
                                    size_t length, napi_value *result)
{
    return js_napi_create_string(env, 8, str, length, result);
}

NAPI_EXTERN
napi_status napi_create_string_utf16(napi_env env, const char16_t *str,
                                     size_t length, napi_value *result)
{
    return js_napi_create_string(env, 16, str, length, result);
}

NAPI_EXTERN
napi_status node_api_create_property_key_latin1(napi_env env, const char *str,
                                                size_t length,
                                                napi_value *result)
{
    return napi_create_string_latin1(env, str, length, result);
}

NAPI_EXTERN
napi_status node_api_create_property_key_utf8(napi_env env, const char *str,
                                              size_t length,
                                              napi_value *result)
{
    return napi_create_string_utf8(env, str, length, result);
}

NAPI_EXTERN
napi_status node_api_create_property_key_utf16(napi_env env,
                                               const char16_t *str,
                                               size_t length,
                                               napi_value *result)
{
    return napi_create_string_utf16(env, str, length, result);
}

static napi_status js_napi_external_string(napi_env env, napi_status status,
                                           void *str, napi_finalize cb,
                                           void *hint, bool *copied)
{
    if (status != napi_ok)
        return status;
    // strings are always copied; like node, call the finalizer right away
    if (copied)
        *copied = true;
    if (cb)
        cb(env, str, hint);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status
node_api_create_external_string_latin1(napi_env env, char *str, size_t length,
                                       node_api_basic_finalize finalize_cb,
                                       void *finalize_hint,
                                       napi_value *result, bool *copied)
{
    napi_status status;

    status = napi_create_string_latin1(env, str, length, result);
    return js_napi_external_string(env, status, str, finalize_cb, finalize_hint,
                                   copied);
}

NAPI_EXTERN
napi_status
node_api_create_external_string_utf16(napi_env env, char16_t *str,
                                      size_t length,
                                      node_api_basic_finalize finalize_cb,
                                      void *finalize_hint,
                                      napi_value *result, bool *copied)
{
    napi_status status;

    status = napi_create_string_utf16(env, str, length, result);
    return js_napi_external_string(env, status, str, finalize_cb, finalize_hint,
                                   copied);
}

NAPI_EXTERN
napi_status napi_create_symbol(napi_env env, napi_value description,
                               napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValueConst desc;
    JSValue sym;

    desc = JS_UNDEFINED;
    if (description) {
        if (!JS_IsString(description->v))
            return js_napi_err(env, napi_string_expected);
        desc = description->v;
    }
    sym = js_symbol_constructor(ctx, JS_UNDEFINED, 1, &desc);
    return js_root(env, result, sym);
}

NAPI_EXTERN
napi_status node_api_symbol_for(napi_env env, const char *utf8description,
                                size_t length, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    napi_status status;
    napi_value str;
    JSValue sym;

    status = napi_create_string_utf8(env, utf8description, length, &str);
    if (status != napi_ok)
        return status;
    sym = JS_NewSymbolInternal(ctx, JS_VALUE_GET_STRING(js_dup(str->v)),
                               JS_ATOM_TYPE_GLOBAL_SYMBOL);
    return js_root(env, result, sym);
}

NAPI_EXTERN
napi_status napi_create_function(napi_env env, const char *utf8name,
                                 size_t length, napi_callback cb,
                                 void *data, napi_value *result)
{
    if (!env || !cb || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue val;
    JSAtom name;

    name = js_napi_name_atom(ctx, utf8name, length);
    if (name == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    val = js_napi_new_function(env, name, cb, data, /*constructor*/true);
    JS_FreeAtom(ctx, name);
    return js_root(env, result, val);
}

static JSValue js_napi_new_error(JSContext *ctx, JSErrorEnum error_num,
                                 JSValue msg, JSValue code)
{
    JSValue exc;

    exc = JS_MakeError2(ctx, error_num, /*add_backtrace*/false, "");
    if (JS_IsException(exc) || JS_IsException(msg) || JS_IsException(code)) {
        JS_FreeValue(ctx, msg);
        JS_FreeValue(ctx, code);
        goto exception;
    }
    if (JS_DefinePropertyValue(ctx, exc, JS_ATOM_message, msg,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, code);
        goto exception;
    }
    if (!JS_IsUndefined(code)) {
        if (JS_SetProperty(ctx, exc, JS_ATOM_code, code) < 0)
            goto exception;
    }
    // last, Error.prepareStackTrace() must see the message
    build_backtrace(ctx, exc, JS_UNDEFINED, NULL, 0, 0, 0);
    return exc;
exception:
    JS_FreeValue(ctx, exc);
    return JS_EXCEPTION;
}

static napi_status js_napi_create_error_of(napi_env env, napi_value code,
                                           napi_value msg, napi_value *result,
                                           JSErrorEnum error_num)
{
    if (!env || !msg || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue exc;

    if (!JS_IsString(msg->v))
        return js_napi_err(env, napi_string_expected);
    if (code && !JS_IsString(code->v))
        return js_napi_err(env, napi_string_expected);
    exc = js_napi_new_error(ctx, error_num, js_dup(msg->v),
                            code ? js_dup(code->v) : JS_UNDEFINED);
    return js_root(env, result, exc);
}

NAPI_EXTERN
napi_status napi_create_error(napi_env env, napi_value code, napi_value msg,
                              napi_value *result)
{
    return js_napi_create_error_of(env, code, msg, result, JS_PLAIN_ERROR);
}

NAPI_EXTERN
napi_status napi_create_type_error(napi_env env, napi_value code,
                                   napi_value msg, napi_value *result)
{
    return js_napi_create_error_of(env, code, msg, result, JS_TYPE_ERROR);
}

NAPI_EXTERN
napi_status napi_create_range_error(napi_env env, napi_value code,
                                    napi_value msg, napi_value *result)
{
    return js_napi_create_error_of(env, code, msg, result, JS_RANGE_ERROR);
}

NAPI_EXTERN
napi_status node_api_create_syntax_error(napi_env env, napi_value code,
                                         napi_value msg, napi_value *result)
{
    return js_napi_create_error_of(env, code, msg, result, JS_SYNTAX_ERROR);
}

NAPI_EXTERN
napi_status napi_typeof(napi_env env, napi_value value, napi_valuetype *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValueConst v = value->v;

    if (JS_IsUndefined(v)) {
        *result = napi_undefined;
    } else if (JS_IsNull(v)) {
        *result = napi_null;
    } else if (JS_IsBool(v)) {
        *result = napi_boolean;
    } else if (JS_IsNumber(v)) {
        *result = napi_number;
    } else if (JS_IsString(v)) {
        *result = napi_string;
    } else if (JS_IsSymbol(v)) {
        *result = napi_symbol;
    } else if (JS_IsBigInt(v)) {
        *result = napi_bigint;
    } else if (JS_IsObject(v)) {
        if (JS_GetClassID(v) == ctx->rt->napi_external_class_id) {
            *result = napi_external;
        } else if (JS_IsFunction(ctx, v)) {
            *result = napi_function;
        } else {
            *result = napi_object;
        }
    } else {
        return js_napi_err(env, napi_invalid_arg);
    }
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_double(napi_env env, napi_value value,
                                  double *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsNumber(value->v))
        return js_napi_err(env, napi_number_expected);
    JS_ToFloat64(ctx, result, value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_int32(napi_env env, napi_value value,
                                 int32_t *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsNumber(value->v))
        return js_napi_err(env, napi_number_expected);
    JS_ToInt32(ctx, result, value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_uint32(napi_env env, napi_value value,
                                  uint32_t *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsNumber(value->v))
        return js_napi_err(env, napi_number_expected);
    JS_ToUint32(ctx, result, value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_int64(napi_env env, napi_value value,
                                 int64_t *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    double d;

    if (!JS_IsNumber(value->v))
        return js_napi_err(env, napi_number_expected);
    JS_ToFloat64(ctx, &d, value->v);
    *result = 0;
    if (isfinite(d))
        JS_ToInt64Sat(ctx, result, value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_bool(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    if (!JS_IsBool(value->v))
        return js_napi_err(env, napi_boolean_expected);
    *result = JS_VALUE_GET_BOOL(value->v);
    return js_napi_err(env, napi_ok);
}

static napi_status js_napi_get_value_string(napi_env env, napi_value value,
                                            int encoding, void *buf,
                                            size_t bufsize, size_t *result)
{
    if (!env || !value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    const uint16_t *s16;
    const char *s8;
    size_t i, n, len;
    char *d8;

    if (!JS_IsString(value->v))
        return js_napi_err(env, napi_string_expected);
    if (!buf && !result)
        return js_napi_err(env, napi_invalid_arg);
    s8 = NULL;
    s16 = NULL;
    if (encoding == 8) {
        s8 = JS_ToCStringLen(ctx, &len, value->v);
    } else {
        s16 = JS_ToCStringLenUTF16(ctx, &len, value->v);
    }
    if (!s8 && !s16)
        return js_napi_err(env, napi_pending_exception);
    n = len;
    if (buf && n >= bufsize)
        n = bufsize ? bufsize - 1 : 0;
    // don't split multi-byte sequences
    while (s8 && n > 0 && n < len && (s8[n] & 0xC0) == 0x80)
        n--;
    if (buf && bufsize) {
        d8 = buf;
        if (encoding == 8) {
            memcpy(d8, s8, n);
            d8[n] = '\0';
        } else if (encoding == 16) {
            memcpy(d8, s16, n * sizeof(*s16));
            d8[2*n+0] = 0;
            d8[2*n+1] = 0;
        } else {
            for (i = 0; i < n; i++)
                d8[i] = s16[i];
            d8[n] = '\0';
        }
    }
    JS_FreeCString(ctx, s8);
    JS_FreeCStringUTF16(ctx, s16);
    if (result)
        *result = n;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_string_latin1(napi_env env, napi_value value,
                                         char *buf, size_t bufsize,
                                         size_t *result)
{
    return js_napi_get_value_string(env, value, 1, buf, bufsize, result);
}

NAPI_EXTERN
napi_status napi_get_value_string_utf8(napi_env env, napi_value value,
                                       char *buf, size_t bufsize,
                                       size_t *result)
{
    return js_napi_get_value_string(env, value, 8, buf, bufsize, result);
}

NAPI_EXTERN
napi_status napi_get_value_string_utf16(napi_env env, napi_value value,
                                        char16_t *buf, size_t bufsize,
                                        size_t *result)
{
    return js_napi_get_value_string(env, value, 16, buf, bufsize, result);
}

NAPI_EXTERN
napi_status napi_coerce_to_bool(napi_env env, napi_value value,
                                napi_value *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_ToBoolean(ctx, value->v));
}

NAPI_EXTERN
napi_status napi_coerce_to_number(napi_env env, napi_value value,
                                  napi_value *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_ToNumber(ctx, value->v));
}

NAPI_EXTERN
napi_status napi_coerce_to_object(napi_env env, napi_value value,
                                  napi_value *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_ToObject(ctx, value->v));
}

NAPI_EXTERN
napi_status napi_coerce_to_string(napi_env env, napi_value value,
                                  napi_value *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_ToString(ctx, value->v));
}

NAPI_EXTERN
napi_status napi_get_prototype(napi_env env, napi_value object,
                               napi_value *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsObject(object->v))
        return js_napi_err(env, napi_object_expected);
    return js_root(env, result, JS_GetPrototype(ctx, object->v));
}

NAPI_EXTERN
napi_status napi_get_all_property_names(napi_env env, napi_value object,
                                        napi_key_collection_mode key_mode,
                                        napi_key_filter key_filter,
                                        napi_key_conversion key_conversion,
                                        napi_value *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue arr, seen, obj, proto, key;
    JSPropertyDescriptor desc;
    JSPropertyEnum *tab;
    uint32_t i, len, n;
    int ret, gpn, mask, flags;
    JSAtom atom;

    if (!JS_IsObject(object->v))
        return js_napi_err(env, napi_object_expected);
    gpn = JS_GPN_SET_ENUM;
    if (!(key_filter & napi_key_skip_strings))
        gpn |= JS_GPN_STRING_MASK;
    if (!(key_filter & napi_key_skip_symbols))
        gpn |= JS_GPN_SYMBOL_MASK;
    mask = 0;
    if (key_filter & napi_key_writable)
        mask |= JS_PROP_WRITABLE;
    if (key_filter & napi_key_enumerable)
        mask |= JS_PROP_ENUMERABLE;
    if (key_filter & napi_key_configurable)
        mask |= JS_PROP_CONFIGURABLE;
    arr = JS_NewArray(ctx);
    seen = JS_NewObjectProto(ctx, JS_NULL);
    obj = js_dup(object->v);
    n = 0;
    if (JS_IsException(arr) || JS_IsException(seen))
        goto exception;
    // like for-in: keys in |seen| shadow inherited ones, filtered out or not
    while (JS_IsObject(obj)) {
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, obj, gpn))
            goto exception;
        ret = 0;
        for (i = 0; i < len && ret >= 0; i++) {
            atom = tab[i].atom;
            ret = JS_HasProperty(ctx, seen, atom);
            if (ret)
                continue;
            ret = JS_DefinePropertyValue(ctx, seen, atom, JS_TRUE,
                                         JS_PROP_C_W_E);
            if (ret < 0)
                break;
            flags = tab[i].is_enumerable ? JS_PROP_ENUMERABLE : 0;
            if (mask & ~JS_PROP_ENUMERABLE) {
                ret = JS_GetOwnProperty(ctx, &desc, obj, atom);
                if (ret <= 0)
                    continue;
                js_free_desc(ctx, &desc);
                flags = desc.flags;
                // like in V8, accessors are never read-only
                if (flags & JS_PROP_GETSET)
                    flags |= JS_PROP_WRITABLE;
            }
            if (mask != (flags & mask))
                continue;
            if (key_conversion == napi_key_keep_numbers &&
                __JS_AtomIsTaggedInt(atom)) {
                key = js_uint32(__JS_AtomToUInt32(atom));
            } else {
                key = JS_AtomToValue(ctx, atom);
            }
            ret = -1;
            if (!JS_IsException(key))
                ret = JS_SetPropertyUint32(ctx, arr, n++, key);
        }
        JS_FreePropertyEnum(ctx, tab, len);
        if (ret < 0)
            goto exception;
        if (key_mode == napi_key_own_only)
            break;
        proto = JS_GetPrototype(ctx, obj);
        JS_FreeValue(ctx, obj);
        obj = proto;
    }
    if (JS_IsException(obj))
        goto exception;
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, seen);
    return js_root(env, result, arr);
exception:
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, seen);
    JS_FreeValue(ctx, arr);
    return js_napi_err(env, napi_pending_exception);
}

NAPI_EXTERN
napi_status napi_get_property_names(napi_env env, napi_value object,
                                    napi_value *result)
{
    return napi_get_all_property_names(env, object,
                                       napi_key_include_prototypes,
                                       napi_key_enumerable |
                                       napi_key_skip_symbols,
                                       napi_key_numbers_to_strings, result);
}

NAPI_EXTERN
napi_status napi_set_property(napi_env env, napi_value object,
                              napi_value key, napi_value value)
{
    if (!env || !object || !key || !value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int ret = JS_SetPropertyValue(ctx, object->v, js_dup(key->v),
                                  js_dup(value->v), JS_PROP_THROW);
    return js_napi_ret(env, ret);
}

static napi_status js_napi_has_property_atom(napi_env env, napi_value object,
                                             JSAtom key, bool *result)
{
    JSContext *ctx = env->ctx;
    if (key == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    int ret = JS_HasProperty(ctx, object->v, key);
    JS_FreeAtom(ctx, key);
    return js_napi_ret_bool(env, ret, result);
}

static napi_status js_napi_get_property_atom(napi_env env, napi_value object,
                                             JSAtom key, napi_value *result)
{
    JSContext *ctx = env->ctx;
    if (key == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    JSValue v = JS_GetProperty(ctx, object->v, key);
    JS_FreeAtom(ctx, key);
    return js_root(env, result, v);
}

static napi_status js_napi_delete_property_atom(napi_env env, napi_value object,
                                                JSAtom key, bool *result)
{
    JSContext *ctx = env->ctx;
    if (key == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    int ret = JS_DeleteProperty(ctx, object->v, key, /*flags*/0);
    JS_FreeAtom(ctx, key);
    return js_napi_ret_bool(env, ret, result);
}

NAPI_EXTERN
napi_status napi_has_property(napi_env env, napi_value object,
                              napi_value key, bool *result)
{
    if (!env || !object || !key || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom atom = JS_ValueToAtom(ctx, key->v);
    return js_napi_has_property_atom(env, object, atom, result);
}

NAPI_EXTERN
napi_status napi_get_property(napi_env env, napi_value object,
                              napi_value key, napi_value *result)
{
    if (!env || !object || !key || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue v = JS_GetPropertyValue(ctx, object->v, js_dup(key->v));
    return js_root(env, result, v);
}

NAPI_EXTERN
napi_status napi_delete_property(napi_env env, napi_value object,
                                 napi_value key, bool *result)
{
    if (!env || !object || !key)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom atom = JS_ValueToAtom(ctx, key->v);
    return js_napi_delete_property_atom(env, object, atom, result);
}

NAPI_EXTERN
napi_status napi_has_own_property(napi_env env, napi_value object,
                                  napi_value key, bool *result)
{
    if (!env || !object || !key || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom atom;
    int ret;

    if (!JS_IsObject(object->v))
        return js_napi_err(env, napi_object_expected);
    if (!JS_IsString(key->v) && !JS_IsSymbol(key->v))
        return js_napi_err(env, napi_name_expected);
    atom = JS_ValueToAtom(ctx, key->v);
    if (atom == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    ret = JS_GetOwnProperty(ctx, NULL, object->v, atom);
    JS_FreeAtom(ctx, atom);
    return js_napi_ret_bool(env, ret, result);
}

NAPI_EXTERN
napi_status napi_set_named_property(napi_env env, napi_value object,
                                    const char *utf8name, napi_value value)
{
    if (!env || !object || !value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int ret = JS_SetPropertyStr(ctx, object->v, utf8name, js_dup(value->v));
    return js_napi_ret(env, ret);
}

NAPI_EXTERN
napi_status napi_has_named_property(napi_env env, napi_value object,
                                    const char *utf8name, bool *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom key = JS_NewAtom(ctx, utf8name);
    return js_napi_has_property_atom(env, object, key, result);
}

NAPI_EXTERN
napi_status napi_get_named_property(napi_env env, napi_value object,
                                    const char *utf8name, napi_value *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom key = JS_NewAtom(ctx, utf8name);
    return js_napi_get_property_atom(env, object, key, result);
}

NAPI_EXTERN
napi_status napi_set_element(napi_env env, napi_value object,
                             uint32_t index, napi_value value)
{
    if (!env || !object || !value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int ret = JS_SetPropertyUint32(ctx, object->v, index, js_dup(value->v));
    return js_napi_ret(env, ret);
}

NAPI_EXTERN
napi_status napi_has_element(napi_env env, napi_value object,
                             uint32_t index, bool *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom atom = JS_NewAtomUInt32(ctx, index);
    return js_napi_has_property_atom(env, object, atom, result);
}

NAPI_EXTERN
napi_status napi_get_element(napi_env env, napi_value object,
                             uint32_t index, napi_value *result)
{
    if (!env || !object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom key = JS_NewAtomUInt32(ctx, index);
    return js_napi_get_property_atom(env, object, key, result);
}

NAPI_EXTERN
napi_status napi_delete_element(napi_env env, napi_value object,
                                uint32_t index, bool *result)
{
    if (!env || !object)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom key = JS_NewAtomUInt32(ctx, index);
    return js_napi_delete_property_atom(env, object, key, result);
}

static napi_status js_napi_define_props(napi_env env, JSValueConst object,
                                        JSValueConst ctor, size_t count,
                                        const napi_property_descriptor *props)
{
    JSContext *ctx = env->ctx;
    const napi_property_descriptor *d;
    JSValue getter, setter, val;
    JSValueConst target;
    JSAtom atom;
    int flags, ret;
    size_t i;

    if (count && !props)
        return js_napi_err(env, napi_invalid_arg);
    for (i = 0; i < count; i++) {
        d = &props[i];
        if (d->utf8name) {
            atom = JS_NewAtom(ctx, d->utf8name);
        } else if (d->name &&
                   (JS_IsString(d->name->v) || JS_IsSymbol(d->name->v))) {
            atom = JS_ValueToAtom(ctx, d->name->v);
        } else {
            return js_napi_err(env, napi_name_expected);
        }
        if (atom == JS_ATOM_NULL)
            return js_napi_err(env, napi_pending_exception);
        target = object;
        // only napi_define_class() passes a constructor
        if ((d->attributes & napi_static) && !JS_IsUndefined(ctor))
            target = ctor;
        flags = JS_PROP_THROW;
        if (d->attributes & napi_enumerable)
            flags |= JS_PROP_ENUMERABLE;
        if (d->attributes & napi_configurable)
            flags |= JS_PROP_CONFIGURABLE;
        if (d->getter || d->setter) {
            getter = JS_UNDEFINED;
            setter = JS_UNDEFINED;
            if (d->getter) {
                getter = js_napi_new_function(env, atom, d->getter, d->data,
                                              /*constructor*/false);
            }
            if (d->setter && !JS_IsException(getter)) {
                setter = js_napi_new_function(env, atom, d->setter, d->data,
                                              /*constructor*/false);
            }
            if (JS_IsException(getter) || JS_IsException(setter)) {
                JS_FreeValue(ctx, getter);
                ret = -1;
            } else {
                ret = JS_DefinePropertyGetSet(ctx, target, atom,
                                              getter, setter, flags);
            }
        } else {
            if (d->attributes & napi_writable)
                flags |= JS_PROP_WRITABLE;
            if (d->method) {
                val = js_napi_new_function(env, atom, d->method, d->data,
                                           /*constructor*/true);
            } else if (d->value) {
                val = js_dup(d->value->v);
            } else {
                JS_FreeAtom(ctx, atom);
                return js_napi_err(env, napi_invalid_arg);
            }
            ret = -1;
            if (!JS_IsException(val))
                ret = JS_DefinePropertyValue(ctx, target, atom, val, flags);
        }
        JS_FreeAtom(ctx, atom);
        if (ret < 0)
            return js_napi_err(env, napi_pending_exception);
    }
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_define_properties(napi_env env, napi_value object,
                                   size_t property_count,
                                   const napi_property_descriptor *properties)
{
    if (!env || !object)
        return js_napi_err(env, napi_invalid_arg);
    if (!JS_IsObject(object->v))
        return js_napi_err(env, napi_object_expected);
    return js_napi_define_props(env, object->v, JS_UNDEFINED,
                                property_count, properties);
}

static napi_status js_napi_object_seal_or_freeze(napi_env env,
                                                 napi_value object, bool freeze)
{
    if (!env || !object)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int ret;

    // like node, which calls ToObject() on |object|
    if (JS_IsUndefined(object->v) || JS_IsNull(object->v))
        return js_napi_err(env, napi_object_expected);
    if (freeze) {
        ret = JS_FreezeObject(ctx, object->v);
    } else {
        ret = JS_SealObject(ctx, object->v);
    }
    return js_napi_ret(env, ret);
}

NAPI_EXTERN
napi_status napi_object_freeze(napi_env env, napi_value object)
{
    return js_napi_object_seal_or_freeze(env, object, /*freeze*/true);
}

NAPI_EXTERN
napi_status napi_object_seal(napi_env env, napi_value object)
{
    return js_napi_object_seal_or_freeze(env, object, /*freeze*/false);
}

NAPI_EXTERN
napi_status napi_is_array(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = JS_IsArray(value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_array_length(napi_env env, napi_value value,
                                  uint32_t *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int64_t len;

    if (!JS_IsArray(value->v))
        return js_napi_err(env, napi_array_expected);
    if (JS_GetLength(ctx, value->v, &len) < 0)
        return js_napi_err(env, napi_pending_exception);
    *result = len;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_strict_equals(napi_env env, napi_value lhs, napi_value rhs,
                               bool *result)
{
    if (!env || !lhs || !rhs || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    *result = js_strict_eq(ctx, lhs->v, rhs->v);
    return js_napi_err(env, napi_ok);
}

static napi_status js_napi_call(napi_env env, napi_value recv, napi_value func,
                                size_t argc, const napi_value *argv,
                                napi_value *result, bool construct)
{
    JSContext *ctx = env->ctx;
    JSValue args_s[16], *args, rval;
    size_t i;

    if (argc > 0 && !argv)
        return js_napi_err(env, napi_invalid_arg);
    if (!JS_IsFunction(ctx, func->v))
        return js_napi_err(env, napi_function_expected);
    args = args_s;
    if (argc > countof(args_s)) {
        if (argc > INT32_MAX) {
            JS_ThrowRangeError(ctx, "too many arguments");
            return js_napi_err(env, napi_pending_exception);
        }
        args = js_malloc(ctx, argc * sizeof(*args));
        if (!args)
            return js_napi_err(env, napi_pending_exception);
    }
    for (i = 0; i < argc; i++)
        args[i] = argv[i]->v;
    if (construct) {
        rval = JS_CallConstructor(ctx, func->v, argc, vc(args));
    } else {
        rval = JS_Call(ctx, func->v, recv->v, argc, vc(args));
    }
    if (args != args_s)
        js_free(ctx, args);
    if (JS_IsException(rval))
        return js_napi_err(env, napi_pending_exception);
    if (result)
        return js_root(env, result, rval);
    JS_FreeValue(ctx, rval);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_call_function(napi_env env, napi_value recv, napi_value func,
                               size_t argc, const napi_value *argv,
                               napi_value *result)
{
    if (!env || !recv || !func)
        return js_napi_err(env, napi_invalid_arg);
    return js_napi_call(env, recv, func, argc, argv, result,
                        /*construct*/false);
}

NAPI_EXTERN
napi_status napi_new_instance(napi_env env, napi_value constructor,
                              size_t argc, const napi_value *argv,
                              napi_value *result)
{
    if (!env || !constructor || !result)
        return js_napi_err(env, napi_invalid_arg);
    return js_napi_call(env, NULL, constructor, argc, argv, result,
                        /*construct*/true);
}

NAPI_EXTERN
napi_status napi_instanceof(napi_env env, napi_value object,
                            napi_value constructor, bool *result)
{
    if (!env || !object || !constructor || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsFunction(ctx, constructor->v)) {
        JS_ThrowTypeError(ctx, "Constructor must be a function");
        return js_napi_err(env, napi_function_expected);
    }
    int ret = JS_IsInstanceOf(ctx, object->v, constructor->v);
    return js_napi_ret_bool(env, ret, result);
}

NAPI_EXTERN
napi_status napi_get_cb_info(napi_env env, napi_callback_info ci,
                             size_t *argc, napi_value *argv,
                             napi_value *this_arg, void **data)
{
    if (!env || !ci || (argv && !argc))
        return js_napi_err(env, napi_invalid_arg);
    size_t i;

    // no need to root them, the caller's arguments outlive the callback
    if (argc) {
        for (i = 0; argv && i < *argc; i++) {
            argv[i] = &ci->undefined;
            if (i < ci->argc)
                argv[i] = (napi_value)&ci->argv[i];
        }
        *argc = ci->argc;
    }
    if (this_arg)
        *this_arg = &ci->this_val;
    if (data)
        *data = ci->data;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_new_target(napi_env env, napi_callback_info ci,
                                napi_value *result)
{
    if (!env || !ci || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = NULL;
    if (!JS_IsUndefined(ci->new_target.v))
        *result = &ci->new_target;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_define_class(napi_env env, const char *utf8name,
                              size_t length, napi_callback constructor,
                              void *data, size_t property_count,
                              const napi_property_descriptor *properties,
                              napi_value *result)
{
    if (!env || !constructor || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue ctor, proto;
    napi_status status;
    JSAtom name;

    name = js_napi_name_atom(ctx, utf8name, length);
    if (name == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    ctor = js_napi_new_function(env, name, constructor, data,
                                /*constructor*/true);
    JS_FreeAtom(ctx, name);
    if (JS_IsException(ctor))
        return js_napi_err(env, napi_pending_exception);
    proto = JS_GetProperty(ctx, ctor, JS_ATOM_prototype);
    status = napi_pending_exception;
    if (!JS_IsException(proto)) {
        status = js_napi_define_props(env, proto, ctor, property_count,
                                      properties);
    }
    JS_FreeValue(ctx, proto);
    if (status != napi_ok) {
        JS_FreeValue(ctx, ctor);
        return js_napi_err(env, status);
    }
    return js_root(env, result, ctor);
}

NAPI_EXTERN
napi_status napi_wrap(napi_env env, napi_value js_object, void *native_object,
                      napi_finalize finalize_cb, void *finalize_hint,
                      napi_ref *result)
{
    if (!env || !js_object)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSAtom atom;

    if (!JS_IsObject(js_object->v))
        return js_napi_err(env, napi_object_expected);
    if (js_napi_get_wrap(ctx->rt, js_object->v))
        return js_napi_err(env, napi_invalid_arg);
    atom = js_napi_private_atom(ctx, &ctx->rt->napi_wrap_atom);
    if (atom == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    return js_napi_attach(env, js_object, atom, native_object,
                          finalize_cb, finalize_hint, result);
}

NAPI_EXTERN
napi_status napi_unwrap(napi_env env, napi_value js_object, void **result)
{
    if (!env || !js_object || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    NapiExternal *e;

    if (!JS_IsObject(js_object->v))
        return js_napi_err(env, napi_object_expected);
    e = js_napi_get_wrap(ctx->rt, js_object->v);
    if (!e)
        return js_napi_err(env, napi_invalid_arg);
    *result = e->data;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_remove_wrap(napi_env env, napi_value js_object, void **result)
{
    if (!env || !js_object)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    NapiExternal *e;

    if (!JS_IsObject(js_object->v))
        return js_napi_err(env, napi_object_expected);
    e = js_napi_get_wrap(ctx->rt, js_object->v);
    if (!e)
        return js_napi_err(env, napi_invalid_arg);
    if (result)
        *result = e->data;
    e->cb = NULL; // no finalizer call after removal
    if (delete_property(ctx, JS_VALUE_GET_OBJ(js_object->v),
                        ctx->rt->napi_wrap_atom) <= 0)
        return js_napi_err(env, napi_generic_failure);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_add_finalizer(napi_env env, napi_value js_object,
                               void *native_object, napi_finalize finalize_cb,
                               void *finalize_hint, napi_ref *result)
{
    if (!env || !js_object || !finalize_cb)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    napi_status status;
    JSAtom atom;

    if (!JS_IsObject(js_object->v))
        return js_napi_err(env, napi_object_expected);
    // every finalizer gets a hidden property of its own
    atom = js_napi_new_private_atom(ctx);
    if (atom == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    status = js_napi_attach(env, js_object, atom, native_object,
                            finalize_cb, finalize_hint, result);
    JS_FreeAtom(ctx, atom);
    return status;
}

NAPI_EXTERN
napi_status napi_create_external(napi_env env, void *data,
                                 napi_finalize finalize_cb, void *finalize_hint,
                                 napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSValue v = js_napi_new_external(env, data, finalize_cb, finalize_hint);
    return js_root(env, result, v);
}

NAPI_EXTERN
napi_status napi_get_value_external(napi_env env, napi_value value,
                                    void **result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    NapiExternal *e = js_napi_get_external(env->ctx->rt, value->v);
    if (!e)
        return js_napi_err(env, napi_invalid_arg);
    *result = e->data;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_reference(napi_env env, napi_value value,
                                  uint32_t initial_refcount, napi_ref *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    NapiRetained *r;

    if (!is_valid_weakref_target(value->v))
        return js_napi_err(env, napi_invalid_arg);
    r = js_napi_retain(env);
    if (!r)
        return js_napi_err(env, napi_pending_exception);
    r->count = initial_refcount;
    if (r->count) {
        r->v[0] = js_dup(value->v);
    } else {
        r->v[0] = js_weakref_new(ctx, JS_UNDEFINED, value->v);
        if (JS_IsException(r->v[0])) {
            js_napi_release(r);
            return js_napi_err(env, napi_pending_exception);
        }
    }
    *result = r;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_delete_reference(napi_env env, napi_ref ref)
{
    if (!env || !ref)
        return js_napi_err(env, napi_invalid_arg);
    js_napi_release(ref);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_reference_ref(napi_env env, napi_ref ref, uint32_t *result)
{
    if (!env || !ref)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue v;

    if (ref->count == 0) {
        v = js_weakref_get(ref->v[0]);
        JS_FreeValue(ctx, ref->v[0]);
        ref->v[0] = v;
    }
    ref->count++;
    if (result)
        *result = ref->count;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_reference_unref(napi_env env, napi_ref ref, uint32_t *result)
{
    if (!env || !ref)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue v;

    if (ref->count == 0)
        return js_napi_err(env, napi_generic_failure);
    if (--ref->count == 0 && !JS_IsUndefined(ref->v[0])) {
        v = js_weakref_new(ctx, JS_UNDEFINED, ref->v[0]);
        if (JS_IsException(v)) {
            ref->count++;
            return js_napi_err(env, napi_pending_exception);
        }
        JS_FreeValue(ctx, ref->v[0]);
        ref->v[0] = v;
    }
    if (result)
        *result = ref->count;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_reference_value(napi_env env, napi_ref ref,
                                     napi_value *result)
{
    if (!env || !ref || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSValue v;

    if (ref->count) {
        v = js_dup(ref->v[0]);
    } else {
        v = js_weakref_get(ref->v[0]);
    }
    if (JS_IsUndefined(v)) {
        *result = NULL; // collected
        return js_napi_err(env, napi_ok);
    }
    return js_root(env, result, v);
}

NAPI_EXTERN
napi_status napi_open_handle_scope(napi_env env, napi_handle_scope *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    NapiHandleScope *scope = js_malloc(ctx, sizeof(*scope));
    if (!scope)
        return js_napi_err(env, napi_pending_exception);
    js_napi_open_handle_scope(ctx, scope);
    *result = scope;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_close_handle_scope(napi_env env, napi_handle_scope scope)
{
    if (!env || !scope)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (ctx->napi_scopes.next != &scope->link)
        return js_napi_err(env, napi_handle_scope_mismatch);
    js_napi_close_handle_scope(ctx, scope);
    js_free(ctx, scope);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status
napi_open_escapable_handle_scope(napi_env env,
                                 napi_escapable_handle_scope *result)
{
    return napi_open_handle_scope(env, result);
}

NAPI_EXTERN
napi_status napi_close_escapable_handle_scope(napi_env env,
                                              napi_escapable_handle_scope scope)
{
    return napi_close_handle_scope(env, scope);
}

NAPI_EXTERN
napi_status napi_escape_handle(napi_env env, napi_escapable_handle_scope scope,
                               napi_value escapee, napi_value *result)
{
    if (!env || !scope || !escapee || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    struct list_head *next = scope->link.next;
    if (scope->escaped)
        return js_napi_err(env, napi_escape_called_twice);
    if (next == &ctx->napi_scopes)
        return js_napi_err(env, napi_handle_scope_mismatch);
    scope->escaped = true;
    NapiHandleScope *parent = list_entry(next, NapiHandleScope, link);
    return js_root_in_scope(env, parent, result, js_dup(escapee->v));
}

NAPI_EXTERN
napi_status napi_throw(napi_env env, napi_value error)
{
    if (!env || !error)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JS_Throw(ctx, js_dup(error->v));
    return js_napi_err(env, napi_ok);
}

static napi_status js_napi_throw_error_of(napi_env env, const char *code,
                                          const char *msg,
                                          JSErrorEnum error_num)
{
    if (!env)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue exc;

    exc = js_napi_new_error(ctx, error_num, JS_NewString(ctx, msg ? msg : ""),
                            code ? JS_NewString(ctx, code) : JS_UNDEFINED);
    if (JS_IsException(exc))
        return js_napi_err(env, napi_pending_exception);
    JS_Throw(ctx, exc);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_throw_error(napi_env env, const char *code, const char *msg)
{
    return js_napi_throw_error_of(env, code, msg, JS_PLAIN_ERROR);
}

NAPI_EXTERN
napi_status napi_throw_type_error(napi_env env, const char *code,
                                  const char *msg)
{
    return js_napi_throw_error_of(env, code, msg, JS_TYPE_ERROR);
}

NAPI_EXTERN
napi_status napi_throw_range_error(napi_env env, const char *code,
                                   const char *msg)
{
    return js_napi_throw_error_of(env, code, msg, JS_RANGE_ERROR);
}

NAPI_EXTERN
napi_status node_api_throw_syntax_error(napi_env env, const char *code,
                                        const char *msg)
{
    return js_napi_throw_error_of(env, code, msg, JS_SYNTAX_ERROR);
}

NAPI_EXTERN
napi_status napi_is_error(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = JS_IsError(value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_is_exception_pending(napi_env env, bool *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    *result = JS_HasException(ctx);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_and_clear_last_exception(napi_env env, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue exc = JS_GetException(ctx);
    if (JS_IsUninitialized(exc))
        exc = JS_UNDEFINED;
    return js_root(env, result, exc);
}

NAPI_EXTERN
napi_status napi_is_arraybuffer(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = JS_IsArrayBuffer(value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_arraybuffer(napi_env env, size_t byte_length,
                                    void **data, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue obj = js_array_buffer_constructor1(ctx, JS_UNDEFINED, byte_length,
                                               NULL);
    if (JS_IsException(obj))
        return js_napi_err(env, napi_pending_exception);
    if (data) {
        JSArrayBuffer *abuf = JS_GetOpaque(obj, JS_CLASS_ARRAY_BUFFER);
        *data = abuf->data;
    }
    return js_root(env, result, obj);
}

static void *js_napi_free_external_arraybuffer(JSRuntime *rt, void *opaque,
                                               void *ptr, size_t size)
{
    NapiExternal *e = opaque;
    // refuse transfer() to a different length, the addon owns |ptr|
    if (size)
        return NULL;
    e->data = ptr;
    js_napi_defer_finalizer(rt, e);
    return NULL;
}

NAPI_EXTERN
napi_status napi_create_external_arraybuffer(napi_env env, void *external_data,
                                             size_t byte_length,
                                             napi_finalize finalize_cb,
                                             void *finalize_hint,
                                             napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSReallocArrayBufferDataFunc *free_func;
    NapiExternal *e;
    JSValue obj;

    e = NULL;
    free_func = NULL;
    if (finalize_cb) {
        e = js_napi_alloc_external(env, external_data, finalize_cb,
                                   finalize_hint);
        if (!e)
            return js_napi_err(env, napi_pending_exception);
        free_func = js_napi_free_external_arraybuffer;
    }
    obj = JS_NewArrayBuffer(ctx, external_data, byte_length, /*max_len*/0,
                            free_func, e, /*is_shared*/false);
    if (JS_IsException(obj)) {
        js_free(ctx, e);
        return js_napi_err(env, napi_pending_exception);
    }
    if (e)
        env->ref_count++;
    return js_root(env, result, obj);
}

NAPI_EXTERN
napi_status napi_get_arraybuffer_info(napi_env env, napi_value obj,
                                      void **data, size_t *byte_length)
{
    if (!env || !obj)
        return js_napi_err(env, napi_invalid_arg);
    if (!JS_IsArrayBuffer(obj->v))
        return js_napi_err(env, napi_invalid_arg);
    JSArrayBuffer *abuf = JS_GetOpaque(obj->v, JS_CLASS_ARRAY_BUFFER);
    if (data)
        *data = abuf->data;
    if (byte_length)
        *byte_length = abuf->byte_length;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_detach_arraybuffer(napi_env env, napi_value arraybuffer)
{
    if (!env || !arraybuffer)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSArrayBuffer *abuf;

    if (!JS_IsObject(arraybuffer->v))
        return js_napi_err(env, napi_object_expected);
    // note: *not* a SharedArrayBuffer, that's a different class
    abuf = JS_GetOpaque(arraybuffer->v, JS_CLASS_ARRAY_BUFFER);
    if (!abuf)
        return js_napi_err(env, napi_arraybuffer_expected);
    if (abuf->immutable)
        return js_napi_err(env, napi_detachable_arraybuffer_expected);
    JS_DetachArrayBuffer(ctx, arraybuffer->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_is_detached_arraybuffer(napi_env env, napi_value value,
                                         bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSArrayBuffer *abuf = JS_GetOpaque(value->v, JS_CLASS_ARRAY_BUFFER);
    *result = abuf && abuf->detached;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_is_typedarray(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = JS_GetTypedArrayType(value->v) >= 0;
    return js_napi_err(env, napi_ok);
}

static const uint8_t napi2qjs[] = {
    [napi_int8_array]           = JS_TYPED_ARRAY_INT8,
    [napi_uint8_array]          = JS_TYPED_ARRAY_UINT8,
    [napi_uint8_clamped_array]  = JS_TYPED_ARRAY_UINT8C,
    [napi_int16_array]          = JS_TYPED_ARRAY_INT16,
    [napi_uint16_array]         = JS_TYPED_ARRAY_UINT16,
    [napi_int32_array]          = JS_TYPED_ARRAY_INT32,
    [napi_uint32_array]         = JS_TYPED_ARRAY_UINT32,
    [napi_float32_array]        = JS_TYPED_ARRAY_FLOAT32,
    [napi_float64_array]        = JS_TYPED_ARRAY_FLOAT64,
    [napi_bigint64_array]       = JS_TYPED_ARRAY_BIG_INT64,
    [napi_biguint64_array]      = JS_TYPED_ARRAY_BIG_UINT64,
    [napi_float16_array]        = JS_TYPED_ARRAY_FLOAT16,
};

static napi_status js_napi_create_view(napi_env env, int type, size_t length,
                                       napi_value arraybuffer,
                                       size_t byte_offset, napi_value *result)
{
    if (!env || !arraybuffer || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue argv[3], obj;

    if (!JS_IsArrayBuffer(arraybuffer->v))
        return js_napi_err(env, napi_invalid_arg);
    // the constructors throw a RangeError for bad offsets and lengths;
    // sizes over INT64_MAX turn negative and are rejected likewise
    argv[0] = arraybuffer->v;
    argv[1] = js_int64(byte_offset);
    argv[2] = js_int64(length);
    if (type < 0) {
        obj = js_dataview_constructor(ctx, JS_UNDEFINED, countof(argv),
                                      vc(argv));
    } else {
        obj = JS_NewTypedArray(ctx, countof(argv), vc(argv), type);
    }
    return js_root(env, result, obj);
}

NAPI_EXTERN
napi_status napi_create_typedarray(napi_env env, napi_typedarray_type type,
                                   size_t length, napi_value arraybuffer,
                                   size_t byte_offset, napi_value *result)
{
    if ((unsigned)type >= countof(napi2qjs))
        return js_napi_err(env, napi_invalid_arg);
    return js_napi_create_view(env, napi2qjs[type], length, arraybuffer,
                               byte_offset, result);
}

NAPI_EXTERN
napi_status napi_get_typedarray_info(napi_env env, napi_value typedarray,
                                     napi_typedarray_type *type,
                                     size_t *length, void **data,
                                     napi_value *arraybuffer,
                                     size_t *byte_offset)
{
    if (!env || !typedarray)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    size_t offset, byte_length, bytes_per_element, size;
    JSValue buf;
    uint8_t *ptr;
    int i, t;

    t = JS_GetTypedArrayType(typedarray->v);
    if (t < 0)
        return js_napi_err(env, napi_invalid_arg);
    if (type) {
        for (i = 0; i < countof(napi2qjs); i++) {
            if (napi2qjs[i] == t)
                break;
        }
        if (i == countof(napi2qjs))
            return js_napi_err(env, napi_invalid_arg);
        *type = i;
    }
    buf = JS_GetTypedArrayBuffer(ctx, typedarray->v, &offset, &byte_length,
                                 &bytes_per_element);
    if (JS_IsException(buf))
        return js_napi_err(env, napi_pending_exception);
    if (length)
        *length = byte_length / bytes_per_element;
    if (byte_offset)
        *byte_offset = offset;
    if (data) {
        ptr = JS_GetArrayBuffer(ctx, &size, buf);
        *data = ptr ? ptr + offset : NULL;
    }
    if (arraybuffer)
        return js_root(env, arraybuffer, buf);
    JS_FreeValue(ctx, buf);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_dataview(napi_env env, size_t length,
                                 napi_value arraybuffer, size_t byte_offset,
                                 napi_value *result)
{
    return js_napi_create_view(env, /*type*/-1, length, arraybuffer,
                               byte_offset, result);
}

NAPI_EXTERN
napi_status napi_is_dataview(napi_env env, napi_value value, bool *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = JS_IsDataView(value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_dataview_info(napi_env env, napi_value dataview,
                                   size_t *bytelength, void **data,
                                   napi_value *arraybuffer, size_t *byte_offset)
{
    if (!env || !dataview)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSArrayBuffer *abuf;
    JSTypedArray *ta;

    if (!JS_IsDataView(dataview->v))
        return js_napi_err(env, napi_invalid_arg);
    // the buffer *may* have been detached or resized since
    if (dataview_is_oob(JS_VALUE_GET_OBJ(dataview->v))) {
        JS_ThrowTypeErrorArrayBufferOOB(ctx);
        return js_napi_err(env, napi_pending_exception);
    }
    ta = JS_VALUE_GET_OBJ(dataview->v)->u.typed_array;
    abuf = ta->buffer->u.array_buffer;
    if (bytelength) {
        *bytelength = ta->length;
        if (ta->track_rab)
            *bytelength = abuf->byte_length - ta->offset;
    }
    if (data)
        *data = abuf->data + ta->offset;
    if (byte_offset)
        *byte_offset = ta->offset;
    if (arraybuffer) {
        return js_root(env, arraybuffer,
                       js_dup(JS_MKPTR(JS_TAG_OBJECT, ta->buffer)));
    }
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_version(napi_env env, uint32_t *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    *result = NAPI_VERSION;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_promise(napi_env env, napi_deferred *deferred,
                                napi_value *promise)
{
    if (!env || !deferred || !promise)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    NapiRetained *r;
    JSValue p;

    r = js_napi_retain(env);
    if (!r)
        return js_napi_err(env, napi_pending_exception);
    p = JS_NewPromiseCapability(ctx, r->v);
    if (JS_IsException(p)) {
        js_napi_release(r);
        return js_napi_err(env, napi_pending_exception);
    }
    *deferred = r;
    return js_root(env, promise, p);
}

static napi_status js_napi_conclude_deferred(napi_env env,
                                             napi_deferred deferred,
                                             napi_value value, int which)
{
    if (!env || !deferred || !value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue ret;

    ret = JS_Call(ctx, deferred->v[which], JS_UNDEFINED, 1, vc(&value->v));
    js_napi_release(deferred);
    if (JS_IsException(ret))
        return js_napi_err(env, napi_pending_exception);
    JS_FreeValue(ctx, ret);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_resolve_deferred(napi_env env, napi_deferred deferred,
                                  napi_value resolution)
{
    return js_napi_conclude_deferred(env, deferred, resolution, 0);
}

NAPI_EXTERN
napi_status napi_reject_deferred(napi_env env, napi_deferred deferred,
                                 napi_value rejection)
{
    return js_napi_conclude_deferred(env, deferred, rejection, 1);
}

NAPI_EXTERN
napi_status napi_is_promise(napi_env env, napi_value promise, bool *is_promise)
{
    if (!env || !promise || !is_promise)
        return js_napi_err(env, napi_invalid_arg);
    *is_promise = JS_IsPromise(promise->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_run_script(napi_env env, napi_value script, napi_value *result)
{
    if (!env || !script || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    const char *str;
    size_t len;
    JSValue v;

    if (!JS_IsString(script->v))
        return js_napi_err(env, napi_string_expected);
    str = JS_ToCStringLen(ctx, &len, script->v);
    if (!str)
        return js_napi_err(env, napi_pending_exception);
    v = JS_Eval(ctx, str, len, "<script>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(ctx, str);
    return js_root(env, result, v);
}

NAPI_EXTERN
napi_status napi_adjust_external_memory(napi_env env, int64_t change_in_bytes,
                                        int64_t *adjusted_value)
{
    if (!env || !adjusted_value)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    int64_t v;

    // bookkeeping only, it doesn't influence the garbage collector
    v = ctx->napi_external_memory;
    if (change_in_bytes > INT64_MAX - v) {
        v = INT64_MAX;
    } else {
        v = max_int64(0, v + change_in_bytes);
    }
    ctx->napi_external_memory = v;
    *adjusted_value = v;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_date(napi_env env, double time, napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_NewDate(ctx, time));
}

NAPI_EXTERN
napi_status napi_is_date(napi_env env, napi_value value, bool *is_date)
{
    if (!env || !value || !is_date)
        return js_napi_err(env, napi_invalid_arg);
    *is_date = JS_IsDate(value->v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_date_value(napi_env env, napi_value value, double *result)
{
    if (!env || !value || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    if (!JS_IsDate(value->v))
        return js_napi_err(env, napi_date_expected);
    JS_ToFloat64(ctx, result, JS_VALUE_GET_OBJ(value->v)->u.object_data);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_create_bigint_int64(napi_env env, int64_t value,
                                     napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_NewBigInt64(ctx, value));
}

NAPI_EXTERN
napi_status napi_create_bigint_uint64(napi_env env, uint64_t value,
                                      napi_value *result)
{
    if (!env || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    return js_root(env, result, JS_NewBigUint64(ctx, value));
}

static JSValue js_napi_new_bigint(JSContext *ctx, int sign_bit,
                                  size_t word_count, const uint64_t *words)
{
    JSBigInt *r;
    size_t i, n;

    // js_bigint_new() throws a RangeError when the BigInt is too big
    n = min_int(JS_BIGINT_MAX_SIZE, word_count);
    // |words| is the magnitude, the extra limb is for the sign
    r = js_bigint_new(ctx, 2*n + 1);
    if (!r)
        return JS_EXCEPTION;
    for (i = 0; i < n; i++) {
        r->tab[2*i+0] = words[i];
        r->tab[2*i+1] = words[i] >> 32;
    }
    r->tab[2*n] = 0;
    if (sign_bit)
        js_mp_neg(r->tab, r->tab, r->len);
    r = js_bigint_normalize(ctx, r);
    return JS_CompactBigInt(ctx, r);
}

NAPI_EXTERN
napi_status napi_create_bigint_words(napi_env env, int sign_bit,
                                     size_t word_count, const uint64_t *words,
                                     napi_value *result)
{
    if (!env || !words || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue v;

    if (word_count > INT_MAX) // like node
        return js_napi_err(env, napi_invalid_arg);
    v = js_napi_new_bigint(ctx, sign_bit, word_count, words);
    return js_root(env, result, v);
}

static size_t js_napi_bigint_words(JSValueConst val, int *sign_bit,
                                   uint64_t *words, size_t capacity)
{
    const JSBigInt *p;
    js_limb_t v, carry;
    JSBigIntBuf buf;
    size_t i, n;

    if (JS_VALUE_GET_TAG(val) == JS_TAG_SHORT_BIG_INT) {
        p = js_bigint_set_short(&buf, val);
    } else {
        p = JS_VALUE_GET_PTR(val);
    }
    *sign_bit = js_bigint_sign(p);
    carry = *sign_bit;
    n = 0;
    for (i = 0; i < p->len; i++) {
        v = p->tab[i];
        if (*sign_bit) {
            v = ~v + carry;
            carry &= (v == 0);
        }
        // the size of the magnitude, *not* the number of words stored
        if (v != 0)
            n = i/2 + 1;
        if (i/2 >= capacity)
            continue;
        if (i % 2 == 0) {
            words[i/2] = v;
        } else {
            words[i/2] |= (uint64_t)v << 32;
        }
    }
    return n;
}

static napi_status js_napi_get_value_bigint(napi_env env, napi_value value,
                                            int64_t *result, bool *lossless,
                                            bool is_unsigned)
{
    if (!env || !value || !result || !lossless)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    JSValue v;

    if (!JS_IsBigInt(value->v))
        return js_napi_err(env, napi_bigint_expected);
    if (JS_ToBigInt64(ctx, result, value->v))
        return js_napi_err(env, napi_pending_exception);
    if (is_unsigned) {
        v = JS_NewBigUint64(ctx, *result);
    } else {
        v = JS_NewBigInt64(ctx, *result);
    }
    if (JS_IsException(v))
        return js_napi_err(env, napi_pending_exception);
    *lossless = js_strict_eq(ctx, v, value->v);
    JS_FreeValue(ctx, v);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_value_bigint_int64(napi_env env, napi_value value,
                                        int64_t *result, bool *lossless)
{
    return js_napi_get_value_bigint(env, value, result, lossless,
                                    /*is_unsigned*/false);
}

NAPI_EXTERN
napi_status napi_get_value_bigint_uint64(napi_env env, napi_value value,
                                         uint64_t *result, bool *lossless)
{
    return js_napi_get_value_bigint(env, value, (int64_t *)result, lossless,
                                    /*is_unsigned*/true);
}

NAPI_EXTERN
napi_status napi_get_value_bigint_words(napi_env env, napi_value value,
                                        int *sign_bit, size_t *word_count,
                                        uint64_t *words)
{
    if (!env || !value || !word_count)
        return js_napi_err(env, napi_invalid_arg);
    int sign;

    if (!JS_IsBigInt(value->v))
        return js_napi_err(env, napi_bigint_expected);
    // without |sign_bit| and |words| the caller only wants the word count
    if (!sign_bit != !words)
        return js_napi_err(env, napi_invalid_arg);
    *word_count = js_napi_bigint_words(value->v, &sign, words,
                                       words ? *word_count : 0);
    if (sign_bit)
        *sign_bit = sign;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_type_tag_object(napi_env env, napi_value value,
                                 const napi_type_tag *type_tag)
{
    if (!env || !value || !type_tag)
        return js_napi_err(env, napi_invalid_arg);
    JSContext *ctx = env->ctx;
    uint64_t words[2];
    JSAtom atom;
    JSValue tag;

    if (!JS_IsObject(value->v))
        return js_napi_err(env, napi_object_expected);
    atom = js_napi_private_atom(ctx, &ctx->rt->napi_tag_atom);
    if (atom == JS_ATOM_NULL)
        return js_napi_err(env, napi_pending_exception);
    if (js_napi_get_private(value->v, atom))
        return js_napi_err(env, napi_invalid_arg);
    words[0] = type_tag->lower;
    words[1] = type_tag->upper;
    tag = js_napi_new_bigint(ctx, /*sign_bit*/0, countof(words), words);
    if (JS_IsException(tag))
        return js_napi_err(env, napi_pending_exception);
    if (js_napi_set_private(ctx, value->v, atom, tag))
        return js_napi_err(env, napi_pending_exception);
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_check_object_type_tag(napi_env env, napi_value value,
                                       const napi_type_tag *type_tag,
                                       bool *result)
{
    if (!env || !value || !type_tag || !result)
        return js_napi_err(env, napi_invalid_arg);
    JSRuntime *rt = env->ctx->rt;
    uint64_t words[2];
    JSValue *ptag;
    size_t n;
    int sign;

    if (!JS_IsObject(value->v))
        return js_napi_err(env, napi_object_expected);
    *result = false;
    ptag = js_napi_get_private(value->v, rt->napi_tag_atom);
    if (ptag) {
        words[0] = 0;
        words[1] = 0;
        n = js_napi_bigint_words(*ptag, &sign, words, countof(words));
        *result = (n <= countof(words) &&
                   words[0] == type_tag->lower &&
                   words[1] == type_tag->upper);
    }
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_set_instance_data(napi_env env, void *data,
                                   napi_finalize finalize_cb,
                                   void *finalize_hint)
{
    if (!env)
        return js_napi_err(env, napi_invalid_arg);
    // like in node, the old data is *not* finalized
    env->data = data;
    env->finalize_cb = finalize_cb;
    env->finalize_hint = finalize_hint;
    return js_napi_err(env, napi_ok);
}

NAPI_EXTERN
napi_status napi_get_instance_data(napi_env env, void **data)
{
    if (!env || !data)
        return js_napi_err(env, napi_invalid_arg);
    *data = env->data;
    return js_napi_err(env, napi_ok);
}

JSValue JS_NewNapiAddon(JSContext *ctx, JSNapiInitFunc *init)
{
    napi_value exports, result;
    NapiHandleScope scope;
    napi_env env;
    JSValue val;

    env = js_napi_new_env(ctx);
    if (!env)
        return JS_EXCEPTION;
    val = JS_EXCEPTION;
    js_napi_open_handle_scope(ctx, &scope);
    if (napi_ok == napi_create_object(env, &exports)) {
        result = init(env, exports); // exports or a new value
        if (!result)
            result = exports;
        if (!JS_HasException(ctx))
            val = js_dup(result->v);
    }
    js_napi_close_handle_scope(ctx, &scope);
    return val;
}

#else // QJS_ENABLE_NAPI

JSValue JS_NewNapiAddon(JSContext *ctx, JSNapiInitFunc *init)
{
    return JS_ThrowTypeError(ctx, "Node-API is not supported");
}

#endif // QJS_ENABLE_NAPI

#undef malloc
#undef free
#undef realloc
