/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
/* 'name' is freed */
static JSModuleDef *js_new_module_def(JSContext *ctx, JSAtom name)
{
    JSModuleDef *m;
    m = js_mallocz(ctx, sizeof(*m));
    if (!m) {
        JS_FreeAtom(ctx, name);
        return NULL;
    }
    JS_REF_COUNT(m) = 1;
    m->module_name = name;
    m->module_ns = JS_UNDEFINED;
    m->deferred_ns = JS_UNDEFINED;
    m->source_obj = JS_UNDEFINED;
    m->func_obj = JS_UNDEFINED;
    m->eval_exception = JS_UNDEFINED;
    m->meta_obj = JS_UNDEFINED;
    m->promise = JS_UNDEFINED;
    m->resolving_funcs[0] = JS_UNDEFINED;
    m->resolving_funcs[1] = JS_UNDEFINED;
    m->private_value = JS_UNDEFINED;
    m->attributes = JS_UNDEFINED;
    list_add_tail(&m->link, &ctx->loaded_modules);
    return m;
}

static void js_mark_module_def(JSRuntime *rt, JSModuleDef *m,
                               JS_MarkFunc *mark_func)
{
    int i;

    for(i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        JS_MarkValue(rt, rme->attributes, mark_func);
        if (rme->module)
            JS_MarkValue(rt, JS_MKPTR(JS_TAG_MODULE, rme->module), mark_func);
    }

    for(i = 0; i < m->export_entries_count; i++) {
        JSExportEntry *me = &m->export_entries[i];
        if (me->export_type == JS_EXPORT_TYPE_LOCAL &&
            me->u.local.var_ref) {
            mark_func(rt, &me->u.local.var_ref->header);
        }
    }

    JS_MarkValue(rt, m->module_ns, mark_func);
    JS_MarkValue(rt, m->deferred_ns, mark_func);
    JS_MarkValue(rt, m->source_obj, mark_func);
    JS_MarkValue(rt, m->func_obj, mark_func);
    JS_MarkValue(rt, m->eval_exception, mark_func);
    JS_MarkValue(rt, m->meta_obj, mark_func);
    JS_MarkValue(rt, m->promise, mark_func);
    JS_MarkValue(rt, m->resolving_funcs[0], mark_func);
    JS_MarkValue(rt, m->resolving_funcs[1], mark_func);
    JS_MarkValue(rt, m->private_value, mark_func);
    JS_MarkValue(rt, m->attributes, mark_func);
}

static void js_free_module_def(JSContext *ctx, JSModuleDef *m)
{
    js_free_module_def_rt(ctx->rt, m);
}

static void js_free_module_def_rt(JSRuntime *rt, JSModuleDef *m)
{
    bool forgotten = m->forgotten;
    int i;

    JS_FreeAtomRT(rt, m->module_name);

    for(i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        JS_FreeAtomRT(rt, rme->module_name);
        JS_FreeValueRT(rt, rme->attributes);
        if (rme->module)
            JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_MODULE, rme->module));
    }
    js_free_rt(rt, m->req_module_entries);

    for(i = 0; i < m->export_entries_count; i++) {
        JSExportEntry *me = &m->export_entries[i];
        if (me->export_type == JS_EXPORT_TYPE_LOCAL)
            free_var_ref(rt, me->u.local.var_ref);
        JS_FreeAtomRT(rt, me->export_name);
        JS_FreeAtomRT(rt, me->local_name);
    }
    js_free_rt(rt, m->export_entries);

    js_free_rt(rt, m->star_export_entries);

    for(i = 0; i < m->import_entries_count; i++) {
        JSImportEntry *mi = &m->import_entries[i];
        JS_FreeAtomRT(rt, mi->import_name);
    }
    js_free_rt(rt, m->import_entries);
    js_free_rt(rt, m->async_parent_modules);

    JS_FreeValueRT(rt, m->module_ns);
    JS_FreeValueRT(rt, m->deferred_ns);
    JS_FreeValueRT(rt, m->source_obj);
    JS_FreeValueRT(rt, m->func_obj);
    JS_FreeValueRT(rt, m->eval_exception);
    JS_FreeValueRT(rt, m->meta_obj);
    JS_FreeValueRT(rt, m->promise);
    JS_FreeValueRT(rt, m->resolving_funcs[0]);
    JS_FreeValueRT(rt, m->resolving_funcs[1]);
    JS_FreeValueRT(rt, m->private_value);
    JS_FreeValueRT(rt, m->attributes);
    list_del(&m->link);
    // JS_TAG_MODULE values hold references to the definition and can
    // outlive it: the reactions attached to the evaluation promise of a
    // module with a pending top-level await are only freed with the
    // runtime, after the context and its module list. Drop the reference
    // of the list; the memory goes with the last one. Until then leave
    // nothing dangling behind.
    memset(m, 0, sizeof(*m));
    if (forgotten) {
        /* freed as any GC object, see free_object() */
        m->forgotten = true;
        if (rt->gc_phase == JS_GC_PHASE_REMOVE_CYCLES && JS_REF_COUNT(m) != 0)
            list_add_tail(&m->link, &rt->gc_zero_ref_count_list);
        else
            js_free_rt(rt, m);
    } else if (JS_REF_COUNT_DEC(m) == 0) {
        js_free_rt(rt, m);
    }
}

#ifndef QJS_DISABLE_PARSER

static int add_req_module_entry(JSContext *ctx, JSModuleDef *m,
                                JSAtom module_name, JSValueConst attributes,
                                JSImportPhaseEnum phase)
{
    JSReqModuleEntry *rme;
    int i, eq;

    // skip if already requested with the same attributes and phase
    for(i = 0; i < m->req_module_entries_count; i++) {
        rme = &m->req_module_entries[i];
        if (rme->module_name == module_name && rme->phase == phase) {
            eq = js_module_attributes_equal(ctx, rme->attributes, attributes);
            if (eq < 0)
                return -1;
            if (eq)
                return i;
        }
    }

    if (js_resize_array(ctx, (void **)&m->req_module_entries,
                        sizeof(JSReqModuleEntry),
                        &m->req_module_entries_size,
                        m->req_module_entries_count + 1))
        return -1;
    rme = &m->req_module_entries[m->req_module_entries_count++];
    rme->module_name = JS_DupAtom(ctx, module_name);
    rme->module = NULL;
    rme->ts_needed = false;
    rme->attributes = js_dup(attributes);
    rme->phase = phase;
    return i;
}

#endif // QJS_DISABLE_PARSER

/* export * as x from "m" */
static bool is_namespace_export(const JSExportEntry *me)
{
    return me->export_type == JS_EXPORT_TYPE_INDIRECT &&
        me->local_name == JS_ATOM_NAMESPACE;
}

static JSExportEntry *find_export_entry(JSContext *ctx, const JSModuleDef *m,
                                        JSAtom export_name)
{
    JSExportEntry *me;
    int i;
    for(i = 0; i < m->export_entries_count; i++) {
        me = &m->export_entries[i];
        if (me->export_name == export_name)
            return me;
    }
    return NULL;
}

static JSExportEntry *add_export_entry2(JSContext *ctx,
                                        JSParseState *s, JSModuleDef *m,
                                       JSAtom local_name, JSAtom export_name,
                                       JSExportTypeEnum export_type)
{
    JSExportEntry *me;

    if (find_export_entry(ctx, m, export_name)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        if (s) {
            js_parse_error(s, "duplicate exported name '%s'",
                           JS_AtomGetStr(ctx, buf1, sizeof(buf1), export_name));
        } else {
            JS_ThrowSyntaxErrorAtom(ctx, "duplicate exported name '%s'", export_name);
        }
        return NULL;
    }

    if (js_resize_array(ctx, (void **)&m->export_entries,
                        sizeof(JSExportEntry),
                        &m->export_entries_size,
                        m->export_entries_count + 1))
        return NULL;
    me = &m->export_entries[m->export_entries_count++];
    memset(me, 0, sizeof(*me));
    me->local_name = JS_DupAtom(ctx, local_name);
    me->export_name = JS_DupAtom(ctx, export_name);
    me->export_type = export_type;
    return me;
}

