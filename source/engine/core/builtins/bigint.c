/* Part of tuxpo.c (MIT license, see tuxpo.c): compiles only inside tuxpo.c, which
 * includes its parts in order as one compilation unit. */
static JSValue JS_ToBigIntCtorFree(JSContext *ctx, JSValue val)
{
    uint32_t tag;

 redo:
    tag = JS_VALUE_GET_NORM_TAG(val);
    switch(tag) {
    case JS_TAG_INT:
    case JS_TAG_BOOL:
        val = JS_NewBigInt64(ctx, JS_VALUE_GET_INT(val));
        break;
    case JS_TAG_SHORT_BIG_INT:
    case JS_TAG_BIG_INT:
        break;
    case JS_TAG_FLOAT64:
        {
            double d = JS_VALUE_GET_FLOAT64(val);
            JSBigInt *r;
            int res;
            r = js_bigint_from_float64(ctx, &res, d);
            if (!r) {
                if (res == 0) {
                    val = JS_EXCEPTION;
                } else if (res == 1) {
                    val = JS_ThrowRangeError(ctx, "Not an integer");
                } else {
                    val = JS_ThrowRangeError(ctx, "Not an integer");                }
            } else {
                val = JS_CompactBigInt(ctx, r);
            }
        }
        break;
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        val = JS_StringToBigIntErr(ctx, val);
        break;
    case JS_TAG_OBJECT:
        val = JS_ToPrimitiveFree(ctx, val, HINT_NUMBER);
        if (JS_IsException(val))
            break;
        goto redo;
    case JS_TAG_NULL:
    case JS_TAG_UNDEFINED:
    default:
        JS_FreeValue(ctx, val);
        return JS_ThrowTypeError(ctx, "Invalid argument type in ToBigInt operation");
    }
    return val;
}

static JSValue js_bigint_constructor(JSContext *ctx,
                                     JSValueConst new_target,
                                     int argc, JSValueConst *argv)
{
    if (!JS_IsUndefined(new_target))
        return JS_ThrowTypeErrorNotAConstructor(ctx, new_target);
    return JS_ToBigIntCtorFree(ctx, js_dup(argv[0]));
}

static JSValue js_thisBigIntValue(JSContext *ctx, JSValueConst this_val)
{
    if (JS_IsBigInt(this_val))
        return js_dup(this_val);

    if (JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT) {
        JSObject *p = JS_VALUE_GET_OBJ(this_val);
        if (p->class_id == JS_CLASS_BIG_INT) {
            if (JS_IsBigInt(p->u.object_data))
                return js_dup(p->u.object_data);
        }
    }
    return JS_ThrowTypeError(ctx, "'this' value must be a BigInt or BigIntObject");
}

