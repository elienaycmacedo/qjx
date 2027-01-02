/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
void *JS_GetRuntimeOpaque(JSRuntime *rt)
{
    return rt->user_opaque;
}

void JS_SetRuntimeOpaque(JSRuntime *rt, void *opaque)
{
    rt->user_opaque = opaque;
}

int JS_AddRuntimeFinalizer(JSRuntime *rt, JSRuntimeFinalizer *finalizer,
                           void *arg)
{
    JSRuntimeFinalizerState *fs = js_malloc_rt(rt, sizeof(*fs));
    if (!fs)
        return -1;
    fs->next       = rt->finalizers;
    fs->finalizer  = finalizer;
    fs->arg        = arg;
    rt->finalizers = fs;
    return 0;
}

#ifdef QJS_FREERTOS
// pvPortMalloc has no realloc or usable size function so record the size
// in front of the allocation. If the application has enabled
// configUSE_MALLOC_FAILED_HOOK, its hook runs when JS runs out of memory.
typedef union JSPortHeader {
    size_t size;
    max_align_t align;
} JSPortHeader;

static void *js_def_malloc(void *opaque, size_t size)
{
    JSPortHeader *h;

    if (!size)
        return NULL;
    if (size > SIZE_MAX - sizeof(*h))
        return NULL;
    h = pvPortMalloc(sizeof(*h) + size);
    if (!h)
        return NULL;
    h->size = size;
    return &h[1];
}

static void *js_def_calloc(void *opaque, size_t count, size_t size)
{
    size_t len;
    void *ptr;

    if (!count || !size)
        return NULL;
    if (count > SIZE_MAX/size)
        return NULL;
    len = count * size;
    ptr = js_def_malloc(opaque, len);
    if (ptr)
        memset(ptr, 0, len);
    return ptr;
}

static void js_def_free(void *opaque, void *ptr)
{
    JSPortHeader *h = ptr;

    if (h)
        vPortFree(&h[-1]);
}

static size_t js_def_malloc_usable_size(const void *ptr)
{
    const JSPortHeader *h = ptr;
    return h ? h[-1].size : 0;
}

static void *js_def_realloc(void *opaque, void *ptr, size_t size)
{
    size_t old_size;
    void *new_ptr;

    if (!ptr)
        return js_def_malloc(opaque, size);
    if (size == 0) {
        js_def_free(opaque, ptr);
        return NULL;
    }
    old_size = js_def_malloc_usable_size(ptr);
    if (size == old_size)
        return ptr;
    new_ptr = js_def_malloc(opaque, size);
    if (!new_ptr)
        return size < old_size ? ptr : NULL; // keep the block when shrinking
    memcpy(new_ptr, ptr, size < old_size ? size : old_size);
    js_def_free(opaque, ptr);
    return new_ptr;
}

static const JSMallocFunctions def_malloc_funcs = {
    js_def_calloc,
    js_def_malloc,
    js_def_free,
    js_def_realloc,
    js_def_malloc_usable_size
};
#else
static void *js_def_calloc(void *opaque, size_t count, size_t size)
{
    return calloc(count, size);
}

static void *js_def_malloc(void *opaque, size_t size)
{
    return malloc(size);
}

static void js_def_free(void *opaque, void *ptr)
{
    free(ptr);
}

static void *js_def_realloc(void *opaque, void *ptr, size_t size)
{
    return realloc(ptr, size);
}

static const JSMallocFunctions def_malloc_funcs = {
    js_def_calloc,
    js_def_malloc,
    js_def_free,
    js_def_realloc,
    js__malloc_usable_size
};
#endif // QJS_FREERTOS

JSRuntime *JS_NewRuntime(void)
{
    return JS_NewRuntime3(NULL);
}

JSRuntime *JS_NewRuntime2(const JSMallocFunctions *mf, void *opaque)
{
    JSRuntimeOptions options = {
        .version = JS_RUNTIME_OPTIONS_VERSION,
        .malloc_functions = mf,
        .malloc_opaque = opaque,
    };
    return JS_NewRuntime3(&options);
}

void JS_SetMemoryLimit(JSRuntime *rt, size_t limit)
{
    rt->malloc_state.malloc_limit = limit;
    rt->oom_grants = 0;
}

void JS_SetOwnErrorStack(JSRuntime *rt, const char *hide)
{
    rt->own_error_stack = hide;
    if (hide)
        rt->host_prefix = *hide ? hide : NULL;
}

void JS_SetDumpFlags(JSRuntime *rt, uint64_t flags)
{
#ifdef ENABLE_DUMPS
    rt->dump_flags = flags;
#endif
}

uint64_t JS_GetDumpFlags(JSRuntime *rt)
{
#ifdef ENABLE_DUMPS
    return rt->dump_flags;
#else
    return 0;
#endif
}