#ifndef QJS_DISABLE_PARSER

static JSExportEntry *add_export_entry(JSParseState *s, JSModuleDef *m,
                                       JSAtom local_name, JSAtom export_name,
                                       JSExportTypeEnum export_type)
{
    return add_export_entry2(s->ctx, s, m, local_name, export_name,
                             export_type);
}

static int add_star_export_entry(JSContext *ctx, JSModuleDef *m,
                                 int req_module_idx)
{
    JSStarExportEntry *se;

    if (js_resize_array(ctx, (void **)&m->star_export_entries,
                        sizeof(JSStarExportEntry),
                        &m->star_export_entries_size,
                        m->star_export_entries_count + 1))
        return -1;
    se = &m->star_export_entries[m->star_export_entries_count++];
    se->req_module_idx = req_module_idx;
    return 0;
}

#endif // QJS_DISABLE_PARSER

/* create a C module */
/* `name_str` may be pure ASCII or UTF-8 encoded */
JSModuleDef *JS_NewCModule(JSContext *ctx, const char *name_str,
                           JSModuleInitFunc *func)
{
    JSModuleDef *m;
    JSAtom name;
    name = JS_NewAtom(ctx, name_str);
    if (name == JS_ATOM_NULL)
        return NULL;
    m = js_new_module_def(ctx, name);
    if (!m)
        return NULL;
    m->init_func = func;
    return m;
}

/* `export_name` may be pure ASCII or UTF-8 encoded */
int JS_AddModuleExport(JSContext *ctx, JSModuleDef *m, const char *export_name)
{
    JSExportEntry *me;
    JSAtom name;
    name = JS_NewAtom(ctx, export_name);
    if (name == JS_ATOM_NULL)
        return -1;
    me = add_export_entry2(ctx, NULL, m, JS_ATOM_NULL, name,
                           JS_EXPORT_TYPE_LOCAL);
    JS_FreeAtom(ctx, name);
    if (!me)
        return -1;
    else
        return 0;
}

/* `export_name` may be pure ASCII or UTF-8 encoded */
int JS_SetModuleExport(JSContext *ctx, JSModuleDef *m, const char *export_name,
                       JSValue val)
{
    JSExportEntry *me;
    JSAtom name;
    name = JS_NewAtom(ctx, export_name);
    if (name == JS_ATOM_NULL)
        goto fail;
    me = find_export_entry(ctx, m, name);
    JS_FreeAtom(ctx, name);
    if (!me)
        goto fail;
    set_value(ctx, me->u.local.var_ref->pvalue, val);
    return 0;
 fail:
    JS_FreeValue(ctx, val);
    return -1;
}

void JS_SetModuleLoaderFunc(JSRuntime *rt,
                            JSModuleNormalizeFunc *module_normalize,
                            JSModuleLoaderFunc *module_loader, void *opaque)
{
    rt->module_normalize_has_attr = false;
    rt->normalize_u.module_normalize_func = module_normalize;
    rt->module_loader_has_attr = false;
    rt->u.module_loader_func = module_loader;
    rt->module_check_attrs = NULL;
    rt->module_loader_opaque = opaque;
}

void JS_SetModuleLoaderFunc2(JSRuntime *rt,
                             JSModuleNormalizeFunc *module_normalize,
                             JSModuleLoaderFunc2 *module_loader,
                             JSModuleCheckSupportedImportAttributes *module_check_attrs,
                             void *opaque)
{
    rt->module_normalize_has_attr = false;
    rt->normalize_u.module_normalize_func = module_normalize;
    rt->module_loader_has_attr = true;
    rt->u.module_loader_func2 = module_loader;
    rt->module_check_attrs = module_check_attrs;
    rt->module_loader_opaque = opaque;
}

void JS_SetDynamicImportFunc(JSRuntime *rt, JSDynamicImportFunc *func,
                             void *opaque)
{
    rt->dynamic_import = func;
    rt->dynamic_import_opaque = opaque;
}

void JS_SetModuleNormalizeFunc2(JSRuntime *rt,
                                JSModuleNormalizeFunc2 *module_normalize)
{
    rt->module_normalize_has_attr = true;
    rt->normalize_u.module_normalize_func2 = module_normalize;
}

int JS_SetModulePrivateValue(JSContext *ctx, JSModuleDef *m, JSValue val)
{
    set_value(ctx, &m->private_value, val);
    return 0;
}

JSValue JS_GetModulePrivateValue(JSContext *ctx, JSModuleDef *m)
{
    return js_dup(m->private_value);
}

static char *js_default_module_normalize_name(JSContext *ctx,
                                              const char *base_name,
                                              const char *name);

/* the default normalizer, for a normalizer that builds on it */
char *JS_DefaultModuleNormalize(JSContext *ctx, const char *base_name,
                                const char *name)
{
    return js_default_module_normalize_name(ctx, base_name, name);
}

/* default module filename normalizer */
static char *js_default_module_normalize_name(JSContext *ctx,
                                              const char *base_name,
                                              const char *name)
{
    char *filename, *p;
    const char *r;
    int cap;
    int len;

    if (name[0] != '.') {
        /* if no initial dot, the module name is not modified */
        return js_strdup(ctx, name);
    }

    r = strrchr(base_name, '/');
    if (r)
        len = r - base_name;
    else
        len = 0;

    cap = len + strlen(name) + 1 + 1;
    filename = js_malloc(ctx, cap);
    if (!filename)
        return NULL;
    memcpy(filename, base_name, len);
    filename[len] = '\0';

    /* we only normalize the leading '..' or '.' */
    r = name;
    for(;;) {
        if (r[0] == '.' && r[1] == '/') {
            r += 2;
        } else if (r[0] == '.' && r[1] == '.' && r[2] == '/') {
            /* remove the last path element of filename, except if "."
               or ".." */
            if (filename[0] == '\0')
                break;
            p = strrchr(filename, '/');
            if (!p)
                p = filename;
            else
                p++;
            if (!strcmp(p, ".") || !strcmp(p, ".."))
                break;
            if (p > filename)
                p--;
            *p = '\0';
            r += 3;
        } else {
            break;
        }
    }
    if (filename[0] != '\0')
        js__pstrcat(filename, cap, "/");
    js__pstrcat(filename, cap, r);
    //    printf("normalize: %s %s -> %s\n", base_name, name, filename);
    return filename;
}

