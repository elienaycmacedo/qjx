/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
JSValue JS_Call(JSContext *ctx, JSValueConst func_obj, JSValueConst this_obj,
                int argc, JSValueConst *argv)
{
    return JS_CallInternal(ctx, func_obj, this_obj, JS_UNDEFINED,
                           argc, argv, JS_CALL_FLAG_COPY_ARGV);
}

static JSValue JS_CallFree(JSContext *ctx, JSValue func_obj, JSValueConst this_obj,
                           int argc, JSValueConst *argv)
{
    JSValue res = JS_CallInternal(ctx, func_obj, this_obj, JS_UNDEFINED,
                                  argc, argv, JS_CALL_FLAG_COPY_ARGV);
    JS_FreeValue(ctx, func_obj);
    return res;
}

/* warning: the refcount of the context is not incremented. Return
   NULL in case of exception (case of revoked proxy only) */
/* a function of another realm seen through a ShadowRealm boundary */
typedef struct JSWrappedFunction {
    JSValue target;
    JSContext *realm;
} JSWrappedFunction;

static JSContext *JS_GetFunctionRealm(JSContext *ctx, JSValueConst func_obj)
{
    JSObject *p;
    JSContext *realm;

    if (JS_VALUE_GET_TAG(func_obj) != JS_TAG_OBJECT)
        return ctx;
    p = JS_VALUE_GET_OBJ(func_obj);
    switch(p->class_id) {
    case JS_CLASS_C_FUNCTION:
        realm = p->u.cfunc.realm;
        break;
    case JS_CLASS_BYTECODE_FUNCTION:
    case JS_CLASS_GENERATOR_FUNCTION:
    case JS_CLASS_ASYNC_FUNCTION:
    case JS_CLASS_ASYNC_GENERATOR_FUNCTION:
        {
            JSFunctionBytecode *b;
            b = p->u.func.function_bytecode;
            realm = b->realm;
        }
        break;
    case JS_CLASS_PROXY:
        {
            JSProxyData *s = p->u.opaque;
            if (!s)
                return ctx;
            if (s->is_revoked) {
                JS_ThrowTypeErrorRevokedProxy(ctx);
                return NULL;
            } else {
                realm = JS_GetFunctionRealm(ctx, s->target);
            }
        }
        break;
    case JS_CLASS_BOUND_FUNCTION:
        {
            JSBoundFunction *bf = p->u.bound_function;
            realm = JS_GetFunctionRealm(ctx, bf->func_obj);
        }
        break;
    case JS_CLASS_WRAPPED_FUNCTION:
        realm = ((JSWrappedFunction *)p->u.opaque)->realm;
        break;
    default:
        realm = ctx;
        break;
    }
    return realm;
}

static JSValue js_get_ctor_proto(JSContext *ctx, JSValueConst ctor,
                                 int class_id)
{
    JSValue proto;
    JSContext *realm;

    if (JS_IsUndefined(ctor))
        return js_dup(ctx->class_proto[class_id]);
    proto = JS_GetProperty(ctx, ctor, JS_ATOM_prototype);
    if (JS_IsException(proto) || JS_IsObject(proto))
        return proto;
    JS_FreeValue(ctx, proto);
    realm = JS_GetFunctionRealm(ctx, ctor);
    if (!realm)
        return JS_EXCEPTION;
    return js_dup(realm->class_proto[class_id]);
}

static JSValue js_create_from_ctor(JSContext *ctx, JSValueConst ctor,
                                   int class_id)
{
    JSValue proto, obj;

    proto = js_get_ctor_proto(ctx, ctor, class_id);
    if (JS_IsException(proto))
        return proto;
    obj = JS_NewObjectProtoClass(ctx, proto, class_id);
    JS_FreeValue(ctx, proto);
    return obj;
}

JSValue JS_NewObjectFromCtor(JSContext *ctx, JSValueConst new_target, JSClassID class_id)
{
    return js_create_from_ctor(ctx, new_target, class_id);
}