size_t JS_GetGCThreshold(JSRuntime *rt) {
    return rt->malloc_gc_threshold;
}

/* use -1 to disable automatic GC */
void JS_SetGCThreshold(JSRuntime *rt, size_t gc_threshold)
{
    rt->malloc_gc_threshold = gc_threshold;
}

#define malloc(s) malloc_is_forbidden(s)
#define free(p) free_is_forbidden(p)
#define realloc(p,s) realloc_is_forbidden(p,s)

void JS_SetInterruptHandler(JSRuntime *rt, JSInterruptHandler *cb, void *opaque)
{
    rt->interrupt_handler = cb;
    rt->interrupt_opaque = opaque;
}

void JS_SetCanBlock(JSRuntime *rt, bool can_block)
{
    rt->can_block = can_block;
}

void JS_SetSharedArrayBufferFunctions(JSRuntime *rt,
                                      const JSSharedArrayBufferFunctions *sf)
{
    rt->sab_funcs = *sf;
}

/* return 0 if OK, < 0 if exception */
static int js_enqueue_job(JSContext *ctx, JSJobFunc *job_func,
                          int argc, JSValueConst *argv,
                          JSValueConst async_context)
{
    JSRuntime *rt = ctx->rt;
    JSJobEntry *e;
    int i;

    assert(!rt->in_free);

    e = js_malloc(ctx, sizeof(*e) + argc * sizeof(JSValue));
    if (!e)
        return -1;
    e->ctx = js_dup_context(ctx);
    e->job_func = job_func;
    e->argc = argc;
    for(i = 0; i < argc; i++) {
        e->argv[i] = js_dup(argv[i]);
    }
    e->async_context = js_dup(async_context);
    list_add_tail(&e->link, &rt->job_list);
    return 0;
}

int JS_EnqueueJob(JSContext *ctx, JSJobFunc *job_func,
                  int argc, JSValueConst *argv)
{
    return js_enqueue_job(ctx, job_func, argc, argv,
                          safe_const(ctx->rt->async_context));
}

void JS_SetAsyncContext(JSContext *ctx, JSValueConst val)
{
    JSValue old = ctx->rt->async_context;
    ctx->rt->async_context = js_dup(val);
    JS_FreeValue(ctx, old);
}

JSValue JS_GetAsyncContext(JSContext *ctx)
{
    return js_dup(ctx->rt->async_context);
}

bool JS_IsJobPending(JSRuntime *rt)
{
    return !list_empty(&rt->job_list);
}

JSContext *JS_GetPendingJobContext(JSRuntime *rt)
{
    if (JS_IsJobPending(rt)) {
        return list_entry(rt->job_list.next, JSJobEntry, link)->ctx;
    }
    return NULL;
}

static int js_execute_job(JSRuntime *rt, JSJobEntry *e, JSContext **pctx);

/* return < 0 if exception, 0 if no job pending, 1 if a job was
   executed successfully. the context of the job is stored in '*pctx' */
int JS_ExecutePendingJob(JSRuntime *rt, JSContext **pctx)
{
    if (unlikely(!list_empty(&rt->async_waiters)))
        JS_PollAsyncWaiters(rt);

    if (list_empty(&rt->job_list)) {
        *pctx = NULL;
        return 0;
    }
    return js_execute_job(rt, list_entry(rt->job_list.next, JSJobEntry, link), pctx);
}

int JS_ExecuteContextJob(JSContext *ctx)
{
    struct list_head *el;
    JSContext *c;

    list_for_each(el, &ctx->rt->job_list) {
        JSJobEntry *e = list_entry(el, JSJobEntry, link);
        if (e->ctx == ctx)
            return js_execute_job(ctx->rt, e, &c);
    }
    return 0;
}

static int js_execute_job(JSRuntime *rt, JSJobEntry *e, JSContext **pctx)
{
    JSContext *ctx;
    JSValue res, saved;
    int i, ret;

    list_del(&e->link);
    ctx = e->ctx;
    saved = rt->async_context;
    rt->async_context = e->async_context;
    res = e->job_func(e->ctx, e->argc, vc(e->argv));
    JS_FreeValue(ctx, rt->async_context);
    rt->async_context = saved;
    for(i = 0; i < e->argc; i++)
        JS_FreeValue(ctx, e->argv[i]);
    if (JS_IsException(res))
        ret = -1;
    else
        ret = 1;
    JS_FreeValue(ctx, res);
    js_free(ctx, e);
    /* the job had the context: when it was the last one, the caller gets another */
    *pctx = JS_REF_COUNT(ctx) > 1 ? ctx : NULL;
    js_free_context(ctx);
    if (!*pctx)
        *pctx = list_entry(rt->context_list.next, JSContext, link);
    return ret;
}

static inline uint32_t atom_get_free(const JSAtomStruct *p)
{
    return (uintptr_t)p >> 1;
}

