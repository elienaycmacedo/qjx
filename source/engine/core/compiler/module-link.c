/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
/* Prepare a module to be executed by resolving all the imported
   variables. */
static int js_link_module(JSContext *ctx, JSModuleDef *m)
{
    JSModuleDef *stack_top, *m1;

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        printf("js_link_module '%s':\n", JS_AtomGetStr(ctx, buf1, sizeof(buf1), m->module_name));
    }
#endif
    assert(m->status == JS_MODULE_STATUS_UNLINKED ||
           m->status == JS_MODULE_STATUS_LINKED ||
           m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
           m->status == JS_MODULE_STATUS_EVALUATED);
    stack_top = NULL;
    if (js_inner_module_linking(ctx, m, &stack_top, 0) < 0) {
        while (stack_top != NULL) {
            m1 = stack_top;
            assert(m1->status == JS_MODULE_STATUS_LINKING);
            m1->status = JS_MODULE_STATUS_UNLINKED;
            stack_top = m1->stack_prev;
        }
        return -1;
    }
    assert(stack_top == NULL);
    assert(m->status == JS_MODULE_STATUS_LINKED ||
           m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
           m->status == JS_MODULE_STATUS_EVALUATED);
    return 0;
}

/* return JS_ATOM_NULL if the name cannot be found. Only works with
   not striped bytecode functions. */
static bool js_atom_is_eval_name(JSContext *ctx, JSAtom atom)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    return !strcmp(JS_AtomGetStr(ctx, buf, sizeof(buf), atom), "<input>");
}

JSValueConst JS_SetScriptOwner(JSRuntime *rt, JSValueConst owner)
{
    JSValueConst old = rt->script_owner;
    rt->script_owner = owner;
    return old;
}

void JS_SetScriptHooks(JSRuntime *rt, JSScriptImportFunc *import, JSScriptMetaFunc *meta,
                       void *opaque)
{
    rt->script_import = import;
    rt->script_meta = meta;
    rt->script_opaque = opaque;
}

/* same walk as JS_GetScriptOrModuleName(ctx, 0) */
static JSValueConst js_get_script_owner(JSContext *ctx)
{
    JSStackFrame *sf;

    for(sf = ctx->rt->current_stack_frame; sf; sf = sf->prev_frame) {
        JSObject *p;
        if (JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT)
            break;
        p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (js_class_has_bytecode(p->class_id)) {
            JSFunctionBytecode *b = p->u.func.function_bytecode;
            if (JS_IsObject(b->script_owner) || !js_atom_is_eval_name(ctx, b->filename))
                return safe_const(b->script_owner);
        }
    }
    return safe_const(JS_UNDEFINED);
}

JSAtom JS_GetScriptOrModuleName(JSContext *ctx, int n_stack_levels)
{
    JSStackFrame *sf;
    JSFunctionBytecode *b;
    JSObject *p;
    /* XXX: currently we just use the filename of the englobing
       function. It does not work for eval(). Need to add a
       ScriptOrModule info in JSFunctionBytecode */
    sf = ctx->rt->current_stack_frame;
    if (!sf)
        return JS_ATOM_NULL;
    while (n_stack_levels-- > 0) {
        sf = sf->prev_frame;
        if (!sf)
            return JS_ATOM_NULL;
    }
    for (;;) {
        if (JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT)
            return JS_ATOM_NULL;
        p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (js_class_has_bytecode(p->class_id)) {
            b = p->u.func.function_bytecode;
            /* eval() code belongs to the script that called it */
            if (!sf->prev_frame || !js_atom_is_eval_name(ctx, b->filename))
                return JS_DupAtom(ctx, b->filename);
        } else if (!sf->prev_frame || n_stack_levels == -1) {
            return JS_ATOM_NULL;
        }
        n_stack_levels = -2;
        sf = sf->prev_frame;
    }
}

JSAtom JS_GetModuleName(JSContext *ctx, JSModuleDef *m)
{
    return JS_DupAtom(ctx, m->module_name);
}

JSValue JS_GetImportMeta(JSContext *ctx, JSModuleDef *m)
{
    JSValue obj;
    /* allocate meta_obj only if requested to save memory */
    obj = m->meta_obj;
    if (JS_IsUndefined(obj)) {
        obj = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(obj))
            return JS_EXCEPTION;
        m->meta_obj = obj;
    }
    return js_dup(obj);
}

static JSValue js_import_meta(JSContext *ctx)
{
    JSStackFrame *sf = ctx->rt->current_stack_frame;
    JSAtom filename;
    JSModuleDef *m;

    /* the module may be forgotten, and another one have its name */
    if (sf && JS_VALUE_GET_TAG(sf->cur_func) == JS_TAG_OBJECT) {
        JSObject *p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (js_class_has_bytecode(p->class_id) &&
            p->u.func.function_bytecode->module) {
            JSFunctionBytecode *b = p->u.func.function_bytecode;
            JSValue meta;
            bool first = JS_IsUndefined(b->module->meta_obj);
            meta = JS_GetImportMeta(ctx, b->module);
            if (first && JS_IsObject(b->script_owner) && !JS_IsException(meta) && ctx->rt->script_meta &&
                ctx->rt->script_meta(ctx, safe_const(b->script_owner), meta, ctx->rt->script_opaque) < 0) {
                JS_FreeValue(ctx, meta);
                return JS_EXCEPTION;
            }
            return meta;
        }
    }

    filename = JS_GetScriptOrModuleName(ctx, 0);
    if (filename == JS_ATOM_NULL)
        goto fail;

    /* XXX: inefficient, need to add a module or script pointer in
       JSFunctionBytecode */
    m = js_find_loaded_module_by_name(ctx, filename);
    JS_FreeAtom(ctx, filename);
    if (!m) {
    fail:
        JS_ThrowTypeError(ctx, "import.meta not supported in this context");
        return JS_EXCEPTION;
    }
    return JS_GetImportMeta(ctx, m);
}

static JSValue JS_NewModuleValue(JSContext *ctx, JSModuleDef *m)
{
    return js_dup(JS_MKPTR(JS_TAG_MODULE, m));
}

typedef struct {
    JSModuleDef **tab;
    int count;
    int size;
} ExecModuleList;

static JSValue js_evaluate_module(JSContext *ctx, JSModuleDef *m);
static void js_promise_set_handled(JSContext *ctx, JSValueConst promise);

static JSValue js_load_module_rejected(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv, int magic,
                                       JSValueConst *func_data)
{
    JSValueConst *resolving_funcs = func_data;
    JSValueConst error;
    JSValue ret;

    /* XXX: check if the test is necessary */
    if (argc >= 1)
        error = argv[0];
    else
        error = JS_UNDEFINED;
    ret = JS_Call(ctx, resolving_funcs[1], JS_UNDEFINED, 1, &error);
    JS_FreeValue(ctx, ret);
    return JS_UNDEFINED;
}