// 1 if the attributes have the same keys and values, 0 if not,
// -1 on exception. Undefined is the empty set.
static int js_module_attributes_equal(JSContext *ctx, JSValueConst attr1,
                                      JSValueConst attr2)
{
    JSPropertyEnum *tab = NULL;
    uint32_t len = 0, len2 = 0, i;
    JSValue v1, v2;
    JSAtom a1, a2;
    int res;

    if (JS_IsObject(attr1)) {
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, attr1,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
            return -1;
    }
    if (JS_IsObject(attr2)) {
        JSPropertyEnum *tab2 = NULL;
        if (JS_GetOwnPropertyNames(ctx, &tab2, &len2, attr2,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            res = -1;
            goto done;
        }
        js_free_prop_enum(ctx, tab2, len2);
    }
    res = 0;
    if (len != len2)
        goto done;
    for (i = 0; i < len; i++) {
        v1 = JS_GetProperty(ctx, attr1, tab[i].atom);
        if (JS_IsException(v1)) {
            res = -1;
            goto done;
        }
        v2 = JS_GetProperty(ctx, attr2, tab[i].atom);
        if (JS_IsException(v2)) {
            JS_FreeValue(ctx, v1);
            res = -1;
            goto done;
        }
        if (JS_IsUndefined(v2)) {
            // undefined means absent
            JS_FreeValue(ctx, v1);
            goto done;
        }
        a1 = JS_ValueToAtom(ctx, v1);
        a2 = JS_ValueToAtom(ctx, v2);
        JS_FreeValue(ctx, v1);
        JS_FreeValue(ctx, v2);
        if (a1 == JS_ATOM_NULL || a2 == JS_ATOM_NULL) {
            JS_FreeAtom(ctx, a1);
            JS_FreeAtom(ctx, a2);
            res = -1;
            goto done;
        }
        res = (a1 == a2);
        JS_FreeAtom(ctx, a1);
        JS_FreeAtom(ctx, a2);
        if (!res)
            goto done;
    }
    res = 1;
done:
    js_free_prop_enum(ctx, tab, len);
    return res;
}

static JSModuleDef *js_find_loaded_module(JSContext *ctx, JSAtom name,
                                          JSValueConst attributes)
{
    struct list_head *el;
    JSModuleDef *m;
    int eq;

    /* first look at the loaded modules */
    list_for_each(el, &ctx->loaded_modules) {
        m = list_entry(el, JSModuleDef, link);
        if (m->module_name == name && !m->forgotten) {
            eq = js_module_attributes_equal(ctx, m->attributes, attributes);
            if (eq < 0)
                return NULL; /* exception */
            if (eq)
                return m;
        }
    }
    return NULL;
}

static JSModuleDef *js_find_loaded_module_by_name(JSContext *ctx, JSAtom name)
{
    struct list_head *el;
    JSModuleDef *m;

    list_for_each(el, &ctx->loaded_modules) {
        m = list_entry(el, JSModuleDef, link);
        if (m->module_name == name)
            return m;
    }
    return NULL;
}

/* return NULL in case of exception (e.g. module could not be loaded) */
/* `base_cname` and `cname1` may be pure ASCII or UTF-8 encoded */
static JSModuleDef *js_host_resolve_imported_module(JSContext *ctx,
                                                    const char *base_cname,
                                                    const char *cname1,
                                                    JSValueConst attributes)
{
    JSRuntime *rt = ctx->rt;
    JSModuleDef *m;
    char *cname;
    JSAtom module_name;

    if (!rt->normalize_u.module_normalize_func && !rt->normalize_u.module_normalize_func2) {
        cname = js_default_module_normalize_name(ctx, base_cname, cname1);
    } else if (rt->module_normalize_has_attr) {
        cname = rt->normalize_u.module_normalize_func2(ctx, base_cname, cname1,
                                                       attributes,
                                                       rt->module_loader_opaque);
    } else {
        cname = rt->normalize_u.module_normalize_func(ctx, base_cname, cname1,
                                                      rt->module_loader_opaque);
    }
    if (!cname)
        return NULL;

    module_name = JS_NewAtom(ctx, cname);
    if (module_name == JS_ATOM_NULL) {
        js_free(ctx, cname);
        return NULL;
    }

    /* first look at the loaded modules */
    m = js_find_loaded_module(ctx, module_name, attributes);
    if (m) {
        js_free(ctx, cname);
        JS_FreeAtom(ctx, module_name);
        return m;
    }
    if (JS_HasException(ctx)) {
        js_free(ctx, cname);
        JS_FreeAtom(ctx, module_name);
        return NULL;
    }

    JS_FreeAtom(ctx, module_name);

    /* load the module */
    if (!rt->u.module_loader_func) {
        /* XXX: use a syntax error ? */
        // XXX: update JS_DetectModule when you change this
        JS_ThrowReferenceError(ctx, "could not load module '%s'",
                               cname);
        js_free(ctx, cname);
        return NULL;
    }

    if (rt->module_loader_has_attr) {
        m = rt->u.module_loader_func2(ctx, cname, rt->module_loader_opaque, attributes);
    } else {
        m = rt->u.module_loader_func(ctx, cname, rt->module_loader_opaque);
    }
    // a text module and a JS module can have the same name, see
    // js_find_loaded_module()
    if (m && JS_IsObject(attributes) && JS_IsUndefined(m->attributes))
        m->attributes = js_dup(attributes);
    js_free(ctx, cname);
    return m;
}

static JSModuleDef *js_host_resolve_imported_module_atom(JSContext *ctx,
                                                         JSAtom base_module_name,
                                                         JSAtom module_name1,
                                                         JSValueConst attributes)
{
    const char *base_cname, *cname;
    JSModuleDef *m;

    base_cname = JS_AtomToCString(ctx, base_module_name);
    if (!base_cname)
        return NULL;
    cname = JS_AtomToCString(ctx, module_name1);
    if (!cname) {
        JS_FreeCString(ctx, base_cname);
        return NULL;
    }
    m = js_host_resolve_imported_module(ctx, base_cname, cname, attributes);
    JS_FreeCString(ctx, base_cname);
    JS_FreeCString(ctx, cname);
    return m;
}

typedef struct JSResolveEntry {
    JSModuleDef *module;
    JSAtom name;
} JSResolveEntry;

typedef struct JSResolveState {
    JSResolveEntry *array;
    int size;
    int count;
} JSResolveState;

static int find_resolve_entry(JSResolveState *s,
                              JSModuleDef *m, JSAtom name)
{
    int i;
    for(i = 0; i < s->count; i++) {
        JSResolveEntry *re = &s->array[i];
        if (re->module == m && re->name == name)
            return i;
    }
    return -1;
}

static int add_resolve_entry(JSContext *ctx, JSResolveState *s,
                             JSModuleDef *m, JSAtom name)
{
    JSResolveEntry *re;

    if (js_resize_array(ctx, (void **)&s->array,
                        sizeof(JSResolveEntry),
                        &s->size, s->count + 1))
        return -1;
    re = &s->array[s->count++];
    re->module = m;
    re->name = JS_DupAtom(ctx, name);
    return 0;
}

typedef enum JSResolveResultEnum {
    JS_RESOLVE_RES_EXCEPTION = -1, /* memory alloc error */
    JS_RESOLVE_RES_FOUND = 0,
    JS_RESOLVE_RES_NOT_FOUND,
    JS_RESOLVE_RES_CIRCULAR,
    JS_RESOLVE_RES_AMBIGUOUS,
} JSResolveResultEnum;

static JSResolveResultEnum js_resolve_export1(JSContext *ctx,
                                              JSModuleDef **pmodule,
                                              JSExportEntry **pme,
                                              JSModuleDef *m,
                                              JSAtom export_name,
                                              JSResolveState *s);

/* The binding behind a resolved export: a variable of the module *pm, or its
   namespace, in which case the result is negative. A local export can be an import,
   `import * as ns from "x"; export { ns }`. */
static int js_export_target(JSContext *ctx, JSModuleDef **pm, JSExportEntry *me)
{
    JSResolveState s = { 0 };
    JSModuleDef *m = *pm;
    int i, ret = -1;

    for (;;) {
        JSImportEntry *mi = NULL;

        if (me->export_type == JS_EXPORT_TYPE_INDIRECT) {
            m = m->req_module_entries[me->u.req_module_idx].module;
            break;
        }
        for (i = 0; i < m->import_entries_count; i++) {
            if (m->import_entries[i].var_idx == me->u.local.var_idx)
                mi = &m->import_entries[i];
        }
        ret = me->u.local.var_idx;
        if (!mi)
            break;
        if (mi->import_name == JS_ATOM_NAMESPACE) {
            /* each phase has its own object */
            ret = -1 - m->req_module_entries[mi->req_module_idx].phase;
            m = m->req_module_entries[mi->req_module_idx].module;
            break;
        }
        {
            JSModuleDef *m1 = m->req_module_entries[mi->req_module_idx].module, *res_m;
            JSExportEntry *res_me;
            if (js_resolve_export1(ctx, &res_m, &res_me, m1, mi->import_name, &s) != JS_RESOLVE_RES_FOUND)
                break;
            m = res_m;
            me = res_me;
        }
    }
    for (i = 0; i < s.count; i++)
        JS_FreeAtom(ctx, s.array[i].name);
    js_free(ctx, s.array);
    *pm = m;
    return ret;
}

static JSResolveResultEnum js_resolve_export1(JSContext *ctx,
                                              JSModuleDef **pmodule,
                                              JSExportEntry **pme,
                                              JSModuleDef *m,
                                              JSAtom export_name,
                                              JSResolveState *s)
{
    JSExportEntry *me;

    *pmodule = NULL;
    *pme = NULL;
    if (find_resolve_entry(s, m, export_name) >= 0)
        return JS_RESOLVE_RES_CIRCULAR;
    if (add_resolve_entry(ctx, s, m, export_name) < 0)
        return JS_RESOLVE_RES_EXCEPTION;
    me = find_export_entry(ctx, m, export_name);
    if (me) {
        if (me->export_type == JS_EXPORT_TYPE_LOCAL) {
            /* local export */
            *pmodule = m;
            *pme = me;
            return JS_RESOLVE_RES_FOUND;
        } else {
            /* indirect export */
            JSModuleDef *m1;
            m1 = m->req_module_entries[me->u.req_module_idx].module;
            if (is_namespace_export(me)) {
                /* export ns from */
                *pmodule = m;
                *pme = me;
                return JS_RESOLVE_RES_FOUND;
            } else {
                return js_resolve_export1(ctx, pmodule, pme, m1,
                                          me->local_name, s);
            }
        }
    } else {
        if (export_name != JS_ATOM_default) {
            /* not found in direct or indirect exports: try star exports */
            int i;

            for(i = 0; i < m->star_export_entries_count; i++) {
                JSStarExportEntry *se = &m->star_export_entries[i];
                JSModuleDef *m1, *res_m;
                JSExportEntry *res_me;
                JSResolveResultEnum ret;

                m1 = m->req_module_entries[se->req_module_idx].module;
                ret = js_resolve_export1(ctx, &res_m, &res_me, m1,
                                         export_name, s);
                if (ret == JS_RESOLVE_RES_AMBIGUOUS ||
                    ret == JS_RESOLVE_RES_EXCEPTION) {
                    return ret;
                } else if (ret == JS_RESOLVE_RES_FOUND) {
                    if (*pme != NULL) {
                        JSModuleDef *a = *pmodule, *b = res_m;
                        int va = js_export_target(ctx, &a, *pme);
                        int vb = js_export_target(ctx, &b, res_me);
                        if (a != b || va != vb) {
                            *pmodule = NULL;
                            *pme = NULL;
                            return JS_RESOLVE_RES_AMBIGUOUS;
                        }
                    } else {
                        *pmodule = res_m;
                        *pme = res_me;
                    }
                }
            }
            if (*pme != NULL)
                return JS_RESOLVE_RES_FOUND;
        }
        return JS_RESOLVE_RES_NOT_FOUND;
    }
}

/* If the return value is JS_RESOLVE_RES_FOUND, return the module
  (*pmodule) and the corresponding local export entry
  (*pme). Otherwise return (NULL, NULL) */
static JSResolveResultEnum js_resolve_export(JSContext *ctx,
                                             JSModuleDef **pmodule,
                                             JSExportEntry **pme,
                                             JSModuleDef *m,
                                             JSAtom export_name)
{
    JSResolveState ss, *s = &ss;
    int i;
    JSResolveResultEnum ret;

    s->array = NULL;
    s->size = 0;
    s->count = 0;

    ret = js_resolve_export1(ctx, pmodule, pme, m, export_name, s);

    for(i = 0; i < s->count; i++)
        JS_FreeAtom(ctx, s->array[i].name);
    js_free(ctx, s->array);

    return ret;
}

static JSVarRef *js_get_local_export_var_ref1(JSContext *ctx, JSModuleDef *m,
                                              JSExportEntry *me,
                                              JSResolveState *s)
{
    JSVarRef *var_ref = me->u.local.var_ref;
    int i;

    if (!var_ref) {
        JSObject *p = JS_VALUE_GET_OBJ(m->func_obj);
        var_ref = p->u.func.var_refs[me->u.local.var_idx];
    }
    if (var_ref)
        return var_ref;
    // re-exported import that isn't linked yet; follow the import alias
    for(i = 0; i < m->import_entries_count; i++) {
        JSImportEntry *mi = &m->import_entries[i];
        JSModuleDef *m1, *res_m;
        JSExportEntry *res_me;

        if (mi->var_idx != me->u.local.var_idx)
            continue;
        if (find_resolve_entry(s, m, mi->import_name) >= 0)
            return NULL;
        if (add_resolve_entry(ctx, s, m, mi->import_name) < 0)
            return NULL;
        m1 = m->req_module_entries[mi->req_module_idx].module;
        if (js_resolve_export1(ctx, &res_m, &res_me, m1, mi->import_name, s) ==
                JS_RESOLVE_RES_FOUND &&
            !is_namespace_export(res_me))
            return js_get_local_export_var_ref1(ctx, res_m, res_me, s);
        break;
    }
    return NULL;
}

// follows the import alias if the export isn't linked yet; NULL if
// unresolvable, e.g. a re-export cycle
static JSVarRef *js_get_local_export_var_ref(JSContext *ctx, JSModuleDef *m,
                                             JSExportEntry *me)
{
    JSResolveState ss, *s = &ss;
    JSVarRef *var_ref;
    int i;

    s->array = NULL;
    s->size = 0;
    s->count = 0;
    var_ref = js_get_local_export_var_ref1(ctx, m, me, s);
    for(i = 0; i < s->count; i++)
        JS_FreeAtom(ctx, s->array[i].name);
    js_free(ctx, s->array);
    return var_ref;
}

static void js_resolve_export_throw_error(JSContext *ctx,
                                          JSResolveResultEnum res,
                                          JSModuleDef *m, JSAtom export_name)
{
    char buf1[ATOM_GET_STR_BUF_SIZE];
    char buf2[ATOM_GET_STR_BUF_SIZE];
    switch(res) {
    case JS_RESOLVE_RES_EXCEPTION:
        break;
    default:
    case JS_RESOLVE_RES_NOT_FOUND:
        {
            // the whole path, it does not fit in the buffers above
            const char *name = JS_AtomToCString(ctx, m->module_name);
            if (!name)
                break;
            if (export_name == JS_ATOM_default)
                JS_ThrowSyntaxError(ctx, "Missing 'default' export in module '%s'.", name);
            else
                JS_ThrowSyntaxError(ctx, "Export named '%s' not found in module '%s'.",
                                    JS_AtomGetStr(ctx, buf1, sizeof(buf1), export_name),
                                    name);
            JS_FreeCString(ctx, name);
        }
        break;
    case JS_RESOLVE_RES_CIRCULAR:
        JS_ThrowSyntaxError(ctx, "circular reference when looking for export '%s' in module '%s'",
                            JS_AtomGetStr(ctx, buf1, sizeof(buf1), export_name),
                            JS_AtomGetStr(ctx, buf2, sizeof(buf2), m->module_name));
        break;
    case JS_RESOLVE_RES_AMBIGUOUS:
        JS_ThrowSyntaxError(ctx, "export '%s' in module '%s' is ambiguous",
                            JS_AtomGetStr(ctx, buf1, sizeof(buf1), export_name),
                            JS_AtomGetStr(ctx, buf2, sizeof(buf2), m->module_name));
        break;
    }
}


typedef enum {
    EXPORTED_NAME_AMBIGUOUS,
    EXPORTED_NAME_NORMAL,
    EXPORTED_NAME_NS,
} ExportedNameEntryEnum;

typedef struct ExportedNameEntry {
    JSAtom export_name;
    ExportedNameEntryEnum export_type;
    union {
        JSExportEntry *me; /* using when the list is built */
        JSVarRef *var_ref; /* EXPORTED_NAME_NORMAL */
        JSModuleDef *module; /* for EXPORTED_NAME_NS */
    } u;
} ExportedNameEntry;

typedef struct GetExportNamesState {
    JSModuleDef **modules;
    int modules_size;
    int modules_count;

    ExportedNameEntry *exported_names;
    int exported_names_size;
    int exported_names_count;
} GetExportNamesState;

static int find_exported_name(GetExportNamesState *s, JSAtom name)
{
    int i;
    for(i = 0; i < s->exported_names_count; i++) {
        if (s->exported_names[i].export_name == name)
            return i;
    }
    return -1;
}

static __exception int get_exported_names(JSContext *ctx,
                                          GetExportNamesState *s,
                                          JSModuleDef *m, bool from_star)
{
    ExportedNameEntry *en;
    int i, j;

    /* check circular reference */
    for(i = 0; i < s->modules_count; i++) {
        if (s->modules[i] == m)
            return 0;
    }
    if (js_resize_array(ctx, (void **)&s->modules, sizeof(s->modules[0]),
                        &s->modules_size, s->modules_count + 1))
        return -1;
    s->modules[s->modules_count++] = m;

    for(i = 0; i < m->export_entries_count; i++) {
        JSExportEntry *me = &m->export_entries[i];
        if (from_star && me->export_name == JS_ATOM_default)
            continue;
        j = find_exported_name(s, me->export_name);
        if (j < 0) {
            if (js_resize_array(ctx, (void **)&s->exported_names, sizeof(s->exported_names[0]),
                                &s->exported_names_size,
                                s->exported_names_count + 1))
                return -1;
            en = &s->exported_names[s->exported_names_count++];
            en->export_name = me->export_name;
            /* avoid a second lookup for simple module exports */
            if (from_star || me->export_type != JS_EXPORT_TYPE_LOCAL)
                en->u.me = NULL;
            else
                en->u.me = me;
        } else {
            en = &s->exported_names[j];
            en->u.me = NULL;
        }
    }
    for(i = 0; i < m->star_export_entries_count; i++) {
        JSStarExportEntry *se = &m->star_export_entries[i];
        JSModuleDef *m1;
        m1 = m->req_module_entries[se->req_module_idx].module;
        if (get_exported_names(ctx, s, m1, true))
            return -1;
    }
    return 0;
}

/* Unfortunately, the spec gives a different behavior from GetOwnProperty ! */
static int js_module_ns_has(JSContext *ctx, JSValueConst obj, JSAtom atom)
{
    return (find_own_property1(JS_VALUE_GET_OBJ(obj), atom) != NULL);
}

static const JSClassExoticMethods js_module_ns_exotic_methods = {
    .has_property = js_module_ns_has,
};

static int exported_names_cmp(const void *p1, const void *p2, void *opaque)
{
    JSContext *ctx = opaque;
    const ExportedNameEntry *me1 = p1;
    const ExportedNameEntry *me2 = p2;
    JSValue str1, str2;
    int ret;

    /* XXX: should avoid allocation memory in atom comparison */
    str1 = JS_AtomToString(ctx, me1->export_name);
    str2 = JS_AtomToString(ctx, me2->export_name);
    if (JS_IsException(str1) || JS_IsException(str2)) {
        /* XXX: raise an error ? */
        ret = 0;
    } else {
        ret = js_string_compare(JS_VALUE_GET_STRING(str1),
                                JS_VALUE_GET_STRING(str2));
    }
    JS_FreeValue(ctx, str1);
    JS_FreeValue(ctx, str2);
    return ret;
}

static JSValue js_module_ns_autoinit(JSContext *ctx, JSObject *p, JSAtom atom,
                                     void *opaque)
{
    JSModuleDef *m = opaque;
    return JS_GetModuleNamespace(ctx, m);
}

/* the namespace keeps its module, and with it those that it takes names from */
static void js_module_ns_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSModuleDef *m = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (m)
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_MODULE, m));
}