static inline bool atom_is_free(const JSAtomStruct *p)
{
    return (uintptr_t)p & 1;
}

static inline JSAtomStruct *atom_set_free(uint32_t v)
{
    return (JSAtomStruct *)(((uintptr_t)v << 1) | 1);
}

/* Note: the string contents are uninitialized */
static JSString *js_alloc_string_rt(JSRuntime *rt, int max_len, int is_wide_char)
{
    JSString *str;
    str = js_malloc_rt(rt, sizeof(JSString) + (max_len << is_wide_char) + 1 - is_wide_char);
    if (unlikely(!str))
        return NULL;
    JS_REF_COUNT(str) = 1;
    str->is_wide_char = is_wide_char;
    str->len = max_len;
    str->kind = JS_STRING_KIND_NORMAL;
    str->atom_type = 0;
    str->hash = 0;          /* optional but costless */
    str->hash_next = 0;     /* optional */
#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
    list_add_tail(&str->link, &rt->string_list);
#endif
    return str;
}

static JSString *js_alloc_string(JSContext *ctx, int max_len, int is_wide_char)
{
    JSString *p;
    p = js_alloc_string_rt(ctx->rt, max_len, is_wide_char);
    if (unlikely(!p)) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return p;
}

static inline void js_free_string0(JSRuntime *rt, JSString *str);

/* same as JS_FreeValueRT() but faster */
static inline void js_free_string(JSRuntime *rt, JSString *str)
{
    if (JS_REF_COUNT_DEC(str) <= 0)
        js_free_string0(rt, str);
}

static inline void js_free_string0(JSRuntime *rt, JSString *str)
{
    JSStringSlice *slice;

    if (str->atom_type) {
        JS_FreeAtomStruct(rt, str);
    } else {
#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
        list_del(&str->link);
#endif
        switch (str->kind) {
        case JS_STRING_KIND_SLICE:
            slice = (void *)&str[1];
            js_free_string(rt, slice->parent); // safe, recurses only 1 level
            break;
        case JS_STRING_KIND_INDIRECT:
            js_free_rt(rt, strv(str));
            break;
        }
        js_free_rt(rt, str);
    }
}

void JS_SetRuntimeInfo(JSRuntime *rt, const char *s)
{
    if (rt)
        rt->rt_info = s;
}

static void js_atomics_free_waiters(JSRuntime *rt);