static JSValue js_load_module_fulfilled(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv, int magic,
                                        JSValueConst *func_data)
{
    JSValueConst *resolving_funcs = func_data;
    JSModuleDef *m = JS_VALUE_GET_PTR(func_data[2]);
    JSValue ret, ns;

    /* return the module namespace */
    ns = JS_GetModuleNamespace(ctx, m);
    if (JS_IsException(ns)) {
        JSValue err = JS_GetException(ctx);
        js_load_module_rejected(ctx, JS_UNDEFINED, 1, vc(&err), 0, func_data);
        return JS_UNDEFINED;
    }
    ret = JS_Call(ctx, resolving_funcs[0], JS_UNDEFINED, 1, vc(&ns));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, ns);
    return JS_UNDEFINED;
}

static int js_module_list_add(JSContext *ctx, ExecModuleList *list, JSModuleDef *m)
{
    int i;

    for (i = 0; i < list->count; i++) {
        if (list->tab[i] == m)
            return 0;
    }
    if (js_resize_array(ctx, (void **)&list->tab, sizeof(list->tab[0]),
                        &list->size, list->count + 1))
        return -1;
    list->tab[list->count++] = m;
    return 0;
}

/* spec: IsModuleSCCEvaluated */
static bool js_module_scc_evaluated(JSModuleDef *m)
{
    return (m->cycle_root ? m->cycle_root : m)->status == JS_MODULE_STATUS_EVALUATED;
}

/* spec: GatherAsynchronousTransitiveDependencies. The modules seen are those
   with the current visit_id */
static int js_gather_async_deps(JSContext *ctx, JSModuleDef *m, ExecModuleList *list)
{
    int i;

    if (m->visit_id == ctx->rt->module_visit_id)
        return 0;
    m->visit_id = ctx->rt->module_visit_id;
    if (m->status == JS_MODULE_STATUS_EVALUATING || js_module_scc_evaluated(m))
        return 0;
    if (m->has_tla)
        return js_module_list_add(ctx, list, m);
    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    for (i = 0; i < m->req_module_entries_count; i++) {
        if (m->req_module_entries[i].phase != JS_IMPORT_PHASE_SOURCE &&
            js_gather_async_deps(ctx, m->req_module_entries[i].module, list) < 0)
            return -1;
    }
    return 0;
}

/* spec: ReadyForSyncExecution */
static int js_module_ready_for_sync(JSContext *ctx, JSModuleDef *m)
{
    int i, ret;

    if (m->visit_id == ctx->rt->module_visit_id || js_module_scc_evaluated(m))
        return true;
    m->visit_id = ctx->rt->module_visit_id;
    if (m->status != JS_MODULE_STATUS_LINKED || m->has_tla)
        return false;
    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    for (i = 0; i < m->req_module_entries_count; i++) {
        if (m->req_module_entries[i].phase == JS_IMPORT_PHASE_SOURCE)
            continue;
        ret = js_module_ready_for_sync(ctx, m->req_module_entries[i].module);
        if (ret <= 0)
            return ret;
    }
    return true;
}

/* Evaluate the module behind a deferred namespace, if it was not yet, and
   return its namespace */
static JSValue js_deferred_ns_evaluate(JSContext *ctx, JSValueConst obj)
{
    JSModuleDef *m = JS_VALUE_GET_OBJ(obj)->u.opaque;
    JSValue promise, reason;
    char buf[ATOM_GET_STR_BUF_SIZE];
    int ret;

    if (!js_module_scc_evaluated(m)) {
        ctx->rt->module_visit_id++;
        ret = js_module_ready_for_sync(ctx, m);
        if (ret < 0)
            return JS_EXCEPTION;
        if (!ret)
            return JS_ThrowTypeError(ctx, "module '%s' cannot be evaluated synchronously now",
                                     JS_AtomGetStr(ctx, buf, sizeof(buf), m->module_name));
        promise = js_evaluate_module(ctx, m);
        if (JS_IsException(promise))
            return JS_EXCEPTION;
        if (JS_PromiseState(ctx, promise) == JS_PROMISE_REJECTED) {
            js_promise_set_handled(ctx, promise);
            reason = JS_PromiseResult(ctx, promise);
            JS_FreeValue(ctx, promise);
            return JS_Throw(ctx, reason);
        }
        JS_FreeValue(ctx, promise);
    }
    if (m->eval_has_exception)
        return JS_Throw(ctx, js_dup(m->eval_exception));
    return JS_GetModuleNamespace(ctx, m);
}

/* spec: IsSymbolLikeNamespaceKey. These never evaluate the module */
static bool js_deferred_ns_is_symbol(JSContext *ctx, JSAtom prop)
{
    return prop == JS_ATOM_then || JS_AtomGetKind(ctx, prop) != JS_ATOM_KIND_STRING;
}

static int js_deferred_ns_get_own_property(JSContext *ctx, JSPropertyDescriptor *desc,
                                           JSValueConst obj, JSAtom prop)
{
    JSValue ns;
    int ret;

    if (js_deferred_ns_is_symbol(ctx, prop))
        return false;
    ns = js_deferred_ns_evaluate(ctx, obj);
    if (JS_IsException(ns))
        return -1;
    ret = JS_GetOwnPropertyInternal(ctx, desc, JS_VALUE_GET_OBJ(ns), prop);
    JS_FreeValue(ctx, ns);
    return ret;
}

static int js_deferred_ns_get_own_property_names(JSContext *ctx, JSPropertyEnum **ptab,
                                                 uint32_t *plen, JSValueConst obj)
{
    JSValue ns;
    uint32_t i, j;
    int ret;

    ns = js_deferred_ns_evaluate(ctx, obj);
    if (JS_IsException(ns))
        return -1;
    ret = JS_GetOwnPropertyNamesInternal(ctx, ptab, plen, JS_VALUE_GET_OBJ(ns),
                                         JS_GPN_STRING_MASK);
    JS_FreeValue(ctx, ns);
    if (ret < 0)
        return -1;
    for (i = j = 0; i < *plen; i++) {
        if ((*ptab)[i].atom == JS_ATOM_then)
            JS_FreeAtom(ctx, (*ptab)[i].atom);
        else
            (*ptab)[j++] = (*ptab)[i];
    }
    *plen = j;
    return 0;
}

static int js_deferred_ns_delete_property(JSContext *ctx, JSValueConst obj, JSAtom prop)
{
    int ret = js_deferred_ns_get_own_property(ctx, NULL, obj, prop);
    return ret < 0 ? -1 : !ret;
}

static int js_deferred_ns_define_own_property(JSContext *ctx, JSValueConst obj,
                                              JSAtom prop, JSValueConst val,
                                              JSValueConst getter, JSValueConst setter,
                                              int flags)
{
    JSValue ns;
    int ret;

    if (js_deferred_ns_is_symbol(ctx, prop))
        return JS_ThrowTypeErrorOrFalse(ctx, flags, "Attempting to define property on object that is not extensible.");
    ns = js_deferred_ns_evaluate(ctx, obj);
    if (JS_IsException(ns))
        return -1;
    ret = JS_DefineProperty(ctx, ns, prop, val, getter, setter, flags);
    JS_FreeValue(ctx, ns);
    return ret;
}

