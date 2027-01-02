/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static void free_property(JSRuntime *rt, JSProperty *pr, int prop_flags)
{
    if (unlikely(prop_flags & JS_PROP_TMASK)) {
        if ((prop_flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
            if (pr->u.getset.getter)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter));
            if (pr->u.getset.setter)
                JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.setter));
        } else if ((prop_flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
            free_var_ref(rt, pr->u.var_ref);
        } else if ((prop_flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
            js_autoinit_free(rt, pr);
        }
    } else {
        JS_FreeValueRT(rt, pr->u.value);
    }
}

static inline JSShapeProperty *find_own_property1(JSObject *p, JSAtom atom)
{
    JSShape *sh;
    JSShapeProperty *pr, *prop;
    intptr_t h;
    sh = p->shape;
    h = hash_atom(atom, sh->prop_hash_mask, sh->prop_hash_seed);
    h = prop_hash_end(sh)[-h - 1];
    prop = get_shape_prop(sh);
    while (h) {
        pr = &prop[h - 1];
        if (likely(pr->atom == atom)) {
            return pr;
        }
        h = pr->hash_next;
    }
    return NULL;
}

static inline __attribute__((always_inline)) JSShapeProperty *find_own_property(JSProperty **ppr,
                                                 JSObject *p,
                                                 JSAtom atom)
{
    JSShape *sh;
    JSShapeProperty *pr, *prop;
    intptr_t h;
    sh = p->shape;
    h = hash_atom(atom, sh->prop_hash_mask, sh->prop_hash_seed);
    h = prop_hash_end(sh)[-h - 1];
    prop = get_shape_prop(sh);
    while (h) {
        pr = &prop[h - 1];
        if (likely(pr->atom == atom)) {
            *ppr = &p->prop[h - 1];
            /* the compiler should be able to assume that pr != NULL here */
            return pr;
        }
        h = pr->hash_next;
    }
    *ppr = NULL;
    return NULL;
}

/* find_own_property with an inline cache. The cache only guesses an index: a guess is used when
   the shape has a property there with the same atom, which holds whatever the shape is, so the
   cache needs no invalidation when shapes change or are freed. Objects of the same layout
   share the index, so a site that sees several shapes still hits. The miss path stays out of
   line, so that the interpreter keeps only the few instructions of a hit. */
#ifdef WIRCH_JIT
/* type feedback: the hashed shape of the object at the site (see b->jit_shape) */
static void js_jit_note_shape(JSRuntime *rt, JSFunctionBytecode *b, size_t off, JSShape *sh)
{
    if (!b->jit_shape) {
        b->jit_shape = js_mallocz_rt(rt, sizeof(b->jit_shape[0]) * (b->byte_code_len + 1));
        if (!b->jit_shape)
            return;
    }
    JSShape *cur = b->jit_shape[off];
    JSJitShapeSet *set;
    int i;

    if (cur != JS_JIT_POLY_SHAPE && cur != sh && (uintptr_t)b->jit > 1 && b->jit_changes < 255)
        b->jit_changes++;
    if (!cur) {
        b->jit_shape[off] = js_dup_shape(sh);
    } else if (cur == JS_JIT_POLY_SHAPE || cur == sh) {
        return;
    } else if (!JS_JIT_IS_SET(cur)) {
        /* a second shape: the site keeps both in a set */
        set = js_malloc_rt(rt, sizeof(*set));
        if (!set)
            return;
        set->count = 2;
        set->shapes[0] = cur;
        set->shapes[1] = js_dup_shape(sh);
        b->jit_shape[off] = (JSShape *)((uintptr_t)set | 2);
    } else {
        set = JS_JIT_SET(cur);
        for (i = 0; i < set->count; i++) {
            if (set->shapes[i] == sh)
                return;
        }
        if (set->count < JS_JIT_MAX_SHAPES) {
            set->shapes[set->count++] = js_dup_shape(sh);
        } else {
            /* too many: the site is polymorphic, marked 1, and no longer recorded */
            for (i = 0; i < set->count; i++)
                js_free_shape(rt, set->shapes[i]);
            js_free_rt(rt, set);
            b->jit_shape[off] = JS_JIT_POLY_SHAPE;
        }
    }
}
#endif

static no_inline JSShapeProperty *find_own_property_ic_miss(JSContext *ctx,
                                                            JSFunctionBytecode *b,
                                                            size_t off,
                                                            JSProperty **ppr,
                                                            JSObject *p, JSAtom atom)
{
    JSShapeProperty *pr;
    uint8_t *ic = b->ic;
    unsigned g;

    if (!ic) {
        /* no cache if out of memory: the lookup below still works */
        ic = b->ic = js_mallocz_rt(ctx->rt, b->byte_code_len + 1);
    }
    pr = find_own_property(ppr, p, atom);
    if (ic) {
        /* 255: the object itself did not have it (a method on the prototype, as a rule) */
        g = pr ? pr - get_shape_prop(p->shape) : 254;
        ic[off] = g < 254 ? g + 1 : 255;
#ifdef WIRCH_JIT
        if (unlikely(ctx->rt->jit_mode) && pr && p->shape->is_hashed)
            js_jit_note_shape(ctx->rt, b, off, p->shape);
#endif
    }
    return pr;
}