static JSValue js_bigint_toString(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    JSValue val;
    int base;
    JSValue ret;

    val = js_thisBigIntValue(ctx, this_val);
    if (JS_IsException(val))
        return val;
    if (argc == 0 || JS_IsUndefined(argv[0])) {
        base = 10;
    } else {
        base = js_get_radix(ctx, argv[0]);
        if (base < 0)
            goto fail;
    }
    ret = js_bigint_to_string1(ctx, val, base);
    JS_FreeValue(ctx, val);
    return ret;
 fail:
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static JSValue js_bigint_valueOf(JSContext *ctx, JSValueConst this_val,
                                 int argc, JSValueConst *argv)
{
    return js_thisBigIntValue(ctx, this_val);
}

static JSValue js_bigint_asUintN(JSContext *ctx,
                                  JSValueConst this_val,
                                  int argc, JSValueConst *argv, int asIntN)
{
    uint64_t bits;
    JSValue res, a;

    if (JS_IsNumber(argv[0]) && (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT ? JS_VALUE_GET_INT(argv[0]) < 0 :
                                 JS_VALUE_GET_FLOAT64(argv[0]) <= -1))
        return JS_ThrowRangeError(ctx, "number of bits cannot be negative");
    if (JS_ToIndex(ctx, &bits, argv[0]))
        return JS_EXCEPTION;
    a = JS_ToBigInt(ctx, argv[1]);
    if (JS_IsException(a))
        return JS_EXCEPTION;
    if (bits == 0) {
        JS_FreeValue(ctx, a);
        res = __JS_NewShortBigInt(ctx, 0);
    } else if (JS_VALUE_GET_TAG(a) == JS_TAG_SHORT_BIG_INT) {
        /* fast case */
        js_slimb_t sv = JS_VALUE_GET_SHORT_BIG_INT(a);
        if (bits >= JS_SHORT_BIG_INT_BITS && (asIntN || sv >= 0)) {
            res = a;
        } else if (bits < JS_SHORT_BIG_INT_BITS) {
            uint64_t v;
            int shift;
            shift = 64 - bits;
            v = sv;
            v = v << shift;
            if (asIntN)
                v = (int64_t)v >> shift;
            else
                v = v >> shift;
            res = __JS_NewShortBigInt(ctx, v);
        } else {
            JSBigInt *r;
            uint64_t len64 = (bits + JS_LIMB_BITS - 1) / JS_LIMB_BITS;
            int len, shift, i;

            if (len64 > JS_BIGINT_MAX_SIZE) {
                JS_FreeValue(ctx, a);
                return JS_ThrowRangeError(ctx, "Out of memory: BigInt generated from this operation is too big");
            }
            len = len64;
            r = js_bigint_new(ctx, len);
            if (!r) {
                JS_FreeValue(ctx, a);
                return JS_EXCEPTION;
            }
            r->len = len;
            r->tab[0] = sv;
            for(i = 1; i < len; i++)
                r->tab[i] = -1;
            shift = (-bits) & (JS_LIMB_BITS - 1);
            r->tab[len - 1] = (r->tab[len - 1] << shift) >> shift;
            r = js_bigint_extend(ctx, r, 0);
            JS_FreeValue(ctx, a);
            if (!r)
                return JS_EXCEPTION;
            res = JS_CompactBigInt(ctx, r);
        }
    } else {
        JSBigInt *r, *p = JS_VALUE_GET_PTR(a);
        int is_neg = js_bigint_sign(p);
        if (bits >= (uint64_t)p->len * JS_LIMB_BITS &&
            (asIntN || !is_neg)) {
            res = a;
        } else {
            uint64_t len64 = (bits + JS_LIMB_BITS - 1) / JS_LIMB_BITS;
            int len, shift, i;
            js_limb_t v;
            if (len64 > JS_BIGINT_MAX_SIZE) {
                JS_FreeValue(ctx, a);
                return JS_ThrowRangeError(ctx, "Out of memory: BigInt generated from this operation is too big");
            }
            len = len64;
            r = js_bigint_new(ctx, len);
            if (!r) {
                JS_FreeValue(ctx, a);
                return JS_EXCEPTION;
            }
            r->len = len;
            for(i = 0; i < len - 1; i++)
                r->tab[i] = i < p->len ? p->tab[i] : -is_neg;
            shift = (-bits) & (JS_LIMB_BITS - 1);
            /* 0 <= shift <= JS_LIMB_BITS - 1 */
            v = (len - 1 < p->len ? p->tab[len - 1] : -is_neg) << shift;
            if (asIntN)
                v = (js_slimb_t)v >> shift;
            else
                v = v >> shift;
            r->tab[len - 1] = v;
            if (!asIntN)
                r = js_bigint_extend(ctx, r, 0);
            if (!r) {
                JS_FreeValue(ctx, a);
                return JS_EXCEPTION;
            }
            r = js_bigint_normalize(ctx, r);
            JS_FreeValue(ctx, a);
            res = JS_CompactBigInt(ctx, r);
        }
    }
    return res;
}

static const JSCFunctionListEntry js_bigint_funcs[] = {
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_asUintN], 2, js_bigint_asUintN, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_asIntN], 2, js_bigint_asUintN, 1 ),
};

static const JSCFunctionListEntry js_bigint_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_toString], 0, js_bigint_toString ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_valueOf], 0, js_bigint_valueOf ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "BigInt", JS_PROP_CONFIGURABLE ),
};

int JS_AddIntrinsicBigInt(JSContext *ctx)
{
    JSValue obj1;

    obj1 = JS_NewCConstructor(ctx, JS_CLASS_BIG_INT, "BigInt",
                              js_bigint_constructor, 1, JS_CFUNC_constructor_or_func, 0,
                              JS_UNDEFINED,
                              js_bigint_funcs, countof(js_bigint_funcs),
                              js_bigint_proto_funcs, countof(js_bigint_proto_funcs),
                              0);
    if (JS_IsException(obj1))
        return -1;
    JS_FreeValue(ctx, obj1);
    return 0;
}