static int js_deferred_ns_has_property(JSContext *ctx, JSValueConst obj, JSAtom prop)
{
    if (find_own_property1(JS_VALUE_GET_OBJ(obj), prop))
        return true;
    return js_deferred_ns_get_own_property(ctx, NULL, obj, prop);
}

static JSValue js_deferred_ns_get_property(JSContext *ctx, JSValueConst obj, JSAtom prop,
                                           JSValueConst receiver)
{
    JSValue ns, ret;

    if (js_deferred_ns_is_symbol(ctx, prop))
        return JS_UNDEFINED;
    ns = js_deferred_ns_evaluate(ctx, obj);
    if (JS_IsException(ns))
        return JS_EXCEPTION;
    ret = JS_GetProperty(ctx, ns, prop);
    JS_FreeValue(ctx, ns);
    return ret;
}

static int js_deferred_ns_set_property(JSContext *ctx, JSValueConst obj, JSAtom prop,
                                       JSValueConst value, JSValueConst receiver,
                                       int flags)
{
    return JS_ThrowTypeErrorReadOnly(ctx, flags, prop);
}

static const JSClassExoticMethods js_deferred_ns_exotic_methods = {
    .get_own_property = js_deferred_ns_get_own_property,
    .get_own_property_names = js_deferred_ns_get_own_property_names,
    .delete_property = js_deferred_ns_delete_property,
    .define_own_property = js_deferred_ns_define_own_property,
    .has_property = js_deferred_ns_has_property,
    .get_property = js_deferred_ns_get_property,
    .set_property = js_deferred_ns_set_property,
};

static void js_deferred_ns_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSModuleDef *m = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (m)
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_MODULE, m));
}

static JSClassShortDef const js_deferred_ns_class_def[] = {
    { JS_ATOM_Object, js_deferred_ns_finalizer, js_module_ns_mark }, /* JS_CLASS_DEFERRED_NS */
};

static JSValue js_get_deferred_namespace(JSContext *ctx, JSModuleDef *m)
{
    JSRuntime *rt = ctx->rt;
    JSValue obj;
    JSObject *p;

    if (JS_IsUndefined(m->deferred_ns)) {
        if (!JS_IsRegisteredClass(rt, JS_CLASS_DEFERRED_NS)) {
            if (init_class_range(rt, js_deferred_ns_class_def, JS_CLASS_DEFERRED_NS, 1) < 0)
                return JS_EXCEPTION;
            rt->class_array[JS_CLASS_DEFERRED_NS].exotic = &js_deferred_ns_exotic_methods;
        }
        obj = JS_NewObjectProtoClass(ctx, JS_NULL, JS_CLASS_DEFERRED_NS);
        if (JS_IsException(obj))
            return obj;
        p = JS_VALUE_GET_OBJ(obj);
        p->u.opaque = JS_VALUE_GET_PTR(JS_NewModuleValue(ctx, m));
        if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_Symbol_toStringTag,
                                   JS_NewString(ctx, "Deferred Module"),
                                   JS_PROP_NO_EXOTIC) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        p->extensible = false;
        m->deferred_ns = obj;
    }
    return js_dup(m->deferred_ns);
}

static int js_resolve_deferred(JSContext *ctx, JSModuleDef *m, JSValueConst *resolving_funcs)
{
    JSValue ns, ret;

    ns = js_get_deferred_namespace(ctx, m);
    if (JS_IsException(ns))
        return -1;
    ret = JS_Call(ctx, resolving_funcs[0], JS_UNDEFINED, 1, vc(&ns));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, ns);
    return 0;
}

/* one of the asynchronous dependencies is done; func_data[3] is an array with
   the number of those that are not */
static JSValue js_load_deferred_fulfilled(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv, int magic,
                                          JSValueConst *func_data)
{
    JSValue val, err;
    int32_t n;

    val = JS_GetPropertyUint32(ctx, func_data[3], 0);
    n = JS_VALUE_GET_INT(val) - 1;
    if (JS_SetPropertyUint32(ctx, func_data[3], 0, js_int32(n)) < 0)
        return JS_EXCEPTION;
    if (n == 0 && js_resolve_deferred(ctx, JS_VALUE_GET_PTR(func_data[2]), func_data) < 0) {
        err = JS_GetException(ctx);
        js_load_module_rejected(ctx, JS_UNDEFINED, 1, vc(&err), 0, func_data);
        JS_FreeValue(ctx, err);
    }
    return JS_UNDEFINED;
}

/* import.defer(): link the module, and evaluate only what is asynchronous */
static int js_load_deferred(JSContext *ctx, JSModuleDef *m, JSValueConst *resolving_funcs)
{
    ExecModuleList list = { 0 };
    JSValue promise, left, m_obj, ret, funcs[2];
    JSValueConst func_data[4];
    int i, res = -1;

    if (js_create_module_function(ctx, m) < 0 || js_link_module(ctx, m) < 0)
        return -1;
    ctx->rt->module_visit_id++;
    if (js_gather_async_deps(ctx, m, &list) < 0)
        goto done;
    if (list.count == 0) {
        res = js_resolve_deferred(ctx, m, resolving_funcs);
        goto done;
    }
    left = JS_NewArray(ctx);
    if (JS_IsException(left))
        goto done;
    if (JS_SetPropertyUint32(ctx, left, 0, js_int32(list.count)) < 0) {
        JS_FreeValue(ctx, left);
        goto done;
    }
    m_obj = JS_NewModuleValue(ctx, m);
    func_data[0] = resolving_funcs[0];
    func_data[1] = resolving_funcs[1];
    func_data[2] = m_obj;
    func_data[3] = left;
    funcs[0] = JS_NewCFunctionData(ctx, js_load_deferred_fulfilled, 0, 0, 4, func_data);
    funcs[1] = JS_NewCFunctionData(ctx, js_load_module_rejected, 0, 0, 4, func_data);
    JS_FreeValue(ctx, m_obj);
    JS_FreeValue(ctx, left);
    if (JS_IsException(funcs[0]) || JS_IsException(funcs[1]))
        goto done1;
    for (i = 0; i < list.count; i++) {
        promise = js_evaluate_module(ctx, list.tab[i]);
        if (JS_IsException(promise))
            goto done1;
        ret = js_promise_then(ctx, promise, 2, vc(funcs));
        JS_FreeValue(ctx, promise);
        if (JS_IsException(ret))
            goto done1;
        JS_FreeValue(ctx, ret);
    }
    res = 0;
 done1:
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
 done:
    js_free(ctx, list.tab);
    return res;
}