/* the first JSPropIC entry of the site whose instruction ends at off, or NULL; b->ic is set */
static inline JSPropIC *pic_get(JSFunctionBytecode *b, size_t off)
{
    unsigned i = b->ic[off - 4] | (b->ic[off - 3] << 8);
    return i - 1 < b->pic_count ? &b->pic[i - 1] : NULL;
}

/* the entry of the site (first entry e) for objects of shape sh, or NULL */
static inline JSPropIC *pic_find(JSPropIC *e, JSShape *sh)
{
    int i;
    for(i = 0; i < JS_PIC_WAYS; i++) {
        if (e[i].shape == sh)
            return &e[i];
    }
    return NULL;
}

/* sets the JSPropIC entry of the site whose instruction ends at off; does nothing if out of
   memory or if the bytecode has too many entries */
static no_inline void pic_set(JSContext *ctx, JSFunctionBytecode *b, size_t off,
                              JSShape *shape, JSShape *to, JSObject *holder,
                              uint32_t idx)
{
    JSRuntime *rt = ctx->rt;
    JSPropIC *e;
    unsigned i;

    if (!b->ic) {
        b->ic = js_mallocz_rt(rt, b->byte_code_len + 1);
        if (!b->ic)
            return;
    }
    e = pic_get(b, off);
    if (!e) {
        if (b->pic_count >= 0xfffe - JS_PIC_WAYS)
            return;
        if (b->pic_count + JS_PIC_WAYS > b->pic_size) {
            uint32_t n = b->pic_size ? b->pic_size * 2 : 4 * JS_PIC_WAYS;
            JSPropIC *t = js_realloc_rt(rt, b->pic, sizeof(*t) * n);
            if (!t)
                return;
            b->pic = t;
            b->pic_size = n;
        }
        e = &b->pic[b->pic_count];
        memset(e, 0, sizeof(*e) * JS_PIC_WAYS);
        i = b->pic_count + 1;
        b->pic_count += JS_PIC_WAYS;
        b->ic[off - 4] = i;
        b->ic[off - 3] = i >> 8;
    } else {
        /* the entry for this shape: its own, a free one, or the oldest one */
        JSPropIC *e0 = e;
        e = pic_find(e0, shape);
        if (!e) {
            /* a site that sees many shapes stops recording */
            if (e0->misses >= JS_PIC_MAX_MISSES)
                return;
            e = pic_find(e0, NULL);
            if (!e) {
                e0->misses++;
                e = &e0[e0->next];
                e0->next = (e0->next + 1) % JS_PIC_WAYS;
            }
        }
    }
    /* take the new references first: the old shapes may be the same */
    js_dup_shape(shape);
    if (to)
        js_dup_shape(to);
    js_free_shape_null(rt, e->shape);
    js_free_shape_null(rt, e->to);
    e->shape = shape;
    e->to = to;
    e->holder = holder;
    e->idx = idx;
    e->epoch = rt->proto_epoch;
}

/* find_own_property_ic for get_field and get_field2 (proto = true) and put_field (proto =
   false). When the object itself does not have the property, the read sites also try their
   JSPropIC entry, and return the property of the prototype that holds it. */
static inline __attribute__((always_inline)) JSShapeProperty *find_own_property_ic(JSContext *ctx,
                                                    JSFunctionBytecode *b,
                                                    const uint8_t *pc,
                                                    JSProperty **ppr,
                                                    JSObject *p, JSAtom atom,
                                                    bool proto)
{
    JSShape *sh = p->shape;
    size_t off = pc - b->byte_code_buf;
    unsigned g;

    if (likely(b->ic)) {
        g = b->ic[off];
        if (likely(g - 1 < (unsigned)sh->prop_count)) {
            JSShapeProperty *pr = &get_shape_prop(sh)[g - 1];
            if (likely(pr->atom == atom)) {
                *ppr = &p->prop[g - 1];
                return pr;
            }
        }
        if (g == 255) {
            if (proto) {
                JSPropIC *e = pic_get(b, off);
                if (e && (e = pic_find(e, sh)) && !e->to &&
                    e->epoch == ctx->rt->proto_epoch) {
                    JSObject *h = e->holder;
                    *ppr = &h->prop[e->idx];
                    return &get_shape_prop(h->shape)[e->idx];
                }
            }
            return find_own_property(ppr, p, atom);
        }
    }
    return find_own_property_ic_miss(ctx, b, off, ppr, p, atom);
}