static void js_module_ns_mark(JSRuntime *rt, JSValueConst val,
                              JS_MarkFunc *mark_func)
{
    JSModuleDef *m = JS_VALUE_GET_OBJ(val)->u.opaque;
    if (m)
        JS_MarkValue(rt, JS_MKPTR(JS_TAG_MODULE, m), mark_func);
}

static JSValue js_build_module_ns(JSContext *ctx, JSModuleDef *m)
{
    JSValue obj;
    JSObject *p;
    GetExportNamesState s_s, *s = &s_s;
    int i, ret;
    JSProperty *pr;

    obj = JS_NewObjectClass(ctx, JS_CLASS_MODULE_NS);
    if (JS_IsException(obj))
        return obj;
    p = JS_VALUE_GET_OBJ(obj);
    JS_REF_COUNT_INC(m);
    p->u.opaque = m;

    memset(s, 0, sizeof(*s));
    ret = get_exported_names(ctx, s, m, false);
    js_free(ctx, s->modules);
    if (ret)
        goto fail;

    /* Resolve the exported names. The ambiguous exports are removed */
    for(i = 0; i < s->exported_names_count; i++) {
        ExportedNameEntry *en = &s->exported_names[i];
        JSResolveResultEnum res;
        JSExportEntry *res_me;
        JSModuleDef *res_m;

        if (en->u.me) {
            res_me = en->u.me; /* fast case: no resolution needed */
            res_m = m;
            res = JS_RESOLVE_RES_FOUND;
        } else {
            res = js_resolve_export(ctx, &res_m, &res_me, m,
                                    en->export_name);
        }
        if (res != JS_RESOLVE_RES_FOUND) {
            if (res != JS_RESOLVE_RES_AMBIGUOUS) {
                // the binding is missing from the target module
                JSExportEntry *me = find_export_entry(ctx, m, en->export_name);
                if (me && me->export_type == JS_EXPORT_TYPE_INDIRECT &&
                    !is_namespace_export(me)) {
                    JSModuleDef *m1 =
                        m->req_module_entries[me->u.req_module_idx].module;
                    js_resolve_export_throw_error(ctx, res, m1, me->local_name);
                } else {
                    js_resolve_export_throw_error(ctx, res, m, en->export_name);
                }
                goto fail;
            }
            en->export_type = EXPORTED_NAME_AMBIGUOUS;
        } else {
            if (is_namespace_export(res_me)) {
                en->export_type = EXPORTED_NAME_NS;
                en->u.module = res_m->req_module_entries[res_me->u.req_module_idx].module;
            } else {
                en->export_type = EXPORTED_NAME_NORMAL;
                // NULL slot means cyclic re-export of an import
                en->u.var_ref = js_get_local_export_var_ref(ctx, res_m, res_me);
            }
        }
    }

    /* sort the exported names */
    rqsort(s->exported_names, s->exported_names_count,
           sizeof(s->exported_names[0]), exported_names_cmp, ctx);

    for(i = 0; i < s->exported_names_count; i++) {
        ExportedNameEntry *en = &s->exported_names[i];
        switch(en->export_type) {
        case EXPORTED_NAME_NORMAL:
            {
                JSVarRef *var_ref = en->u.var_ref;
                if (!var_ref) {
                    js_resolve_export_throw_error(ctx, JS_RESOLVE_RES_CIRCULAR,
                                                  m, en->export_name);
                    goto fail;
                }
                pr = add_property(ctx, p, en->export_name,
                                  JS_PROP_ENUMERABLE | JS_PROP_WRITABLE |
                                  JS_PROP_VARREF);
                if (!pr)
                    goto fail;
                JS_REF_COUNT_INC(var_ref);
                pr->u.var_ref = var_ref;
            }
            break;
        case EXPORTED_NAME_NS:
            /* the exported namespace must be created on demand */
            if (JS_DefineAutoInitProperty(ctx, obj,
                                          en->export_name,
                                          JS_AUTOINIT_ID_MODULE_NS,
                                          en->u.module, JS_PROP_ENUMERABLE | JS_PROP_WRITABLE) < 0)
                goto fail;
            break;
        default:
            break;
        }
    }

    js_free(ctx, s->exported_names);

    JS_DefinePropertyValue(ctx, obj, JS_ATOM_Symbol_toStringTag,
                           JS_AtomToString(ctx, JS_ATOM_Module),
                           0);

    p->extensible = false;
    return obj;
 fail:
    js_free(ctx, s->exported_names);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue JS_GetModuleNamespace(JSContext *ctx, JSModuleDef *m)
{
    if (JS_IsUndefined(m->module_ns)) {
        JSValue val;
        val = js_build_module_ns(ctx, m);
        if (JS_IsException(val))
            return JS_EXCEPTION;
        m->module_ns = val;
    }
    return js_dup(m->module_ns);
}

/* Changes what every importer of a module sees under one exported name. ns is
   the module's namespace object. Takes value; returns false if there is no such
   plain binding. */
bool JS_SetModuleBinding(JSContext *ctx, JSValueConst ns, JSAtom name, JSValue value)
{
    JSProperty *pr;
    JSShapeProperty *prs = NULL;

    if (JS_VALUE_GET_TAG(ns) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(ns)->class_id == JS_CLASS_MODULE_NS)
        prs = find_own_property(&pr, JS_VALUE_GET_OBJ(ns), name);
    if (!prs || (prs->flags & JS_PROP_TMASK) != JS_PROP_VARREF) {
        JS_FreeValue(ctx, value);
        return false;
    }
    set_value(ctx, pr->u.var_ref->pvalue, value);
    return true;
}

JSValue JS_GetEvaluatedModule(JSContext *ctx, const char *name)
{
    struct list_head *el;
    JSValue ret = JS_UNDEFINED;
    JSAtom atom = JS_NewAtom(ctx, name);

    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    list_for_each(el, &ctx->loaded_modules) {
        JSModuleDef *m = list_entry(el, JSModuleDef, link);
        if (m->module_name == atom && !m->forgotten &&
            m->status == JS_MODULE_STATUS_EVALUATED && !m->eval_has_exception) {
            ret = JS_GetModuleNamespace(ctx, m);
            break;
        }
    }
    JS_FreeAtom(ctx, atom);
    return ret;
}

int JS_SetPropertyFlags(JSContext *ctx, JSValueConst obj, JSAtom prop, JSValue val, int flags)
{
    return JS_SetPropertyInternal(ctx, obj, prop, val, flags);
}

JSValue JS_SetGlobalObject(JSContext *ctx, JSValue obj)
{
    JSValue old = ctx->global_obj;
    ctx->global_obj = obj;
    return old;
}

int JS_GetModuleRequestCount(JSModuleDef *m)
{
    return m->req_module_entries_count;
}

JSAtom JS_GetModuleRequest(JSContext *ctx, JSModuleDef *m, int i, JSValue *attributes, int *phase)
{
    JSReqModuleEntry *rme = &m->req_module_entries[i];
    *attributes = js_dup(rme->attributes);
    *phase = rme->phase;
    return JS_DupAtom(ctx, rme->module_name);
}

void JS_SetModuleRequest(JSContext *ctx, JSModuleDef *m, int i, JSModuleDef *target)
{
    js_set_req_module(ctx, &m->req_module_entries[i], target);
    m->resolved = true;
}

bool JS_ModuleHasTLA(JSModuleDef *m)
{
    return m->has_tla;
}

int JS_GetModuleState(JSContext *ctx, JSModuleDef *m, JSValue *error)
{
    *error = m->eval_has_exception ? js_dup(m->eval_exception) : JS_UNDEFINED;
    return m->eval_has_exception ? 4 : m->status >= JS_MODULE_STATUS_EVALUATED ? 3 :
        m->status >= JS_MODULE_STATUS_EVALUATING ? 2 : m->status == JS_MODULE_STATUS_LINKED;
}

void JS_DetachModule(JSContext *ctx, JSModuleDef *m)
{
    list_del(&m->link);
    m->forgotten = true;
    m->resolved = true;
    add_gc_object(ctx->rt, (JSGCObjectHeader *)m, JS_GC_OBJ_TYPE_MODULE);
    JS_FreeValue(ctx, JS_MKPTR(JS_TAG_MODULE, m)); /* that of the list */
}

/* The module leaves the list of the context and becomes a GC object, which
   lives while something still uses it: a module that imports it, its namespace
   or a function that reads its import.meta. */
int JS_ForgetModule(JSContext *ctx, const char *name)
{
    struct list_head *el, *el1, *el2;
    int i, n;
    JSAtom atom = JS_NewAtom(ctx, name);

    if (atom == JS_ATOM_NULL)
        return -1;
    list_for_each_safe(el, el1, &ctx->loaded_modules) {
        JSModuleDef *m = list_entry(el, JSModuleDef, link);
        /* one still being loaded or evaluated stays */
        if (m->module_name != atom || m->status != JS_MODULE_STATUS_EVALUATED)
            continue;
        /* one that failed can still be in the list of a dependency that is
           waiting, and is not needed there */
        list_for_each(el2, &ctx->loaded_modules) {
            JSModuleDef *m1 = list_entry(el2, JSModuleDef, link);
            for(i = n = 0; i < m1->async_parent_modules_count; i++) {
                if (m1->async_parent_modules[i] != m)
                    m1->async_parent_modules[n++] = m1->async_parent_modules[i];
            }
            m1->async_parent_modules_count = n;
        }
        list_del(&m->link);
        m->forgotten = true;
        add_gc_object(ctx->rt, (JSGCObjectHeader *)m, JS_GC_OBJ_TYPE_MODULE);
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_MODULE, m)); /* that of the list */
    }
    JS_FreeAtom(ctx, atom);
    return 0;
}

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
#define module_trace(ctx, ...) \
   do { \
     if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) \
       printf(__VA_ARGS__); \
   } while (0)