static void JS_LoadModuleInternal(JSContext *ctx, const char *basename,
                                  const char *filename,
                                  JSValueConst *resolving_funcs,
                                  JSValueConst attributes,
                                  JSImportPhaseEnum phase)
{
    JSValue evaluate_promise;
    JSModuleDef *m;
    JSValue ret, err, func_obj, evaluate_resolving_funcs[2];
    JSValueConst func_data[3];

    m = js_host_resolve_imported_module(ctx, basename, filename, attributes);
    if (!m)
        goto fail;

    if (js_resolve_module(ctx, m) < 0) {
        js_free_modules(ctx, JS_FREE_MODULE_NOT_RESOLVED);
        goto fail;
    }

    if (phase == JS_IMPORT_PHASE_DEFER) {
        if (js_load_deferred(ctx, m, resolving_funcs) < 0)
            goto fail;
        return;
    }

    /* Evaluate the module code */
    func_obj = JS_NewModuleValue(ctx, m);
    evaluate_promise = JS_EvalFunction(ctx, func_obj);
    if (JS_IsException(evaluate_promise)) {
    fail:
        err = JS_GetException(ctx);
        ret = JS_Call(ctx, resolving_funcs[1], JS_UNDEFINED, 1, vc(&err));
        JS_FreeValue(ctx, ret); /* XXX: what to do if exception ? */
        JS_FreeValue(ctx, err);
        return;
    }

    func_obj = JS_NewModuleValue(ctx, m);
    func_data[0] = resolving_funcs[0];
    func_data[1] = resolving_funcs[1];
    func_data[2] = func_obj;
    evaluate_resolving_funcs[0] = JS_NewCFunctionData(ctx, js_load_module_fulfilled, 0, 0, 3, func_data);
    evaluate_resolving_funcs[1] = JS_NewCFunctionData(ctx, js_load_module_rejected, 0, 0, 3, func_data);
    JS_FreeValue(ctx, func_obj);
    ret = js_promise_then(ctx, evaluate_promise, 2, vc(evaluate_resolving_funcs));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, evaluate_resolving_funcs[0]);
    JS_FreeValue(ctx, evaluate_resolving_funcs[1]);
    JS_FreeValue(ctx, evaluate_promise);
}

/* Return a promise or an exception in case of memory error. */
JSValue JS_LoadModule(JSContext *ctx, const char *basename,
                      const char *filename, JSValueConst attributes)
{
    JSValue promise, resolving_funcs[2];
    JSImportPhaseEnum phase = ctx->rt->dynamic_import_phase;

    /* only for the module that import() asked for */
    ctx->rt->dynamic_import_phase = JS_IMPORT_PHASE_EVALUATION;
    promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise))
        return JS_EXCEPTION;
    JS_LoadModuleInternal(ctx, basename, filename, vc(resolving_funcs),
                          attributes, phase);
    JS_FreeValue(ctx, resolving_funcs[0]);
    JS_FreeValue(ctx, resolving_funcs[1]);
    return promise;
}

/* A CommonJS module runs while the graph that imports it is being loaded, and
   can ask for a part of that graph: true if `m` can be linked already. */
static int js_module_is_loaded(JSContext *ctx, JSModuleDef *m)
{
    int i, ret;

    if (m->visit_id == ctx->rt->module_visit_id ||
        m->status != JS_MODULE_STATUS_UNLINKED)
        return true;
    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    m->visit_id = ctx->rt->module_visit_id;
    if (!m->resolved)
        return false;
    for (i = 0; i < m->req_module_entries_count; i++) {
        if (!m->req_module_entries[i].module)
            return false;
        if (m->req_module_entries[i].phase == JS_IMPORT_PHASE_SOURCE)
            continue;
        ret = js_module_is_loaded(ctx, m->req_module_entries[i].module);
        if (ret <= 0)
            return ret;
    }
    return true;
}

/* 'm' may be required by a module that is being loaded for it, or for one that
   it needs: find what was not reached yet. The loader is asked again for the
   module that is running, and gives what that one exported so far. */
static int js_finish_loading(JSContext *ctx, JSModuleDef *m)
{
    int i;

    if (m->visit_id == ctx->rt->module_visit_id ||
        m->status != JS_MODULE_STATUS_UNLINKED)
        return 0;
    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    m->visit_id = ctx->rt->module_visit_id;
    for (i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        if (!rme->module) {
            JSModuleDef *m1 = js_host_resolve_imported_module_atom(ctx, m->module_name,
                                                                   rme->module_name,
                                                                   rme->attributes);
            if (!m1)
                return -1;
            js_set_req_module(ctx, rme, m1);
        }
        if (rme->phase == JS_IMPORT_PHASE_SOURCE)
            continue;
        if (js_resolve_module(ctx, rme->module) < 0 ||
            js_finish_loading(ctx, rme->module) < 0) {
            return -1;
        }
    }
    return 0;
}

JSValue JS_GetLoadedImportMeta(JSContext *ctx, const char *name)
{
    JSAtom atom = JS_NewAtom(ctx, name);
    struct list_head *el;
    JSValue ret = JS_UNDEFINED;

    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    list_for_each(el, &ctx->loaded_modules) {
        JSModuleDef *m = list_entry(el, JSModuleDef, link);
        if (m->module_name == atom && !m->forgotten) {
            ret = JS_GetImportMeta(ctx, m);
            break;
        }
    }
    JS_FreeAtom(ctx, atom);
    return ret;
}

JSValue JS_RequireModule(JSContext *ctx, const char *basename,
                         const char *filename, JSValueConst attributes)
{
    JSModuleDef *m;
    JSValue promise, ns, proto;
    JSObject *p;
    int ret;
    bool sync_await;

    m = js_host_resolve_imported_module(ctx, basename, filename, attributes);
    if (!m)
        return JS_EXCEPTION;
    if (js_resolve_module(ctx, m) < 0) {
        js_free_modules(ctx, JS_FREE_MODULE_NOT_RESOLVED);
        return JS_EXCEPTION;
    }
    if (m->status != JS_MODULE_STATUS_EVALUATING) {
        ctx->rt->module_visit_id++;
        ret = js_module_is_loaded(ctx, m);
        if (ret < 0)
            return JS_EXCEPTION;
        ctx->rt->module_visit_id++;
        if (!ret && js_finish_loading(ctx, m) < 0) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return JS_NewObject(ctx);
        }
        sync_await = ctx->rt->module_sync_await;
        ctx->rt->module_sync_await = true;
        promise = JS_EvalFunction(ctx, JS_NewModuleValue(ctx, m));
        ctx->rt->module_sync_await = sync_await;
        if (JS_IsException(promise))
            return JS_EXCEPTION;
        switch (JS_PromiseState(ctx, promise)) {
        case JS_PROMISE_FULFILLED:
            JS_FreeValue(ctx, promise);
            break;
        case JS_PROMISE_REJECTED:
            JS_PromiseMarkAsHandled(ctx, promise);
            ns = JS_PromiseResult(ctx, promise);
            JS_FreeValue(ctx, promise);
            return JS_Throw(ctx, ns);
        default:
            JS_PromiseMarkAsHandled(ctx, promise);
            JS_FreeValue(ctx, promise);
            return JS_UNDEFINED;
        }
    }
    ns = JS_GetModuleNamespace(ctx, m);
    if (JS_IsException(ns))
        return JS_EXCEPTION;
    if (m->ts_export_equals) {
        /* TypeScript's `export = value`, see ts_parse_export_equals() */
        JSValue v = JS_GetProperty(ctx, ns, JS_ATOM_default);
        JS_FreeValue(ctx, ns);
        return v;
    }
    p = JS_VALUE_GET_OBJ(ns);
    if (!p->shape->proto) {
        /* code compiled from ESM to CommonJS asks for this property; the
           namespace itself cannot have one it does not export */
        proto = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(proto) ||
            JS_DefinePropertyValueStr(ctx, proto, "__esModule", JS_TRUE, 0) < 0) {
            JS_FreeValue(ctx, proto);
            JS_FreeValue(ctx, ns);
            return JS_EXCEPTION;
        }
        p->extensible = true;
        ret = JS_SetPrototypeInternal(ctx, ns, proto, true);
        p->extensible = false;
        JS_FreeValue(ctx, proto);
        if (ret < 0) {
            JS_FreeValue(ctx, ns);
            return JS_EXCEPTION;
        }
    }
    return ns;
}