static no_inline void get_field_pic_record(JSContext *ctx, JSFunctionBytecode *b,
                                           const uint8_t *pc, JSObject *p,
                                           JSObject *h, JSShapeProperty *prs);
static JSValue JS_GetPropertyInternal(JSContext *ctx, JSValueConst obj,
                                      JSAtom prop, JSValueConst this_obj,
                                      bool throw_ref_error);

/* a getter that a field read can call itself: an accessor, but not the legacy caller
   and arguments of sloppy functions, which JS_GetPropertyInternal handles */
static inline bool js_prop_is_plain_getter(const JSShapeProperty *prs, JSAtom atom)
{
    return (prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET &&
        atom != JS_ATOM_caller && atom != JS_ATOM_arguments;
}

/* the value of a getter property read on this_obj */
static inline JSValue js_call_prop_getter(JSContext *ctx, JSProperty *pr, JSValueConst this_obj)
{
    if (!pr->u.getset.getter)
        return JS_UNDEFINED;
    /* the getter may remove the property: hold the function */
    return JS_CallFree(ctx, js_dup(JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter)),
                       this_obj, 0, NULL);
}

/* what a prototype cache entry may hold: a data property or a getter */
static inline bool js_prop_pic_cacheable(const JSShapeProperty *prs)
{
    return (prs->flags & JS_PROP_TMASK) == 0 || (prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET;
}

/* get_field of obj at the site that ends at pc, when its inline cache missed: what the
   handler of OP_get_field does after its first lookup */
static no_inline JSValue get_field_fallback(JSContext *ctx, JSFunctionBytecode *b,
                                            const uint8_t *pc, JSValueConst obj, JSAtom atom)
{
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    JSValueConst holder = obj;

    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        p = JS_VALUE_GET_OBJ(obj);
        prs = find_own_property(&pr, p, atom);
        for(;;) {
            if (prs) {
                if (unlikely(prs->flags & JS_PROP_TMASK)) {
                    if (js_prop_is_plain_getter(prs, atom))
                        return js_call_prop_getter(ctx, pr, obj);
                    break;
                }
                return js_dup(pr->u.value);
            }
            if (unlikely(p->is_exotic)) {
                holder = JS_MKPTR(JS_TAG_OBJECT, p);
                break;
            }
            p = p->shape->proto;
            if (!p)
                return JS_UNDEFINED;
            prs = find_own_property(&pr, p, atom);
            if (prs && js_prop_pic_cacheable(prs))
                get_field_pic_record(ctx, b, pc, JS_VALUE_GET_OBJ(obj), p, prs);
        }
    }
    return JS_GetPropertyInternal(ctx, holder, atom, obj, false);
}

/* records that a get_field or get_field2 site found the property on prototype h of p */
static no_inline void get_field_pic_record(JSContext *ctx, JSFunctionBytecode *b,
                                           const uint8_t *pc, JSObject *p,
                                           JSObject *h, JSShapeProperty *prs)
{
    size_t off = pc - b->byte_code_buf;

    if (b->ic && b->ic[off] == 255 && p->shape->is_hashed)
        pic_set(ctx, b, off, p->shape, NULL, h, prs - get_shape_prop(h->shape));
}

/* the addition that a JSPropIC entry describes; false (val not used) if out of memory */
static inline bool pic_add(JSContext *ctx, JSObject *p, JSPropIC *e, JSValue val)
{
    JSShape *to = e->to;

    if (to->prop_size != e->shape->prop_size) {
        JSProperty *np = js_realloc_prop(ctx, p, e->shape->prop_size, to->prop_size);
        if (!np)
            return false;
        p->prop = np;
    }
    p->shape = js_dup_shape(to);
    js_free_shape(ctx->rt, e->shape); /* the entry keeps its reference */
    p->prop[to->prop_count - 1].u.value = val;
    return true;
}

/* whether an object of class Object whose shape is 'old' can use a cached addition of atom:
   the caller saves 'old' before the generic path and records its result */
static inline bool pic_add_candidate(JSFunctionBytecode *b, JSObject *p, JSAtom atom)
{
    return b->ic && p->class_id == JS_CLASS_OBJECT && p->extensible &&
           p->shape->is_hashed && !__JS_AtomIsTaggedInt(atom);
}

/* records the addition of atom that changed the shape of p from old to its shape now, if it
   was a plain addition of a C_W_E data property; protos: put_field, which looks at the
   prototypes, not define_field */