static const char * const native_error_name[JS_NATIVE_ERROR_COUNT] = {
    "EvalError", "RangeError", "ReferenceError",
    "SyntaxError", "TypeError", "URIError",
    "InternalError", "AggregateError",
    "SuppressedError",
};

/* 'message' or 'stack' of an error, only if it is a data property of its own;
   JS_UNDEFINED if there is none */
static JSValue js_error_own_text(JSContext *ctx, JSObject *p, JSAtom prop)
{
    JSPropertyDescriptor desc;
    JSValue val;
    int ret;

    ret = JS_GetOwnPropertyInternal(ctx, &desc, p, prop);
    if (ret < 0)
        return JS_EXCEPTION;
    if (ret == 0)
        return JS_UNDEFINED;
    val = JS_UNDEFINED;
    if (!(desc.flags & JS_PROP_GETSET))
        val = JS_ToString(ctx, desc.value);
    js_free_desc(ctx, &desc);
    return val;
}

/* structured clone, as in Bun: the type comes from 'name', and only 'message'
   and 'stack' go with it */
static int JS_WriteError(BCWriterState *s, JSObject *p)
{
    JSContext *ctx = s->ctx;
    JSValue val;
    const char *name;
    int kind, ret;

    val = JS_GetProperty(ctx, JS_MKPTR(JS_TAG_OBJECT, p), JS_ATOM_name);
    if (JS_IsException(val))
        return -1;
    kind = JS_PLAIN_ERROR;
    if (JS_IsString(val)) {
        name = JS_ToCString(ctx, val);
        if (!name) {
            JS_FreeValue(ctx, val);
            return -1;
        }
        for (kind = 0; kind <= JS_URI_ERROR; kind++) {
            if (!strcmp(name, native_error_name[kind]))
                break;
        }
        if (kind > JS_URI_ERROR)
            kind = JS_PLAIN_ERROR;
        JS_FreeCString(ctx, name);
    }
    JS_FreeValue(ctx, val);
    bc_put_u8(s, BC_TAG_ERROR);
    bc_put_u8(s, kind);
    val = js_error_own_text(ctx, p, JS_ATOM_message);
    if (JS_IsException(val))
        return -1;
    ret = JS_WriteObjectRec(s, val);
    JS_FreeValue(ctx, val);
    if (ret)
        return -1;
    val = js_error_own_text(ctx, p, JS_ATOM_stack);
    if (JS_IsException(val))
        return -1;
    if (JS_IsUndefined(val) && JS_IsString(p->u.object_data))
        val = js_dup(p->u.object_data);
    ret = JS_WriteObjectRec(s, val);
    JS_FreeValue(ctx, val);
    return ret;
}

static JSValue JS_ReadError(BCReaderState *s)
{
    JSContext *ctx = s->ctx;
    JSValue obj, val;
    uint8_t kind;

    if (bc_get_u8(s, &kind))
        return JS_EXCEPTION;
    if (kind > JS_PLAIN_ERROR)
        return JS_ThrowSyntaxError(ctx, "invalid error type");
    obj = JS_NewObjectProtoClass(ctx, kind == JS_PLAIN_ERROR ?
                                 ctx->class_proto[JS_CLASS_ERROR] :
                                 ctx->native_error_proto[kind],
                                 JS_CLASS_ERROR);
    if (JS_IsException(obj))
        return obj;
    if (BC_add_object_ref(s, obj))
        goto fail;
    val = JS_ReadObjectRec(s);
    if (JS_IsException(val))
        goto fail;
    if (!JS_IsUndefined(val) &&
        JS_DefinePropertyValue(ctx, obj, JS_ATOM_message, val,
                               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        goto fail;
    val = JS_ReadObjectRec(s);
    if (JS_IsException(val))
        goto fail;
    if (JS_IsString(val) && ctx->rt->own_error_stack) {
        if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_stack, val,
                                   JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
            goto fail;
    } else {
        JSObject *p = JS_VALUE_GET_OBJ(obj);
        JS_FreeValue(ctx, p->u.object_data);
        p->u.object_data = val;
    }
    return obj;
 fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