static JSValue js_dynamic_import_job(JSContext *ctx,
                                     int argc, JSValueConst *argv)
{
    JSRuntime *rt = ctx->rt;
    JSValueConst *resolving_funcs = argv;
    JSValueConst basename_val = argv[2];
    JSValueConst specifier = argv[3];
    JSValueConst attributes = argv[4];
    JSValue ret, err, token = JS_UNDEFINED;
    const char *basename = NULL, *filename = NULL;

    if (JS_IsObject(basename_val)) {
        /* code with an owner */
        JSValue val = rt->script_import(ctx, basename_val, specifier,
                                        attributes, rt->script_opaque);
        if (JS_IsException(val))
            goto exception;
        ret = JS_Call(ctx, resolving_funcs[0], JS_UNDEFINED, 1, vc(&val));
        JS_FreeValue(ctx, ret);
        JS_FreeValue(ctx, val);
        return JS_UNDEFINED;
    }
    if (!JS_IsString(basename_val)) {
        JS_ThrowTypeError(ctx, "no function filename for import()");
        goto exception;
    }
    basename = JS_ToCString(ctx, basename_val);
    if (!basename)
        goto exception;
    filename = JS_ToCStringPath(ctx, specifier);
    if (!filename)
        goto exception;
    if (JS_VALUE_GET_INT(argv[5]) == JS_IMPORT_PHASE_SOURCE) {
        JSModuleDef *m = js_host_resolve_imported_module(ctx, basename, filename,
                                                         attributes);
        if (!m)
            goto exception;
        if (JS_IsUndefined(m->source_obj)) {
            js_throw_no_source_phase(ctx, m);
            goto exception;
        }
        ret = JS_Call(ctx, resolving_funcs[0], JS_UNDEFINED, 1, vc(&m->source_obj));
        JS_FreeValue(ctx, ret);
        goto done;
    }
    if (rt->dynamic_import) {
        token = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(token))
            goto exception;
        if (JS_SetProperty(ctx, token, JS_ATOM_resolve,
                           js_dup(resolving_funcs[0])) < 0) {
            goto exception;
        }
        if (JS_SetProperty(ctx, token, JS_ATOM_reject,
                           js_dup(resolving_funcs[1])) < 0) {
            goto exception;
        }
        rt->dynamic_import_phase = JS_VALUE_GET_INT(argv[5]);
        rt->dynamic_import(ctx, basename, filename, token, attributes,
                           rt->dynamic_import_opaque);
        rt->dynamic_import_phase = JS_IMPORT_PHASE_EVALUATION;
    } else {
        // fallback for legacy code
        JS_LoadModuleInternal(ctx, basename, filename, resolving_funcs,
                              attributes, JS_VALUE_GET_INT(argv[5]));
    }
 done:
    JS_FreeCString(ctx, filename);
    JS_FreeCString(ctx, basename);
    return JS_UNDEFINED;
 exception:
    err = JS_GetException(ctx);
    ret = JS_Call(ctx, resolving_funcs[1], JS_UNDEFINED, 1, vc(&err));
    JS_FreeValue(ctx, ret); /* XXX: what to do if exception ? */
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, token);
    JS_FreeCString(ctx, basename);
    JS_FreeCString(ctx, filename);
    return JS_UNDEFINED;
}

static JSValue js_dynamic_import(JSContext *ctx, JSValueConst specifier,
                                 JSValueConst options, int phase)
{
    JSAtom basename;
    JSValueConst script_owner = safe_const(JS_UNDEFINED);
    JSValue promise, resolving_funcs[2], basename_val, err, ret;
    JSValue specifier_str = JS_UNDEFINED, attributes = JS_UNDEFINED;
    JSValue attributes_obj = JS_UNDEFINED;
    JSValue args[6];

    if (ctx->rt->script_import)
        script_owner = js_get_script_owner(ctx);
    basename = JS_IsObject(script_owner) ? JS_ATOM_NULL : JS_GetScriptOrModuleName(ctx, 0);
    if (JS_IsObject(script_owner))
        basename_val = js_dup(script_owner);
    else if (basename == JS_ATOM_NULL)
        basename_val = JS_NULL;
    else
        basename_val = JS_AtomToValue(ctx, basename);
    JS_FreeAtom(ctx, basename);
    if (JS_IsException(basename_val))
        return basename_val;

    promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, basename_val);
        return promise;
    }

    /* the string conversion must occur here */
    specifier_str = JS_ToString(ctx, specifier);
    if (JS_IsException(specifier_str))
        goto exception;

    if (!JS_IsUndefined(options)) {
        if (!JS_IsObject(options)) {
            JS_ThrowTypeError(ctx, "options must be an object");
            goto exception;
        }
        attributes_obj = JS_GetProperty(ctx, options, JS_ATOM_with);
        if (JS_IsException(attributes_obj))
            goto exception;
        if (!JS_IsUndefined(attributes_obj)) {
            JSPropertyEnum *atoms;
            uint32_t atoms_len, i;
            JSValue val;

            if (!JS_IsObject(attributes_obj)) {
                JS_ThrowTypeError(ctx, "options.with must be an object");
                goto exception;
            }
            attributes = JS_NewObjectProto(ctx, JS_NULL);
            if (JS_IsException(attributes))
                goto exception;
            if (JS_GetOwnPropertyNamesInternal(ctx, &atoms, &atoms_len, JS_VALUE_GET_OBJ(attributes_obj),
                                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) {
                goto exception;
            }
            for(i = 0; i < atoms_len; i++) {
                val = JS_GetProperty(ctx, attributes_obj, atoms[i].atom);
                if (JS_IsException(val))
                    goto exception1;
                if (!JS_IsString(val)) {
                    JS_FreeValue(ctx, val);
                    JS_ThrowTypeError(ctx, "module attribute values must be strings");
                    goto exception1;
                }
                if (JS_DefinePropertyValue(ctx, attributes, atoms[i].atom, val,
                                           JS_PROP_C_W_E) < 0) {
                exception1:
                    JS_FreePropertyEnum(ctx, atoms, atoms_len);
                    goto exception;
                }
            }
            JS_FreePropertyEnum(ctx, atoms, atoms_len);
            if (ctx->rt->module_check_attrs &&
                ctx->rt->module_check_attrs(ctx, ctx->rt->module_loader_opaque, attributes) < 0) {
                goto exception;
            }
            JS_FreeValue(ctx, attributes_obj);
            attributes_obj = JS_UNDEFINED;
        }
    }

    args[0] = resolving_funcs[0];
    args[1] = resolving_funcs[1];
    args[2] = basename_val;
    args[3] = specifier_str;
    args[4] = attributes;
    args[5] = js_int32(phase);

    /* cannot run JS_LoadModuleInternal synchronously because it would
       cause an unexpected recursion in js_evaluate_module() */
    JS_EnqueueJob(ctx, js_dynamic_import_job, 6, vc(args));
done:
    JS_FreeValue(ctx, basename_val);
    JS_FreeValue(ctx, resolving_funcs[0]);
    JS_FreeValue(ctx, resolving_funcs[1]);
    JS_FreeValue(ctx, specifier_str);
    JS_FreeValue(ctx, attributes);
    return promise;
 exception:
    JS_FreeValue(ctx, attributes_obj);
    err = JS_GetException(ctx);
    ret = JS_Call(ctx, resolving_funcs[1], JS_UNDEFINED, 1, vc(&err));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, err);
    goto done;
}