#else
#define module_trace(...)
#endif

/* the modules of ECMAScript have no source phase, only those the host gave one
   with JS_SetModuleSource() */
static void js_throw_no_source_phase(JSContext *ctx, JSModuleDef *m)
{
    char buf[ATOM_GET_STR_BUF_SIZE];
    JSValue err;

    JS_ThrowSyntaxError(ctx, "Source phase import object is not defined for module '%s'",
                        JS_AtomGetStr(ctx, buf, sizeof(buf), m->module_name));
    err = JS_GetException(ctx);
    if (JS_IsObject(err) &&
        JS_DefinePropertyValueStr(ctx, err, "code",
                                  JS_NewString(ctx, "ERR_SOURCE_PHASE_NOT_DEFINED"),
                                  JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, err);
        return;
    }
    JS_Throw(ctx, err);
}

int JS_SetModuleSource(JSContext *ctx, JSModuleDef *m, JSValue source)
{
    set_value(ctx, &m->source_obj, source);
    return 0;
}

/* Load all the required modules for module 'm' */
static int js_resolve_module(JSContext *ctx, JSModuleDef *m)
{
    int i;
    JSModuleDef *m1;

    if (m->resolved)
        return 0;
#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        printf("resolving module '%s':\n", JS_AtomGetStr(ctx, buf1, sizeof(buf1), m->module_name));
    }