JSValue JS_GetPrimitiveValue(JSContext *ctx, JSValueConst val)
{
    if (!JS_IsObject(val))
        return js_dup(val);
    switch (JS_VALUE_GET_OBJ(val)->class_id) {
    case JS_CLASS_NUMBER:
    case JS_CLASS_STRING:
    case JS_CLASS_BOOLEAN:
    case JS_CLASS_SYMBOL:
    case JS_CLASS_DATE:
    case JS_CLASS_BIG_INT:
        return js_dup(JS_VALUE_GET_OBJ(val)->u.object_data);
    default:
        return JS_UNDEFINED;
    }
}

JSValue JS_ToPrimitiveNumber(JSContext *ctx, JSValueConst val)
{
    return JS_ToPrimitive(ctx, val, HINT_NUMBER);
}

JSValue JS_ToPrimitiveString(JSContext *ctx, JSValueConst val)
{
    return JS_ToPrimitive(ctx, val, HINT_STRING);
}

JSValue JS_NewBigInt128(JSContext *ctx, int64_t hi, uint64_t lo)
{
    JSBigInt *r = js_bigint_new(ctx, 4);
    if (!r)
        return JS_EXCEPTION;
    r->tab[0] = lo;
    r->tab[1] = lo >> 32;
    r->tab[2] = hi;
    r->tab[3] = hi >> 32;
    r = js_bigint_normalize(ctx, r);
    if (!r)
        return JS_EXCEPTION;
    return JS_CompactBigInt(ctx, r);
}

int JS_ToBigInt128(JSContext *ctx, int64_t *phi, uint64_t *plo, JSValueConst val1)
{
    JSBigIntBuf buf;
    JSBigInt *p;
    uint32_t w[4], i;
    bool fits;
    JSValue val = JS_ToBigInt(ctx, val1);

    if (JS_IsException(val))
        return -1;
    if (JS_VALUE_GET_TAG(val) == JS_TAG_SHORT_BIG_INT)
        p = js_bigint_set_short(&buf, val);
    else
        p = JS_VALUE_GET_PTR(val);
    fits = p->len <= 4;
    for (i = 0; i < 4; i++)
        w[i] = i < p->len ? p->tab[i] : (js_slimb_t)p->tab[p->len - 1] < 0 ? -1 : 0;
    *plo = w[0] | (uint64_t)w[1] << 32;
    *phi = (int64_t)(w[2] | (uint64_t)w[3] << 32);
    JS_FreeValue(ctx, val);
    return !fits;
}

JSClassID JS_GetTemporalClassID(void)
{
    return JS_CLASS_TEMPORAL;
}

void JS_SetTemporalHostOpaque(JSRuntime *rt, const void *host)
{
    rt->temporal_host = host;
}

const void *JS_GetTemporalHostOpaque(JSRuntime *rt)
{
    return rt->temporal_host;
}

JSClassID JS_GetIntlClassID(void)
{
    return JS_CLASS_INTL;
}

bool JS_SetTimeZone(JSRuntime *rt, const JSTimeZone *zone, void *opaque)
{
    if (rt->zone)
        return false;
    rt->zone = zone;
    rt->zone_opaque = opaque;
    return true;
}

void *JS_GetTimeZoneOpaque(JSRuntime *rt)
{
    return rt->zone_opaque;
}

void JS_SetHasIntl(JSContext *ctx, bool has)
{
    ctx->has_intl = has;
}