static JSValue js_finish_dynamic_import_job(JSContext *ctx,
                                            int argc, JSValueConst *argv)
{
    JSValueConst token = argv[0];
    JSValueConst promise = argv[1];
    JSValueConst exception = argv[2];
    JSValue ret, resolve, reject;

    resolve = JS_GetProperty(ctx, token, JS_ATOM_resolve);
    reject = JS_GetProperty(ctx, token, JS_ATOM_reject);
    if (JS_IsException(promise)) {
        ret = JS_Call(ctx, reject, JS_UNDEFINED, 1, &exception);
    } else {
        ret = JS_PromiseThen(ctx, promise, resolve, reject);
    }
    JS_FreeValue(ctx, resolve);
    JS_FreeValue(ctx, reject);
    return ret;
}

int JS_FinishDynamicImport(JSContext *ctx, JSValue token, JSValue promise,
                           JSValue exception)
{
    JSValue args[3];
    int ret;

    args[0] = token;
    args[1] = promise;
    args[2] = exception;
    ret = JS_EnqueueJob(ctx, js_finish_dynamic_import_job, countof(args),
                        vc(args));
    JS_FreeValue(ctx, token);
    JS_FreeValue(ctx, promise);
    JS_FreeValue(ctx, exception);
    return ret;
}

static void js_set_module_evaluated(JSContext *ctx, JSModuleDef *m)
{
    m->status = JS_MODULE_STATUS_EVALUATED;
    if (!JS_IsUndefined(m->promise)) {
        JSValue ret_val;
        assert(m->cycle_root == m);
        JSValueConst value = JS_UNDEFINED;
        ret_val = JS_Call(ctx, m->resolving_funcs[0], JS_UNDEFINED, 1, &value);
        JS_FreeValue(ctx, ret_val);
    }
}

/* XXX: slow. Could use a linked list instead of ExecModuleList */
static bool find_in_exec_module_list(ExecModuleList *exec_list, JSModuleDef *m)
{
    int i;
    for(i = 0; i < exec_list->count; i++) {
        if (exec_list->tab[i] == m)
            return true;
    }
    return false;
}

static int gather_available_ancestors(JSContext *ctx, JSModuleDef *module,
                                      ExecModuleList *exec_list)
{
    int i;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    for(i = 0; i < module->async_parent_modules_count; i++) {
        JSModuleDef *m = module->async_parent_modules[i];
        if (!find_in_exec_module_list(exec_list, m) &&
            !m->cycle_root->eval_has_exception) {
            assert(m->status == JS_MODULE_STATUS_EVALUATING_ASYNC);
            assert(!m->eval_has_exception);
            assert(m->async_evaluation);
            assert(m->pending_async_dependencies > 0);
            m->pending_async_dependencies--;
            if (m->pending_async_dependencies == 0) {
                if (js_resize_array(ctx, (void **)&exec_list->tab, sizeof(exec_list->tab[0]), &exec_list->size, exec_list->count + 1)) {
                    return -1;
                }
                exec_list->tab[exec_list->count++] = m;
                if (!m->has_tla) {
                    if (gather_available_ancestors(ctx, m, exec_list))
                        return -1;
                }
            }
        }
    }
    return 0;
}

static int exec_module_list_cmp(const void *p1, const void *p2, void *opaque)
{
    JSModuleDef *m1 = *(JSModuleDef **)p1;
    JSModuleDef *m2 = *(JSModuleDef **)p2;
    return (m1->async_evaluation_timestamp > m2->async_evaluation_timestamp) -
        (m1->async_evaluation_timestamp < m2->async_evaluation_timestamp);
}

static int js_execute_async_module(JSContext *ctx, JSModuleDef *m);
static void js_wait_async_module(JSContext *ctx, JSModuleDef *m, JSValue promise);
static int js_execute_sync_module(JSContext *ctx, JSModuleDef *m,
                                  JSValue *pvalue);
static void js_promise_set_handled(JSContext *ctx, JSValueConst promise);

static JSValue js_async_module_execution_rejected(JSContext *ctx, JSValueConst this_val,
                                                  int argc, JSValueConst *argv, int magic,
                                                  JSValueConst *func_data)
{
    JSModuleDef *module = JS_VALUE_GET_PTR(func_data[0]);
    JSValueConst error = argv[0];
    int i;

    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);

    if (module->status == JS_MODULE_STATUS_EVALUATED) {
        assert(module->eval_has_exception);
        return JS_UNDEFINED;
    }

    assert(module->status == JS_MODULE_STATUS_EVALUATING_ASYNC);
    assert(!module->eval_has_exception);
    assert(module->async_evaluation);

    module->eval_has_exception = true;
    module->eval_exception = js_dup(error);
    module->status = JS_MODULE_STATUS_EVALUATED;

    if (!JS_IsUndefined(module->promise)) {
        JSValue ret_val;
        assert(module->cycle_root == module);
        ret_val = JS_Call(ctx, module->resolving_funcs[1], JS_UNDEFINED,
                          1, &error);
        JS_FreeValue(ctx, ret_val);
    }

    for(i = 0; i < module->async_parent_modules_count; i++) {
        JSModuleDef *m = module->async_parent_modules[i];
        JSValue m_obj = JS_NewModuleValue(ctx, m);
        js_async_module_execution_rejected(ctx, JS_UNDEFINED, 1, &error, 0,
                                           vc(&m_obj));
        JS_FreeValue(ctx, m_obj);
    }
    return JS_UNDEFINED;
}