#endif
    m->resolved = true;
    /* resolve each requested module */
    for(i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        m1 = js_host_resolve_imported_module_atom(ctx, m->module_name,
                                                  rme->module_name,
                                                  rme->attributes);
        if (!m1)
            goto fail;
        js_set_req_module(ctx, rme, m1);
        if (rme->phase == JS_IMPORT_PHASE_SOURCE) {
            /* it is not linked nor evaluated */
            if (JS_IsUndefined(m1->source_obj)) {
                js_throw_no_source_phase(ctx, m1);
                goto fail;
            }
            continue;
        }
        /* already done in js_host_resolve_imported_module() except if
           the module was loaded with JS_EvalBinary() */
        if (js_resolve_module(ctx, m1) < 0)
            goto fail;
    }
    return 0;
 fail:
    // the flag was set early to stop at import cycles
    m->resolved = false;
    return -1;
}

// Modules are marked as resolved before their requested modules are, so
// that import cycles terminate. When resolution then fails, a module in
// such a cycle is left marked as resolved although it requests, directly
// or not, a module that is not: reset those.
//
// 'failed', if not NULL, is a module about to be freed: also remove the
// pointers that other modules recorded to it. They are resolved again
// when they are next needed.
static void js_set_req_module(JSContext *ctx, JSReqModuleEntry *rme,
                              JSModuleDef *m)
{
    JSModuleDef *old = rme->module;
    if (m)
        JS_REF_COUNT_INC(m);
    rme->module = m;
    if (old)
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_MODULE, old));
}