/* argv[] is modified if (flags & JS_CALL_FLAG_COPY_ARGV) = 0. */
static JSValue JS_CallConstructorInternal(JSContext *ctx,
                                          JSValueConst func_obj,
                                          JSValueConst new_target,
                                          int argc, JSValueConst *argv,
                                          int flags)
{
    JSObject *p;
    JSFunctionBytecode *b;

    if (js_poll_interrupts(ctx))
        return JS_EXCEPTION;
    flags |= JS_CALL_FLAG_CONSTRUCTOR;
    if (unlikely(JS_VALUE_GET_TAG(func_obj) != JS_TAG_OBJECT))
        return JS_ThrowTypeErrorNotAConstructor(ctx, func_obj);
    p = JS_VALUE_GET_OBJ(func_obj);
    if (unlikely(!p->is_constructor))
        return JS_ThrowTypeErrorNotAConstructor(ctx, func_obj);
    if (unlikely(p->class_id != JS_CLASS_BYTECODE_FUNCTION)) {
        JSClassCall *call_func;
        call_func = ctx->rt->class_array[p->class_id].call;
        if (!call_func)
            return JS_ThrowTypeErrorNotAConstructor(ctx, func_obj);
        return call_func(ctx, func_obj, new_target, argc,
                         argv, flags);
    }

    b = p->u.func.function_bytecode;
    if (b->is_derived_class_constructor) {
        return JS_CallInternal(ctx, func_obj, JS_UNDEFINED, new_target, argc, argv, flags);
    } else {
        JSValue obj, ret;
        JSProperty *pr;
        JSShapeProperty *prs;
        /* legacy constructor behavior */
        if (likely(JS_VALUE_GET_TAG(new_target) == JS_TAG_OBJECT &&
                   JS_VALUE_GET_OBJ(new_target) == p) &&
            (prs = find_own_property(&pr, p, JS_ATOM_prototype)) &&
            !(prs->flags & JS_PROP_TMASK) &&
            JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT) {
            /* new F(): the shape of the new object for the prototype of F */
            JSObject *proto = JS_VALUE_GET_OBJ(pr->u.value);
            JSShape *sh = b->ctor_shape;
            if (unlikely(!sh || sh->proto != proto)) {
                sh = find_hashed_shape_proto(ctx->rt, proto);
                if (sh)
                    js_dup_shape(sh);
                else if (!(sh = js_new_shape(ctx, proto)))
                    return JS_EXCEPTION;
                js_free_shape_null(ctx->rt, b->ctor_shape);
                b->ctor_shape = sh;
            }
            obj = JS_NewObjectFromShape2(ctx, js_dup_shape(sh), JS_CLASS_OBJECT, NULL,
                                         b->ctor_prop_room);
        } else {
            obj = js_create_from_ctor(ctx, new_target, JS_CLASS_OBJECT);
        }
        if (JS_IsException(obj))
            return JS_EXCEPTION;
#ifdef TUXPO_JIT
        /* a constructor with machine code: straight into it */
        if ((uintptr_t)b->jit > 1 && !(flags & JS_CALL_FLAG_COPY_ARGV)) {
            ret = js_jit_call_direct2(ctx, func_obj, obj, new_target, argc, argv, false, flags);
            if (js_is_tail_call(ret))
                ret = js_do_tail_call(ctx);
        } else
#endif
        ret = JS_CallInternal(ctx, func_obj, obj, new_target, argc, argv, flags);
        if (JS_VALUE_GET_TAG(ret) == JS_TAG_OBJECT ||
            JS_IsException(ret)) {
            JS_FreeValue(ctx, obj);
            return ret;
        } else {
            uint32_t n = JS_VALUE_GET_OBJ(obj)->shape->prop_count;
            if (unlikely(n > b->ctor_prop_room))
                b->ctor_prop_room = min_uint32(n, 32);
            JS_FreeValue(ctx, ret);
            return obj;
        }
    }
}

JSValue JS_CallConstructor2(JSContext *ctx, JSValueConst func_obj,
                            JSValueConst new_target,
                            int argc, JSValueConst *argv)
{
    return JS_CallConstructorInternal(ctx, func_obj, new_target,
                                      argc, argv,
                                      JS_CALL_FLAG_COPY_ARGV);
}

JSValue JS_CallConstructor(JSContext *ctx, JSValueConst func_obj,
                           int argc, JSValueConst *argv)
{
    return JS_CallConstructorInternal(ctx, func_obj, func_obj,
                                      argc, argv,
                                      JS_CALL_FLAG_COPY_ARGV);
}

JSValue JS_Invoke(JSContext *ctx, JSValueConst this_val, JSAtom atom,
                  int argc, JSValueConst *argv)
{
    JSValue func_obj;
    func_obj = JS_GetProperty(ctx, this_val, atom);
    if (JS_IsException(func_obj))
        return func_obj;
    return JS_CallFree(ctx, func_obj, this_val, argc, argv);
}

static JSValue JS_InvokeFree(JSContext *ctx, JSValue this_val, JSAtom atom,
                             int argc, JSValueConst *argv)
{
    JSValue res = JS_Invoke(ctx, this_val, atom, argc, argv);
    JS_FreeValue(ctx, this_val);
    return res;
}