static JSValue js_async_module_execution_fulfilled(JSContext *ctx, JSValueConst this_val,
                                                   int argc, JSValueConst *argv, int magic,
                                                   JSValueConst *func_data)
{
    JSModuleDef *module = JS_VALUE_GET_PTR(func_data[0]);
    ExecModuleList exec_list_s, *exec_list = &exec_list_s;
    int i;

    if (module->status == JS_MODULE_STATUS_EVALUATED) {
        assert(module->eval_has_exception);
        return JS_UNDEFINED;
    }
    assert(module->status == JS_MODULE_STATUS_EVALUATING_ASYNC);
    assert(!module->eval_has_exception);
    assert(module->async_evaluation);
    module->async_evaluation = false;
    js_set_module_evaluated(ctx, module);

    exec_list->tab = NULL;
    exec_list->count = 0;
    exec_list->size = 0;

    if (gather_available_ancestors(ctx, module, exec_list) < 0) {
        js_free(ctx, exec_list->tab);
        return JS_EXCEPTION;
    }

    /* sort by increasing async_evaluation timestamp */
    rqsort(exec_list->tab, exec_list->count, sizeof(exec_list->tab[0]),
           exec_module_list_cmp, NULL);

    for(i = 0; i < exec_list->count; i++) {
        JSModuleDef *m = exec_list->tab[i];
        if (m->status == JS_MODULE_STATUS_EVALUATED) {
            assert(m->eval_has_exception);
        } else if (m->has_tla) {
            js_execute_async_module(ctx, m);
        } else {
            JSValue error;
            if (js_execute_sync_module(ctx, m, &error) < 0) {
                JSValue m_obj = JS_NewModuleValue(ctx, m);
                js_async_module_execution_rejected(ctx, JS_UNDEFINED,
                                                   1, vc(&error),
                                                   0, vc(&m_obj));
                JS_FreeValue(ctx, m_obj);
                JS_FreeValue(ctx, error);
            } else {
                /* nobody has to wait for it any more */
                m->async_evaluation = false;
                js_set_module_evaluated(ctx, m);
            }
        }
    }
    js_free(ctx, exec_list->tab);
    return JS_UNDEFINED;
}

static int js_execute_async_module(JSContext *ctx, JSModuleDef *m)
{
    JSValue promise;

    promise = js_async_function_call(ctx, m->func_obj, JS_UNDEFINED, 0, NULL, 0);
    if (JS_IsException(promise))
        return -1;
    js_wait_async_module(ctx, m, promise);
    return 0;
}

/* consumes 'promise', that of the body of m */
static void js_wait_async_module(JSContext *ctx, JSModuleDef *m, JSValue promise)
{
    JSValue m_obj, resolve_funcs[2], ret_val;

    m_obj = JS_NewModuleValue(ctx, m);
    resolve_funcs[0] = JS_NewCFunctionData(ctx, js_async_module_execution_fulfilled, 0, 0, 1, vc(&m_obj));
    resolve_funcs[1] = JS_NewCFunctionData(ctx, js_async_module_execution_rejected, 1, 0, 1, vc(&m_obj));
    ret_val = js_promise_then(ctx, promise, 2, vc(resolve_funcs));
    JS_FreeValue(ctx, ret_val);
    JS_FreeValue(ctx, m_obj);
    JS_FreeValue(ctx, resolve_funcs[0]);
    JS_FreeValue(ctx, resolve_funcs[1]);
    JS_FreeValue(ctx, promise);
}

/* return < 0 in case of exception. *pvalue contains the exception. */
static int js_execute_sync_module(JSContext *ctx, JSModuleDef *m,
                                  JSValue *pvalue)
{
    if (m->init_func) {
        /* C module init : no asynchronous execution */
        if (m->init_func(ctx, m) < 0)
            goto fail;
    } else {
        JSValue promise;
        JSPromiseStateEnum state;

        promise = js_async_function_call(ctx, m->func_obj, JS_UNDEFINED, 0, NULL, 0);
        if (JS_IsException(promise))
            goto fail;
        state = JS_PromiseState(ctx, promise);
        if (state == JS_PROMISE_FULFILLED) {
            JS_FreeValue(ctx, promise);
        } else if (state == JS_PROMISE_REJECTED) {
            *pvalue = JS_PromiseResult(ctx, promise);
            // rejection is propagated to module's evaluation promise; mark this internal
            // promise as handled so it's not also surfaced as an unhandled rejection
            js_promise_set_handled(ctx, promise);
            JS_FreeValue(ctx, promise);
            return -1;
        } else {
            JS_FreeValue(ctx, promise);
            JS_ThrowTypeError(ctx, "promise is pending");
        fail:
            *pvalue = JS_GetException(ctx);
            return -1;
        }
    }
    *pvalue = JS_UNDEFINED;
    return 0;
}

/* spec: InnerModuleEvaluation. Return (index, JS_UNDEFINED) or (-1,
   exception) */
static int js_inner_module_evaluation(JSContext *ctx, JSModuleDef *m,
                                      int index, JSModuleDef **pstack_top,
                                      JSValue *pvalue)
{
    JSModuleDef *m1;
    ExecModuleList list = { 0 };
    int i, count;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        *pvalue = JS_GetException(ctx);
        return -1;
    }

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        printf("js_inner_module_evaluation '%s':\n", JS_AtomGetStr(ctx, buf1, sizeof(buf1), m->module_name));
    }