static void js_unresolve_modules(JSContext *ctx, JSModuleDef *failed)
{
    struct list_head *el;
    bool changed;
    int i;

    if (failed)
        failed->resolved = false;
    do {
        changed = false;
        list_for_each(el, &ctx->loaded_modules) {
            JSModuleDef *m = list_entry(el, JSModuleDef, link);
            if (!m->resolved)
                continue;
            for(i = 0; i < m->req_module_entries_count; i++) {
                JSModuleDef *m1 = m->req_module_entries[i].module;
                if (m1 && !m1->resolved) {
                    m->resolved = false;
                    changed = true;
                    break;
                }
            }
        }
    } while (changed);
    if (failed) {
        list_for_each(el, &ctx->loaded_modules) {
            JSModuleDef *m = list_entry(el, JSModuleDef, link);
            for(i = 0; i < m->req_module_entries_count; i++) {
                if (m->req_module_entries[i].module == failed)
                    js_set_req_module(ctx, &m->req_module_entries[i], NULL);
            }
        }
    }
}

static JSVarRef *js_create_module_var(JSContext *ctx, bool is_lexical)
{
    JSVarRef *var_ref;
    var_ref = js_malloc(ctx, sizeof(JSVarRef));
    if (!var_ref)
        return NULL;
    JS_REF_COUNT(var_ref) = 1;
    if (is_lexical)
        var_ref->value = JS_UNINITIALIZED;
    else
        var_ref->value = JS_UNDEFINED;
    var_ref->pvalue = &var_ref->value;
    var_ref->is_detached = true;
    var_ref->is_coro = false;
    add_gc_object(ctx->rt, &var_ref->header, JS_GC_OBJ_TYPE_VAR_REF);
    return var_ref;
}

/* Create the <eval> function associated with the module */
static int js_create_module_bytecode_function(JSContext *ctx, JSModuleDef *m)
{
    JSFunctionBytecode *b;
    int i;
    JSVarRef **var_refs;
    JSValue func_obj, bfunc;
    JSObject *p;

    bfunc = m->func_obj;
    func_obj = JS_NewObjectProtoClass(ctx, ctx->function_proto,
                                      JS_CLASS_BYTECODE_FUNCTION);

    if (JS_IsException(func_obj))
        return -1;
    b = JS_VALUE_GET_PTR(bfunc);

    p = JS_VALUE_GET_OBJ(func_obj);
    p->u.func.function_bytecode = b;
    JS_REF_COUNT_INC(b);
    p->u.func.home_object = NULL;
    p->u.func.var_refs = NULL;
    if (b->closure_var_count) {
        var_refs = js_mallocz(ctx, sizeof(var_refs[0]) * b->closure_var_count);
        if (!var_refs)
            goto fail;
        p->u.func.var_refs = var_refs;

        /* create the global variables. The other variables are
           imported from other modules */
        for(i = 0; i < b->closure_var_count; i++) {
            JSClosureVar *cv = &b->closure_var[i];
            JSVarRef *var_ref;
            if (cv->closure_type == JS_CLOSURE_MODULE_DECL) {
                var_ref = js_create_module_var(ctx, cv->is_lexical);
                if (!var_ref)
                    goto fail;

                module_trace(ctx, "local %d: %p\n", i, (void *)var_ref);

                var_refs[i] = var_ref;
            }
        }
    }
    m->func_obj = func_obj;
    JS_FreeValue(ctx, bfunc);
    return 0;
 fail:
    JS_FreeValue(ctx, func_obj);
    return -1;
}

static JSValue js_get_deferred_namespace(JSContext *ctx, JSModuleDef *m);

/* must be done before js_link_module() because of cyclic references */
static int js_create_module_function(JSContext *ctx, JSModuleDef *m)
{
    bool is_c_module;
    int i;
    JSVarRef *var_ref;

    if (m->func_created)
        return 0;

    is_c_module = (m->init_func != NULL);

    if (is_c_module) {
        /* initialize the exported variables */
        for(i = 0; i < m->export_entries_count; i++) {
            JSExportEntry *me = &m->export_entries[i];
            if (me->export_type == JS_EXPORT_TYPE_LOCAL) {
                var_ref = js_create_module_var(ctx, false);
                if (!var_ref)
                    return -1;
                me->u.local.var_ref = var_ref;
            }
        }
    } else {
        if (js_create_module_bytecode_function(ctx, m))
            return -1;
    }
    m->func_created = true;

    /* do it on the dependencies */

    for(i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        if (rme->phase == JS_IMPORT_PHASE_SOURCE)
            continue;
        if (js_create_module_function(ctx, rme->module) < 0)
            return -1;
    }

    return 0;
}


/* Prepare a module to be executed by resolving all the imported
   variables. */
static int js_inner_module_linking(JSContext *ctx, JSModuleDef *m,
                                   JSModuleDef **pstack_top, int index)
{
    int i;
    JSImportEntry *mi;
    JSModuleDef *m1;
    JSVarRef **var_refs, *var_ref;
    JSObject *p;
    bool is_c_module;
    JSValue ret_val;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        printf("js_inner_module_linking '%s':\n", JS_AtomGetStr(ctx, buf1, sizeof(buf1), m->module_name));
    }
#endif

    if (m->status == JS_MODULE_STATUS_LINKING ||
        m->status == JS_MODULE_STATUS_LINKED ||
        m->status == JS_MODULE_STATUS_EVALUATING ||
        m->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
        m->status == JS_MODULE_STATUS_EVALUATED)
        return index;

    assert(m->status == JS_MODULE_STATUS_UNLINKED);
    m->status = JS_MODULE_STATUS_LINKING;
    m->dfs_index = index;
    m->dfs_ancestor_index = index;
    index++;
    /* push 'm' on stack */
    m->stack_prev = *pstack_top;
    *pstack_top = m;

    for(i = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        m1 = rme->module;
        if (rme->phase == JS_IMPORT_PHASE_SOURCE)
            continue;
        index = js_inner_module_linking(ctx, m1, pstack_top, index);
        if (index < 0)
            goto fail;
        assert(m1->status == JS_MODULE_STATUS_LINKING ||
               m1->status == JS_MODULE_STATUS_LINKED ||
               m1->status == JS_MODULE_STATUS_EVALUATING ||
               m1->status == JS_MODULE_STATUS_EVALUATING_ASYNC ||
               m1->status == JS_MODULE_STATUS_EVALUATED);
        if (m1->status == JS_MODULE_STATUS_LINKING) {
            m->dfs_ancestor_index = min_int(m->dfs_ancestor_index,
                                            m1->dfs_ancestor_index);
        }
    }

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        char buf1[ATOM_GET_STR_BUF_SIZE];
        printf("instantiating module '%s':\n", JS_AtomGetStr(ctx, buf1, sizeof(buf1), m->module_name));
    }