void JS_FreeRuntime(JSRuntime *rt)
{
    struct list_head *el, *el1;
    bool leak = false;
    int i;

#ifdef QJS_ENABLE_NAPI
    // runs the finalizers of addons, they *may* call into JS
    js_napi_free_runtime(rt);
#endif
    rt->in_free = true;
    if (rt->zone)
        rt->zone->release(rt->zone_opaque);
    JS_FreeValueRT(rt, rt->current_exception);
    JS_FreeValueRT(rt, rt->async_context);
    js_atomics_free_waiters(rt);
    js_free_rt(rt, rt->tail_call.tab);
    rt->tail_call.tab = NULL;

    list_for_each_safe(el, el1, &rt->job_list) {
        JSJobEntry *e = list_entry(el, JSJobEntry, link);
        for(i = 0; i < e->argc; i++)
            JS_FreeValueRT(rt, e->argv[i]);
        JS_FreeValueRT(rt, e->async_context);
        js_free_context(e->ctx);
        js_free_rt(rt, e);
    }
    init_list_head(&rt->job_list);
    rt->async_context = JS_UNDEFINED;
    init_list_head(&rt->async_waiters);
    init_list_head(&rt->async_notified);

    JS_RunGC(rt);
    js_free_int_str(rt);

#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
    /* leaking objects */
    if (check_dump_flag(rt, JS_DUMP_LEAKS)) {
        bool header_done;
        JSGCObjectHeader *p;
        int count;

        /* remove the internal refcounts to display only the object
           referenced externally */
        list_for_each(el, &rt->gc_obj_list) {
            p = list_entry(el, JSGCObjectHeader, link);
            JS_GC_MARK(p) = 0;
        }
        gc_decref(rt);

        header_done = false;
        list_for_each(el, &rt->gc_obj_list) {
            p = list_entry(el, JSGCObjectHeader, link);
            if (JS_REF_COUNT(p) != 0) {
                if (!header_done) {
                    printf("Object leaks:\n");
                    JS_DumpObjectHeader(rt);
                    header_done = true;
                }
                JS_DumpGCObject(rt, p);
                leak = true;
            }
        }

        count = 0;
        list_for_each(el, &rt->gc_obj_list) {
            p = list_entry(el, JSGCObjectHeader, link);
            if (JS_REF_COUNT(p) == 0) {
                count++;
            }
        }
        if (count != 0)
            printf("Secondary object leaks: %d\n", count);
    }
#endif

    assert(list_empty(&rt->gc_obj_list));
#ifdef WIRCH_JIT
    js_jit_free_rt(rt);
#endif

    /* free the classes */
    for(i = 0; i < rt->class_count; i++) {
        JSClass *cl = &rt->class_array[i];
        if (cl->class_id != 0) {
            JS_FreeAtomRT(rt, cl->class_name);
        }
    }
    js_free_rt(rt, rt->class_array);

#ifdef ENABLE_DUMPS // JS_DUMP_ATOM_LEAKS
    /* only the atoms defined in JS_InitAtoms() should be left */
    if (check_dump_flag(rt, JS_DUMP_ATOM_LEAKS)) {
        bool header_done = false;

        for(i = 0; i < rt->atom_size; i++) {
            JSAtomStruct *p = rt->atom_array[i];
            if (!atom_is_free(p) /* && p->str*/) {
                if (i >= JS_ATOM_END || JS_REF_COUNT(p) != 1) {
                    if (!header_done) {
                        header_done = true;
                        if (rt->rt_info) {
                            printf("%s:1: atom leakage:", rt->rt_info);
                        } else {
                            printf("Atom leaks:\n"
                                   "    %6s %6s %s\n",
                                   "ID", "REFCNT", "NAME");
                        }
                    }
                    if (rt->rt_info) {
                        printf(" ");
                    } else {
                        printf("    %6u %6u ", i, JS_REF_COUNT(p));
                    }
                    switch (p->atom_type) {
                    case JS_ATOM_TYPE_STRING:
                        JS_DumpString(rt, p);
                        break;
                    case JS_ATOM_TYPE_GLOBAL_SYMBOL:
                        printf("Symbol.for(");
                        JS_DumpString(rt, p);
                        printf(")");
                        break;
                    case JS_ATOM_TYPE_SYMBOL:
                        if (p->hash == JS_ATOM_HASH_SYMBOL) {
                            printf("Symbol(");
                            JS_DumpString(rt, p);
                            printf(")");
                        } else {
                            printf("Private(");
                            JS_DumpString(rt, p);
                            printf(")");
                        }
                        break;
                    }
                    if (rt->rt_info) {
                        printf(":%u", JS_REF_COUNT(p));
                    } else {
                        printf("\n");
                    }
                    leak = true;
                }
            }
        }
        if (rt->rt_info && header_done)
            printf("\n");
    }
#endif

    /* free the atoms */
    for(i = 0; i < rt->atom_size; i++) {
        JSAtomStruct *p = rt->atom_array[i];
        if (!atom_is_free(p)) {
#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
            list_del(&p->link);
#endif
            js_free_rt(rt, p);
        }
    }
    js_free_rt(rt, rt->atom_array);
    js_free_rt(rt, rt->atom_hash);
    js_free_rt(rt, rt->shape_hash);
#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
    if (check_dump_flag(rt, JS_DUMP_LEAKS) && !list_empty(&rt->string_list)) {
        if (rt->rt_info) {
            printf("%s:1: string leakage:", rt->rt_info);
        } else {
            printf("String leaks:\n"
                   "    %6s %s\n",
                   "REFCNT", "VALUE");
        }
        list_for_each_safe(el, el1, &rt->string_list) {
            JSString *str = list_entry(el, JSString, link);
            if (rt->rt_info) {
                printf(" ");
            } else {
                printf("    %6u ", JS_REF_COUNT(str));
            }
            JS_DumpString(rt, str);
            if (rt->rt_info) {
                printf(":%u", JS_REF_COUNT(str));
            } else {
                printf("\n");
            }
            list_del(&str->link);
            js_free_rt(rt, str);
        }
        if (rt->rt_info)
            printf("\n");
        leak = true;
    }
#endif

    while (rt->finalizers) {
        JSRuntimeFinalizerState *fs = rt->finalizers;
        rt->finalizers = fs->next;
        fs->finalizer(rt, fs->arg);
        js_free_rt(rt, fs);
    }

#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
    if (check_dump_flag(rt, JS_DUMP_LEAKS)) {
        JSMallocState *s = &rt->malloc_state;
        if (s->malloc_count > 1) {
            if (rt->rt_info)
                printf("%s:1: ", rt->rt_info);
            printf("Memory leak: %zd bytes lost in %zd block%s\n",
                   s->malloc_size - sizeof(JSRuntime),
                   s->malloc_count - 1, &"s"[s->malloc_count == 2]);
            leak = true;
        }
    }
#endif

    leak &= check_dump_flag(rt, JS_ABORT_ON_LEAKS);

    js_arena_free_all(rt);

    {
        JSMallocState *ms = &rt->malloc_state;
        rt->mf.js_free(ms->opaque, rt);
    }

    if (leak)
        abort();
}