#endif

    if (m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
        m->status == JS_MODULE_STATUS_EVALUATED) {
        if (m->eval_has_exception) {
            *pvalue = js_dup(m->eval_exception);
            return -1;
        } else {
            *pvalue = JS_UNDEFINED;
            return index;
        }
    }
    if (m->status == JS_MODULE_STATUS_EVALUATING) {
        *pvalue = JS_UNDEFINED;
        return index;
    }
    assert(m->status == JS_MODULE_STATUS_LINKED);

    m->status = JS_MODULE_STATUS_EVALUATING;
    m->eval_id = ctx->rt->module_eval_id;
    m->dfs_index = index;
    m->dfs_ancestor_index = index;
    m->pending_async_dependencies = 0;
    index++;
    /* push 'm' on stack */
    m->stack_prev = *pstack_top;
    *pstack_top = m;

    /* a deferred module is not evaluated now, only what it needs that is
       asynchronous; without one the list is not needed */
    count = m->req_module_entries_count;
    for(i = 0; i < count; i++) {
        if (m->req_module_entries[i].phase != JS_IMPORT_PHASE_EVALUATION)
            break;
    }
    if (i < count) {
        for(i = 0; i < count; i++) {
            JSReqModuleEntry *rme = &m->req_module_entries[i];
            int ret = 0;
            if (rme->phase == JS_IMPORT_PHASE_DEFER) {
                ctx->rt->module_visit_id++;
                ret = js_gather_async_deps(ctx, rme->module, &list);
            } else if (rme->phase == JS_IMPORT_PHASE_EVALUATION) {
                ret = js_module_list_add(ctx, &list, rme->module);
            }
            if (ret < 0) {
                *pvalue = JS_GetException(ctx);
                goto fail;
            }
        }
        count = list.count;
    }

    for(i = 0; i < count; i++) {
        m1 = list.tab ? list.tab[i] : m->req_module_entries[i].module;
        index = js_inner_module_evaluation(ctx, m1, index, pstack_top, pvalue);
        if (index < 0)
            goto fail;
        assert(m1->status == JS_MODULE_STATUS_EVALUATING ||
               m1->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
               m1->status == JS_MODULE_STATUS_EVALUATED);
        /* a module below us on the C stack, which called require(): it is not
           in our stack, and there is nothing to wait for */
        if (m1->status == JS_MODULE_STATUS_EVALUATING && m1->eval_id != m->eval_id)
            continue;
        if (m1->status == JS_MODULE_STATUS_EVALUATING) {
            m->dfs_ancestor_index = min_int(m->dfs_ancestor_index,
                                            m1->dfs_ancestor_index);
        } else {
            m1 = m1->cycle_root;
            assert(m1->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
                   m1->status == JS_MODULE_STATUS_EVALUATED);
            if (m1->eval_has_exception) {
                *pvalue = js_dup(m1->eval_exception);
                goto fail;
            }
        }
        if (m1->async_evaluation) {
            m->pending_async_dependencies++;
            if (js_resize_array(ctx, (void **)&m1->async_parent_modules, sizeof(m1->async_parent_modules[0]), &m1->async_parent_modules_size, m1->async_parent_modules_count + 1)) {
                *pvalue = JS_GetException(ctx);
                goto fail;
            }
            m1->async_parent_modules[m1->async_parent_modules_count++] = m;
        }
    }
    js_free(ctx, list.tab);

    if (m->pending_async_dependencies > 0) {
        assert(!m->async_evaluation);
        m->async_evaluation = true;
        m->async_evaluation_timestamp =
            ctx->rt->module_async_evaluation_next_timestamp++;
    } else if (m->has_tla) {
        JSValue promise = JS_UNDEFINED;
        assert(!m->async_evaluation);
        if (ctx->rt->module_sync_await) {
            JSPromiseStateEnum state;
            promise = js_async_function_call(ctx, m->func_obj, JS_UNDEFINED, 0, NULL,
                                             JS_CALL_FLAG_SYNC_AWAIT);
            if (JS_IsException(promise)) {
                *pvalue = JS_GetException(ctx);
                return -1;
            }
            state = JS_PromiseState(ctx, promise);
            if (state != JS_PROMISE_PENDING) {
                /* nothing to wait for: as a module without await */
                if (state == JS_PROMISE_REJECTED) {
                    *pvalue = JS_PromiseResult(ctx, promise);
                    js_promise_set_handled(ctx, promise);
                }
                JS_FreeValue(ctx, promise);
                if (state == JS_PROMISE_REJECTED)
                    return -1;
                goto evaluated;
            }
        }
        m->async_evaluation = true;
        m->async_evaluation_timestamp =
            ctx->rt->module_async_evaluation_next_timestamp++;
        if (JS_IsUndefined(promise))
            js_execute_async_module(ctx, m);
        else
            js_wait_async_module(ctx, m, promise);
    } else {
        if (js_execute_sync_module(ctx, m, pvalue) < 0)
            return -1;
    }
 evaluated:

    assert(m->dfs_ancestor_index <= m->dfs_index);
    if (m->dfs_index == m->dfs_ancestor_index) {
        for(;;) {
            /* pop m1 from stack */
            m1 = *pstack_top;
            *pstack_top = m1->stack_prev;
            if (!m1->async_evaluation) {
                m1->status = JS_MODULE_STATUS_EVALUATED;
            } else {
                m1->status = JS_MODULE_STATUS_EVALUATING_ASYNC;
            }
            /* spec bug: cycle_root must be assigned before the test */
            m1->cycle_root = m;
            if (m1 == m)
                break;
        }
    }
    *pvalue = JS_UNDEFINED;
    return index;
 fail:
    js_free(ctx, list.tab);
    return -1;
}

/* Run the <eval> function of the module and of all its requested
   modules. Return a promise or an exception. */
static JSValue js_evaluate_module(JSContext *ctx, JSModuleDef *m)
{
    JSModuleDef *m1, *stack_top;
    JSValue ret_val, result;
    uint32_t eval_id;
    int ret;

    assert(m->status == JS_MODULE_STATUS_LINKED ||
           m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
           m->status == JS_MODULE_STATUS_EVALUATED);
    if (m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
        m->status == JS_MODULE_STATUS_EVALUATED) {
        m = m->cycle_root;
    }
    /* a promise may be created only on the cycle_root of a cycle */
    if (!JS_IsUndefined(m->promise))
        return js_dup(m->promise);
    m->promise = JS_NewPromiseCapability(ctx, m->resolving_funcs);
    if (JS_IsException(m->promise))
        return JS_EXCEPTION;

    stack_top = NULL;
    eval_id = ctx->rt->module_eval_id;
    ctx->rt->module_eval_id = eval_id + 1;
    ret = js_inner_module_evaluation(ctx, m, 0, &stack_top, &result);
    ctx->rt->module_eval_id = eval_id;
    if (ret < 0) {
        while (stack_top != NULL) {
            m1 = stack_top;
            assert(m1->status == JS_MODULE_STATUS_EVALUATING);
            m1->status = JS_MODULE_STATUS_EVALUATED;
            m1->eval_has_exception = true;
            m1->eval_exception = js_dup(result);
            m1->cycle_root = m; /* spec bug: should be present */
            stack_top = m1->stack_prev;
        }
        JS_FreeValue(ctx, result);
        assert(m->status == JS_MODULE_STATUS_EVALUATED);
        assert(m->eval_has_exception);
        ret_val = JS_Call(ctx, m->resolving_funcs[1], JS_UNDEFINED,
                          1, vc(&m->eval_exception));
        JS_FreeValue(ctx, ret_val);
    } else {
        assert(m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
               m->status == JS_MODULE_STATUS_EVALUATED);
        assert(!m->eval_has_exception);
        if (!m->async_evaluation) {
            assert(m->status == JS_MODULE_STATUS_EVALUATED);
            JSValueConst value = JS_UNDEFINED;
            ret_val = JS_Call(ctx, m->resolving_funcs[0], JS_UNDEFINED,
                              1, &value);
            JS_FreeValue(ctx, ret_val);
        }
        assert(stack_top == NULL);
    }
    return js_dup(m->promise);
}