#endif
    /* check the indirect exports */
    for(i = 0; i < m->export_entries_count; i++) {
        JSExportEntry *me = &m->export_entries[i];
        if (me->export_type == JS_EXPORT_TYPE_INDIRECT &&
            !is_namespace_export(me)) {
            JSResolveResultEnum ret;
            JSExportEntry *res_me;
            JSModuleDef *res_m, *m1;
            m1 = m->req_module_entries[me->u.req_module_idx].module;
            ret = js_resolve_export(ctx, &res_m, &res_me, m1, me->local_name);
            if (ret == JS_RESOLVE_RES_NOT_FOUND && m->ts && m1->ts) {
                /* TypeScript re-exports from TypeScript a name that is not
                   exported: a type, which tsc erases from the export list */
                JS_FreeAtom(ctx, me->local_name);
                JS_FreeAtom(ctx, me->export_name);
                m->export_entries[i] = m->export_entries[--m->export_entries_count];
                i--;
                continue;
            }
            if (ret != JS_RESOLVE_RES_FOUND) {
                // the binding is missing from m1, report that one
                js_resolve_export_throw_error(ctx, ret, m1, me->local_name);
                goto fail;
            }
        }
    }

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        printf("exported bindings:\n");
        for(i = 0; i < m->export_entries_count; i++) {
            JSExportEntry *me = &m->export_entries[i];
            printf(" name="); print_atom(ctx, me->export_name);
            printf(" local="); print_atom(ctx, me->local_name);
            printf(" type=%d idx=%d\n", me->export_type, me->u.local.var_idx);
        }
    }
#endif

    is_c_module = (m->init_func != NULL);

    if (!is_c_module) {
        p = JS_VALUE_GET_OBJ(m->func_obj);
        var_refs = p->u.func.var_refs;

        for(i = 0; i < m->import_entries_count; i++) {
            mi = &m->import_entries[i];
#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
            if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
                printf("import var_idx=%d name=", mi->var_idx);
                print_atom(ctx, mi->import_name);
                printf(": ");
            }
#endif
            m1 = m->req_module_entries[mi->req_module_idx].module;
            if (mi->import_name == JS_ATOM_NAMESPACE) {
                JSValue val;
                /* name space import */
                switch (m->req_module_entries[mi->req_module_idx].phase) {
                case JS_IMPORT_PHASE_DEFER:
                    val = js_get_deferred_namespace(ctx, m1);
                    break;
                case JS_IMPORT_PHASE_SOURCE:
                    val = js_dup(m1->source_obj);
                    break;
                default:
                    val = JS_GetModuleNamespace(ctx, m1);
                    break;
                }
                if (JS_IsException(val))
                    goto fail;
                set_value(ctx, &var_refs[mi->var_idx]->value, val);

                module_trace(ctx, "namespace\n");

            } else {
                JSResolveResultEnum ret;
                JSExportEntry *res_me;
                JSModuleDef *res_m;

                ret = js_resolve_export(ctx, &res_m,
                                        &res_me, m1, mi->import_name);
                if (ret == JS_RESOLVE_RES_NOT_FOUND && m->ts && (m1->ts || m->ts_metadata)) {
                    /* TypeScript that imports from TypeScript a name that is
                       not exported: a type, erased from both (tsc erases an
                       import used only as a type, even by `export default`).
                       With emitDecoratorMetadata, the type of a decorated
                       member may name the import of a type from JavaScript
                       too: there it is undefined, and its metadata Object */
                    var_ref = js_create_module_var(ctx, false);
                    if (!var_ref)
                        goto fail;
                    var_refs[mi->var_idx] = var_ref;
                    continue;
                }
                if (ret != JS_RESOLVE_RES_FOUND && mi->ts_dead && !mi->ts_used) {
                    /* a type, named only in code that never runs */
                    var_ref = js_create_module_var(ctx, true);
                    if (!var_ref)
                        goto fail;
                    var_refs[mi->var_idx] = var_ref;
                    continue;
                }
                if (ret != JS_RESOLVE_RES_FOUND) {
                    js_resolve_export_throw_error(ctx, ret, m1, mi->import_name);
                    goto fail;
                }
                if (is_namespace_export(res_me)) {
                    JSValue val;
                    JSModuleDef *m2;
                    /* name space import from */
                    m2 = res_m->req_module_entries[res_me->u.req_module_idx].module;
                    val = JS_GetModuleNamespace(ctx, m2);
                    if (JS_IsException(val))
                        goto fail;
                    var_ref = js_create_module_var(ctx, true);
                    if (!var_ref) {
                        JS_FreeValue(ctx, val);
                        goto fail;
                    }
                    set_value(ctx, &var_ref->value, val);
                    var_refs[mi->var_idx] = var_ref;

                    module_trace(ctx, "namespace from\n");

                } else {
                    // NULL slot means cyclic re-export of an import
                    var_ref = js_get_local_export_var_ref(ctx, res_m, res_me);
                    if (!var_ref) {
                        char buf2[ATOM_GET_STR_BUF_SIZE];
                        char buf3[ATOM_GET_STR_BUF_SIZE];
                        JS_ThrowSyntaxError(ctx,
                            "circular import: binding '%s' is not resolvable in module '%s'",
                            JS_AtomGetStr(ctx, buf2, sizeof(buf2), mi->import_name),
                            JS_AtomGetStr(ctx, buf3, sizeof(buf3), res_m->module_name));
                        goto fail;
                    }
                    JS_REF_COUNT_INC(var_ref);
                    var_refs[mi->var_idx] = var_ref;

                    module_trace(ctx, "local export (var_ref=%p)\n", (void *)var_ref);
                }
            }
        }

        /* keep the exported variables in the module export entries (they
           are used when the eval function is deleted and cannot be
           initialized before in case imports are exported) */
        for(i = 0; i < m->export_entries_count; i++) {
            JSExportEntry *me = &m->export_entries[i];
            if (me->export_type == JS_EXPORT_TYPE_LOCAL) {
                var_ref = var_refs[me->u.local.var_idx];
                JS_REF_COUNT_INC(var_ref);
                me->u.local.var_ref = var_ref;
            }
        }

        /* initialize the global variables */
        ret_val = JS_Call(ctx, m->func_obj, JS_TRUE, 0, NULL);
        if (JS_IsException(ret_val))
            goto fail;
        JS_FreeValue(ctx, ret_val);
    }

    assert(m->dfs_ancestor_index <= m->dfs_index);
    if (m->dfs_index == m->dfs_ancestor_index) {
        for(;;) {
            /* pop m1 from stack */
            m1 = *pstack_top;
            *pstack_top = m1->stack_prev;
            m1->status = JS_MODULE_STATUS_LINKED;
            if (m1 == m)
                break;
        }
    }

#ifdef ENABLE_DUMPS // JS_DUMP_MODULE_RESOLVE
    if (check_dump_flag(ctx->rt, JS_DUMP_MODULE_RESOLVE)) {
        printf("js_inner_module_linking done\n");
    }
#endif
    return index;
 fail:
    return -1;
}