static no_inline void pic_add_record(JSContext *ctx, JSFunctionBytecode *b,
                                     const uint8_t *pc, JSObject *p, JSShape *old,
                                     JSAtom atom, bool protos)
{
    JSShape *sh = p->shape;
    JSShapeProperty *prs;
    JSObject *q;
    int i, n = old->prop_count;

    if (sh == old || !sh->is_hashed || sh->proto != old->proto ||
        sh->prop_count != n + 1 || sh->deleted_prop_count || old->deleted_prop_count)
        return;
    prs = &get_shape_prop(sh)[n];
    if (prs->atom != atom || prs->flags != JS_PROP_C_W_E)
        return;
    for(i = 0; i < n; i++) {
        if (get_shape_prop(sh)[i].atom != get_shape_prop(old)[i].atom ||
            get_shape_prop(sh)[i].flags != get_shape_prop(old)[i].flags)
            return;
    }
    if (protos) {
        /* no prototype may change what an assignment does */
        for(q = old->proto; q; q = q->shape->proto) {
            JSProperty *pr;
            if (q->is_exotic)
                return;
            prs = find_own_property(&pr, q, atom);
            if (prs && (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE)) != JS_PROP_WRITABLE)
                return;
        }
    }
    pic_set(ctx, b, pc - b->byte_code_buf, old, sh, NULL, 0);
}

static int JS_SetPropertyInternal2(JSContext *ctx, JSValueConst obj, JSAtom prop,
                                   JSValue val, JSValueConst this_obj, int flags);

/* the generic path of put_field, which records an addition in the site's JSPropIC entry */
static no_inline int put_field_slow(JSContext *ctx, JSFunctionBytecode *b,
                                    const uint8_t *pc, JSValueConst obj,
                                    JSAtom atom, JSValue val)
{
    JSObject *p;
    JSShape *old;
    int ret;

    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT &&
        pic_add_candidate(b, p = JS_VALUE_GET_OBJ(obj), atom)) {
        old = js_dup_shape(p->shape);
        ret = JS_SetPropertyInternal2(ctx, obj, atom, val, obj, JS_PROP_THROW_STRICT);
        if (ret > 0)
            pic_add_record(ctx, b, pc, p, old, atom, true);
        js_free_shape(ctx->rt, old);
        return ret;
    }
    return JS_SetPropertyInternal2(ctx, obj, atom, val, obj, JS_PROP_THROW_STRICT);
}

/* define_field with the site's JSPropIC entry */
static no_inline int define_field_ic(JSContext *ctx, JSFunctionBytecode *b,
                                     const uint8_t *pc, JSValueConst obj,
                                     JSAtom atom, JSValue val)
{
    JSObject *p;
    JSShape *old;
    int ret;

    /* define_field has no own-property guess that allocates the cache */
    if (unlikely(!b->ic))
        b->ic = js_mallocz_rt(ctx->rt, b->byte_code_len + 1);
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT &&
        pic_add_candidate(b, p = JS_VALUE_GET_OBJ(obj), atom)) {
        JSPropIC *e = pic_get(b, pc - b->byte_code_buf);
        if (e && (e = pic_find(e, p->shape)) && e->to && pic_add(ctx, p, e, val))
            return true;
        old = js_dup_shape(p->shape);
        ret = JS_DefinePropertyValue(ctx, obj, atom, val, JS_PROP_C_W_E | JS_PROP_THROW);
        if (ret > 0)
            pic_add_record(ctx, b, pc, p, old, atom, false);
        js_free_shape(ctx->rt, old);
        return ret;
    }
    return JS_DefinePropertyValue(ctx, obj, atom, val, JS_PROP_C_W_E | JS_PROP_THROW);
}

// releases the reference an open var_ref holds on its coroutine
static void js_release_coro(JSRuntime *rt, JSGCObjectHeader *coro)
{
    switch (JS_GC_TYPE(coro)) {
    case JS_GC_OBJ_TYPE_ASYNC_FUNCTION:
        js_async_function_free(rt, (JSAsyncFunctionData *)coro);
        break;
    case JS_GC_OBJ_TYPE_JS_OBJECT: /* generator / async generator */
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, (JSObject *)coro));
        break;
    default:
        abort();
    }
}

static void free_var_ref(JSRuntime *rt, JSVarRef *var_ref)
{
    if (var_ref) {
        assert(JS_REF_COUNT(var_ref) > 0);
        if (JS_REF_COUNT_DEC(var_ref) == 0) {
            if (var_ref->is_detached) {
                JS_FreeValueRT(rt, var_ref->value);
                remove_gc_object(&var_ref->header);
            } else {
                JSStackFrame *sf = var_ref->stack_frame;
                assert(sf->var_refs[var_ref->var_ref_idx] == var_ref);
                sf->var_refs[var_ref->var_ref_idx] = NULL;
                if (var_ref->is_coro) {
                    js_release_coro(rt, sf->cur_gc_obj);
                    remove_gc_object(&var_ref->header);
                }
            }
            js_free_rt(rt, var_ref);
        }
    }
}

