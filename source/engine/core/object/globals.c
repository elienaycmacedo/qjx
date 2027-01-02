/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static JSValue JS_ThrowSyntaxErrorVarRedeclaration(JSContext *ctx, JSAtom prop)
{
    return JS_ThrowSyntaxErrorAtom(ctx, "redeclaration of '%s'", prop);
}

/* the flags of an own property of the global object, which can be exotic: see
   JS_SetGlobalObject(). Return -1, false or true. */
static int js_global_own_flags(JSContext *ctx, JSAtom prop, int *pflags)
{
    JSObject *p = JS_VALUE_GET_OBJ(ctx->global_obj);
    JSShapeProperty *prs;
    JSPropertyDescriptor desc;
    int ret;

    if (unlikely(p->is_exotic)) {
        ret = JS_GetOwnPropertyInternal(ctx, &desc, p, prop);
        if (ret > 0) {
            *pflags = desc.flags;
            js_free_desc(ctx, &desc);
        }
        return ret;
    }
    prs = find_own_property1(p, prop);
    if (!prs)
        return false;
    *pflags = prs->flags;
    return true;
}

/* flags is 0, DEFINE_GLOBAL_LEX_VAR or DEFINE_GLOBAL_FUNC_VAR */
static int JS_CheckDefineGlobalVar(JSContext *ctx, JSAtom prop, int flags)
{
    JSObject *p;
    JSShapeProperty *prs;
    int found, own = 0;

    p = JS_VALUE_GET_OBJ(ctx->global_obj);
    found = js_global_own_flags(ctx, prop, &own);
    if (found < 0)
        return -1;
    /* XXX: should handle JS_PROP_AUTOINIT */
    if (flags & DEFINE_GLOBAL_LEX_VAR) {
        if (found && !(own & JS_PROP_CONFIGURABLE))
            goto fail_redeclaration;
    } else {
        if (!found && !p->extensible)
            goto define_error;
        if (flags & DEFINE_GLOBAL_FUNC_VAR) {
            if (found) {
                if (!(own & JS_PROP_CONFIGURABLE) &&
                    ((own & JS_PROP_TMASK) == JS_PROP_GETSET ||
                     ((own & (JS_PROP_WRITABLE | JS_PROP_ENUMERABLE)) !=
                      (JS_PROP_WRITABLE | JS_PROP_ENUMERABLE)))) {
                define_error:
                    JS_ThrowTypeErrorAtom(ctx, "cannot define variable '%s'",
                                          prop);
                    return -1;
                }
            }
        }
    }
    /* check if there already is a lexical declaration */
    p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    prs = find_own_property1(p, prop);
    if (prs) {
    fail_redeclaration:
        JS_ThrowSyntaxErrorVarRedeclaration(ctx, prop);
        return -1;
    }
    return 0;
}

/* def_flags is (0, DEFINE_GLOBAL_LEX_VAR) |
   JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE */
static int JS_DefineGlobalVar(JSContext *ctx, JSAtom prop, int def_flags)
{
    JSObject *p;
    JSShapeProperty *prs;
    JSProperty *pr;
    JSValue val;
    int flags;

    if (def_flags & DEFINE_GLOBAL_LEX_VAR) {
        p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
        flags = JS_PROP_ENUMERABLE | (def_flags & JS_PROP_WRITABLE) |
            JS_PROP_CONFIGURABLE;
        val = JS_UNINITIALIZED;
    } else {
        p = JS_VALUE_GET_OBJ(ctx->global_obj);
        flags = JS_PROP_ENUMERABLE | JS_PROP_WRITABLE |
            (def_flags & JS_PROP_CONFIGURABLE);
        val = JS_UNDEFINED;
        if (unlikely(p->is_exotic)) {
            int own, found = js_global_own_flags(ctx, prop, &own);
            if (found)
                return found < 0 ? -1 : 0;
            flags |= JS_PROP_CONFIGURABLE; /* as V8 does with the object of node:vm */
            return JS_DefineProperty(ctx, ctx->global_obj, prop, val, JS_UNDEFINED, JS_UNDEFINED,
                                     flags | JS_PROP_HAS_VALUE | JS_PROP_HAS_CONFIGURABLE |
                                     JS_PROP_HAS_WRITABLE | JS_PROP_HAS_ENUMERABLE) < 0 ? -1 : 0;
        }
    }
    prs = find_own_property1(p, prop);
    if (prs)
        return 0;
    if (!p->extensible)
        return 0;
    pr = add_property(ctx, p, prop, flags);
    if (unlikely(!pr))
        return -1;
    pr->u.value = val;
    return 0;
}

/* 'def_flags' is 0 or JS_PROP_CONFIGURABLE. */
static int JS_DefineGlobalFunction(JSContext *ctx, JSAtom prop,
                                   JSValue func, int def_flags)
{
    int flags, found, own = 0;

    found = js_global_own_flags(ctx, prop, &own);
    if (found < 0)
        return -1;
    flags = JS_PROP_HAS_VALUE;
    if (!JS_VALUE_GET_OBJ(ctx->global_obj)->is_exotic)
        flags |= JS_PROP_THROW;
    else
        def_flags |= JS_PROP_CONFIGURABLE;
    if (!found || (own & JS_PROP_CONFIGURABLE)) {
        flags |= JS_PROP_ENUMERABLE | JS_PROP_WRITABLE | def_flags |
            JS_PROP_HAS_CONFIGURABLE | JS_PROP_HAS_WRITABLE | JS_PROP_HAS_ENUMERABLE;
    }
    if (JS_DefineProperty(ctx, ctx->global_obj, prop, func,
                          JS_UNDEFINED, JS_UNDEFINED, flags) < 0)
        return -1;
    return 0;
}

static JSValue JS_GetGlobalVar(JSContext *ctx, JSAtom prop,
                               bool throw_ref_error)
{
    JSObject *p;
    JSShapeProperty *prs;
    JSProperty *pr;

    /* no exotic behavior is possible in global_var_obj */
    p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        /* XXX: should handle JS_PROP_TMASK properties */
        if (unlikely(JS_IsUninitialized(pr->u.value)))
            return JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
        return js_dup(pr->u.value);
    }

    /* fast path */
    p = JS_VALUE_GET_OBJ(ctx->global_obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        if (likely((prs->flags & JS_PROP_TMASK) == 0))
            return js_dup(pr->u.value);
    }
    if (unlikely(p->is_exotic) && throw_ref_error) {
        /* get_property() of the class cannot say that there is none */
        JSValue val = JS_GetProperty(ctx, ctx->global_obj, prop);
        int ret;
        if (!JS_IsUndefined(val))
            return val;
        ret = JS_HasProperty(ctx, ctx->global_obj, prop);
        if (ret < 0)
            return JS_EXCEPTION;
        return ret ? JS_UNDEFINED : JS_ThrowReferenceErrorNotDefined(ctx, prop);
    }
    return JS_GetPropertyInternal(ctx, ctx->global_obj, prop,
                                 ctx->global_obj, throw_ref_error);
}

/* The inline cache of a get_var, get_var_undef or put_var site, at off, the offset of
   the byte after the instruction: either b->ic[off] is 1 + the index of a property of
   the global object, or it is 0 and the two bytes of the operand, b->ic[off - 4] and
   b->ic[off - 3], hold 1 + the index of a global lexical variable (let, const, class),
   little endian, or 0. Properties of global_var_obj are never deleted, so an index
   stays valid once its atom matches. */
static inline unsigned global_lex_ic(const uint8_t *ic)
{
    return ic[-4] | (ic[-3] << 8);
}

/* get_global_var_ic() for a global lexical variable: ic[0] is 0 */
static inline __attribute__((always_inline)) bool
get_global_lex_ic(JSContext *ctx, const uint8_t *ic, JSAtom atom, JSValue *pval)
{
    JSObject *lex = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    JSShape *sh = lex->shape;
    unsigned g = global_lex_ic(ic);

    if (g - 1 >= (unsigned)sh->prop_count)
        return false;
    if (get_shape_prop(sh)[g - 1].atom != atom)
        return false;
    if (unlikely(JS_IsUninitialized(lex->prop[g - 1].u.value)))
        return false;
    *pval = js_dup(lex->prop[g - 1].u.value);
    return true;
}

/* the value of the global variable that the site's cache names, if the guess holds:
   a data property of the global object that no global lexical variable hides, or an
   initialized global lexical variable */
static inline __attribute__((always_inline)) bool
get_global_var_ic(JSContext *ctx, const uint8_t *ic, JSAtom atom, JSValue *pval)
{
    unsigned g = ic[0];
    JSObject *p = JS_VALUE_GET_OBJ(ctx->global_obj);
    JSShape *sh = p->shape;
    JSObject *lex;
    JSShapeProperty *prs;
    JSProperty *pr;

    if (likely(g - 1 < (unsigned)sh->prop_count)) {
        prs = &get_shape_prop(sh)[g - 1];
        if (prs->atom != atom || (prs->flags & JS_PROP_TMASK))
            return false;
        lex = JS_VALUE_GET_OBJ(ctx->global_var_obj);
        if (lex->shape->prop_count != 0 && find_own_property(&pr, lex, atom))
            return false;
        *pval = js_dup(p->prop[g - 1].u.value);
        return true;
    }
    if (g == 0)
        return get_global_lex_ic(ctx, ic, atom, pval);
    return false;
}

/* records in the site's inline cache where OP_get_var or OP_put_var just found the
   variable (see get_global_var_ic()); pc is just after the instruction */
static no_inline void get_global_var_ic_record(JSContext *ctx, JSFunctionBytecode *b,
                                               const uint8_t *pc, JSAtom atom)
{
    JSObject *p = JS_VALUE_GET_OBJ(ctx->global_obj);
    JSObject *lex = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    JSShapeProperty *prs;
    JSProperty *pr;
    uint32_t idx, off = pc - b->byte_code_buf;
    bool is_lex;

    prs = NULL;
    if (lex->shape->prop_count != 0)
        prs = find_own_property(&pr, lex, atom);
    is_lex = prs != NULL;
    if (is_lex) {
        idx = prs - get_shape_prop(lex->shape);
        if (idx >= 0xffff)
            return;
    } else {
        if (p->is_exotic)
            return;
        prs = find_own_property(&pr, p, atom);
        if (!prs || (prs->flags & JS_PROP_TMASK))
            return;
        idx = prs - get_shape_prop(p->shape);
        if (idx >= 254)
            return;
    }
    if (!b->ic) {
        b->ic = js_mallocz_rt(ctx->rt, b->byte_code_len + 1);
        if (!b->ic)
            return;
    }
    if (is_lex) {
        b->ic[off] = 0;
        b->ic[off - 4] = idx + 1;
        b->ic[off - 3] = (idx + 1) >> 8;
    } else {
        b->ic[off] = idx + 1;
    }
}

/* construct a reference to a global variable */
static int JS_GetGlobalVarRef(JSContext *ctx, JSAtom prop, JSValue *sp)
{
    JSObject *p;
    JSShapeProperty *prs;
    JSProperty *pr;

    /* no exotic behavior is possible in global_var_obj */
    p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        /* XXX: should handle JS_PROP_AUTOINIT properties? */
        /* XXX: conformance: do these tests in
           OP_put_var_ref/OP_get_var_ref ? */
        if (unlikely(JS_IsUninitialized(pr->u.value))) {
            JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
            return -1;
        }
        if (unlikely(!(prs->flags & JS_PROP_WRITABLE))) {
            return JS_ThrowTypeErrorReadOnly(ctx, JS_PROP_THROW, prop);
        }
        sp[0] = js_dup(ctx->global_var_obj);
    } else {
        int ret;
        ret = JS_HasProperty(ctx, ctx->global_obj, prop);
        if (ret < 0)
            return -1;
        if (ret) {
            sp[0] = js_dup(ctx->global_obj);
        } else {
            sp[0] = JS_UNDEFINED;
        }
    }
    sp[1] = JS_AtomToValue(ctx, prop);
    return 0;
}

/* flags of OP_check_define_var: the global variable is an assignment target */
#define CHECK_LHS_GLOBAL_VAR 0xff

/* return whether the global variable exists, < 0 if exception */
static int JS_CheckGlobalVar(JSContext *ctx, JSAtom prop)
{
    JSProperty *pr;

    if (find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->global_var_obj), prop) ||
        find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->global_obj), prop))
        return true;
    return JS_HasProperty(ctx, ctx->global_obj, prop);
}

/* flag = 0: normal variable write
   flag = 1: initialize lexical variable
*/
static inline int JS_SetGlobalVar(JSContext *ctx, JSAtom prop, JSValue val,
                                  int flag)
{
    JSObject *p;
    JSShapeProperty *prs;
    JSProperty *pr;
    int ret;

    /* no exotic behavior is possible in global_var_obj */
    p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        /* XXX: should handle JS_PROP_AUTOINIT properties? */
        if (flag != 1) {
            if (unlikely(JS_IsUninitialized(pr->u.value))) {
                JS_FreeValue(ctx, val);
                JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
                return -1;
            }
            if (unlikely(!(prs->flags & JS_PROP_WRITABLE))) {
                JS_FreeValue(ctx, val);
                return JS_ThrowTypeErrorReadOnly(ctx, JS_PROP_THROW, prop);
            }
        }
        set_value(ctx, &pr->u.value, val);
        return 0;
    }

    p = JS_VALUE_GET_OBJ(ctx->global_obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        if (likely((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE |
                                  JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
            /* fast path */
            set_value(ctx, &pr->u.value, val);
            return 0;
        }
    }
    /* slow path */
    ret = JS_HasProperty(ctx, ctx->global_obj, prop);
    if (ret < 0) {
        JS_FreeValue(ctx, val);
        return -1;
    }
    if (ret == 0 && is_strict_mode(ctx)) {
        JS_FreeValue(ctx, val);
        JS_ThrowReferenceErrorNotDefined(ctx, prop);
        return -1;
    }
    return JS_SetPropertyInternal(ctx, ctx->global_obj, prop, val,
                                  JS_PROP_THROW_STRICT);
}

/* return -1, false or true */
static int JS_DeleteGlobalVar(JSContext *ctx, JSAtom prop)
{
    JSProperty *pr;
    JSObject *p;

    /* 9.1.1.4.7 DeleteBinding ( N ) */
    p = JS_VALUE_GET_OBJ(ctx->global_var_obj);
    if (find_own_property(&pr, p, prop))
        return false; /* lexical variables cannot be deleted */
    p = JS_VALUE_GET_OBJ(ctx->global_obj);
    return delete_property(ctx, p, prop);
}

/* return -1, false or true. return false if not configurable or
   invalid object. return -1 in case of exception.
   flags can be 0, JS_PROP_THROW or JS_PROP_THROW_STRICT */
int JS_DeleteProperty(JSContext *ctx, JSValueConst obj, JSAtom prop, int flags)
{
    JSValue obj1;
    JSObject *p;
    int res;

    obj1 = JS_ToObject(ctx, obj);
    if (JS_IsException(obj1))
        return -1;
    p = JS_VALUE_GET_OBJ(obj1);
    res = delete_property(ctx, p, prop);
    JS_FreeValue(ctx, obj1);
    if (res != false)
        return res;
    if ((flags & JS_PROP_THROW) ||
        ((flags & JS_PROP_THROW_STRICT) && is_strict_mode(ctx))) {
        JS_ThrowTypeError(ctx, "Unable to delete property.");
        return -1;
    }
    return false;
}

int JS_DeletePropertyInt64(JSContext *ctx, JSValueConst obj, int64_t idx, int flags)
{
    JSAtom prop;
    int res;

    if ((uint64_t)idx <= JS_ATOM_MAX_INT) {
        /* fast path for fast arrays */
        return JS_DeleteProperty(ctx, obj, __JS_AtomFromUInt32(idx), flags);
    }
    prop = JS_NewAtomInt64(ctx, idx);
    if (prop == JS_ATOM_NULL)
        return -1;
    res = JS_DeleteProperty(ctx, obj, prop, flags);
    JS_FreeAtom(ctx, prop);
    return res;
}

bool JS_IsFunction(JSContext *ctx, JSValueConst val)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(val);
    switch(p->class_id) {
    case JS_CLASS_BYTECODE_FUNCTION:
        return true;
    case JS_CLASS_PROXY:
        return p->u.proxy_data->is_func;
    default:
        return (ctx->rt->class_array[p->class_id].call != NULL);
    }
}

bool JS_IsAsyncFunction(JSValueConst val)
{
    return JS_CLASS_ASYNC_FUNCTION == JS_GetClassID(val);
}

static bool JS_IsCFunction(JSContext *ctx, JSValueConst val, JSCFunction *func,
                           int magic)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(val);
    if (p->class_id == JS_CLASS_C_FUNCTION)
        return (p->u.cfunc.c_function.generic == func && p->u.cfunc.magic == magic);
    else
        return false;
}

bool JS_IsConstructor(JSContext *ctx, JSValueConst val)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(val);
    return p->is_constructor;
}

bool JS_SetConstructorBit(JSContext *ctx, JSValueConst func_obj, bool val)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(func_obj) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(func_obj);
    p->is_constructor = val;
    return true;
}

bool JS_IsRegExp(JSValueConst val)
{
    return JS_CLASS_REGEXP == JS_GetClassID(val);
}

bool JS_IsMap(JSValueConst val)
{
    return JS_CLASS_MAP == JS_GetClassID(val);
}

bool JS_IsSet(JSValueConst val)
{
    return JS_CLASS_SET == JS_GetClassID(val);
}

bool JS_IsWeakRef(JSValueConst val)
{
    return JS_CLASS_WEAK_REF == JS_GetClassID(val);
}

bool JS_IsWeakSet(JSValueConst val)
{
    return JS_CLASS_WEAKSET == JS_GetClassID(val);
}

bool JS_IsWeakMap(JSValueConst val)
{
    return JS_CLASS_WEAKMAP == JS_GetClassID(val);
}

bool JS_IsDataView(JSValueConst val)
{
    return JS_CLASS_DATAVIEW == JS_GetClassID(val);
}

bool JS_IsError(JSValueConst val)
{
    switch (JS_GetClassID(val)) {
    case JS_CLASS_ERROR:
    case JS_CLASS_DOM_EXCEPTION: // per spec: has an [[ErrorData]] slot
        return true;
    default:
        return false;
    }
}

/* used to avoid catching interrupt exceptions */
bool JS_IsUncatchableError(JSValueConst val)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(val);
    return p->class_id == JS_CLASS_ERROR && p->is_uncatchable_error;
}

static void js_set_uncatchable_error(JSValueConst val, bool flag)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return;
    p = JS_VALUE_GET_OBJ(val);
    if (p->class_id == JS_CLASS_ERROR)
        p->is_uncatchable_error = flag;
}

void JS_SetUncatchableError(JSContext *ctx, JSValueConst val)
{
    js_set_uncatchable_error(val, true);
}

void JS_ClearUncatchableError(JSContext *ctx, JSValueConst val)
{
    js_set_uncatchable_error(val, false);
}

void JS_ResetUncatchableError(JSContext *ctx)
{
    js_set_uncatchable_error(ctx->rt->current_exception, false);
}

int JS_SetOpaque(JSValueConst obj, void *opaque)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        p = JS_VALUE_GET_OBJ(obj);
        // User code can't set the opaque of internal objects.
        if (p->class_id >= JS_CLASS_INTL) {
            p->u.opaque = opaque;
            return 0;
        }
    }

    return -1;
}

/* |obj| must be a JSObject of an internal class. */
static void JS_SetOpaqueInternal(JSValueConst obj, void *opaque)
{
    JSObject *p;
    assert(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT);
    p = JS_VALUE_GET_OBJ(obj);
    assert(p->class_id < JS_CLASS_INIT_COUNT);
    p->u.opaque = opaque;
}

/* return NULL if not an object of class class_id */
void *JS_GetOpaque(JSValueConst obj, JSClassID class_id)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return NULL;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != class_id)
        return NULL;
    return p->u.opaque;
}

void *JS_GetOpaque2(JSContext *ctx, JSValueConst obj, JSClassID class_id)
{
    void *p = JS_GetOpaque(obj, class_id);
    if (unlikely(!p)) {
        js_throw_invalid_class(ctx, obj, class_id);
    }
    return p;
}

void *JS_GetAnyOpaque(JSValueConst obj, JSClassID *class_id)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) {
        *class_id = 0;
        return NULL;
    }
    p = JS_VALUE_GET_OBJ(obj);
    *class_id = p->class_id;
    return p->u.opaque;
}

static JSValue JS_ToPrimitiveFree(JSContext *ctx, JSValue val, int hint)
{
    int i;
    bool force_ordinary;

    JSAtom method_name;
    JSValue method, ret;
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT)
        return val;
    force_ordinary = hint & HINT_FORCE_ORDINARY;
    hint &= ~HINT_FORCE_ORDINARY;
    if (!force_ordinary) {
        method = JS_GetProperty(ctx, val, JS_ATOM_Symbol_toPrimitive);
        if (JS_IsException(method))
            goto exception;
        /* ECMA says *If exoticToPrim is not undefined* but tests in
           test262 use null as a non callable converter */
        if (!JS_IsUndefined(method) && !JS_IsNull(method)) {
            JSAtom atom;
            JSValue arg;
            switch(hint) {
            case HINT_STRING:
                atom = JS_ATOM_string;
                break;
            case HINT_NUMBER:
                atom = JS_ATOM_number;
                break;
            default:
            case HINT_NONE:
                atom = JS_ATOM_default;
                break;
            }
            arg = JS_AtomToString(ctx, atom);
            ret = JS_CallFree(ctx, method, val, 1, vc(&arg));
            JS_FreeValue(ctx, arg);
            if (JS_IsException(ret))
                goto exception;
            JS_FreeValue(ctx, val);
            if (JS_VALUE_GET_TAG(ret) != JS_TAG_OBJECT)
                return ret;
            JS_FreeValue(ctx, ret);
            return JS_ThrowTypeError(ctx, "No default value");
        }
    }
    if (hint != HINT_STRING)
        hint = HINT_NUMBER;
    for(i = 0; i < 2; i++) {
        if ((i ^ hint) == 0) {
            method_name = JS_ATOM_toString;
        } else {
            method_name = JS_ATOM_valueOf;
        }
        method = JS_GetProperty(ctx, val, method_name);
        if (JS_IsException(method))
            goto exception;
        if (JS_IsFunction(ctx, method)) {
            ret = JS_CallFree(ctx, method, val, 0, NULL);
            if (JS_IsException(ret))
                goto exception;
            if (JS_VALUE_GET_TAG(ret) != JS_TAG_OBJECT) {
                JS_FreeValue(ctx, val);
                return ret;
            }
            JS_FreeValue(ctx, ret);
        } else {
            JS_FreeValue(ctx, method);
        }
    }
    JS_ThrowTypeError(ctx, "No default value");
exception:
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static JSValue JS_ToPrimitive(JSContext *ctx, JSValueConst val, int hint)
{
    return JS_ToPrimitiveFree(ctx, js_dup(val), hint);
}

void JS_SetIsHTMLDDA(JSContext *ctx, JSValueConst obj)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return;
    p = JS_VALUE_GET_OBJ(obj);
    p->is_HTMLDDA = true;
}

static inline bool JS_IsHTMLDDA(JSContext *ctx, JSValueConst obj)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return false;
    p = JS_VALUE_GET_OBJ(obj);
    return p->is_HTMLDDA;
}

static int JS_ToBoolFree(JSContext *ctx, JSValue val)
{
    uint32_t tag = JS_VALUE_GET_TAG(val);
    switch(tag) {
    case JS_TAG_INT:
        return JS_VALUE_GET_INT(val) != 0;
    case JS_TAG_BOOL:
    case JS_TAG_NULL:
    case JS_TAG_UNDEFINED:
        return JS_VALUE_GET_INT(val);
    case JS_TAG_EXCEPTION:
        return -1;
    case JS_TAG_STRING:
        {
            bool ret = JS_VALUE_GET_STRING(val)->len != 0;
            JS_FreeValue(ctx, val);
            return ret;
        }
    case JS_TAG_STRING_ROPE:
        {
            bool ret = JS_VALUE_GET_STRING_ROPE(val)->len != 0;
            JS_FreeValue(ctx, val);
            return ret;
        }
    case JS_TAG_SHORT_BIG_INT:
        return JS_VALUE_GET_SHORT_BIG_INT(val) != 0;
    case JS_TAG_BIG_INT:
        {
            JSBigInt *p = JS_VALUE_GET_PTR(val);
            bool ret;
            int i;

            /* fail safe: we assume it is not necessarily
                normalized. Beginning from the MSB ensures that the
                test is fast. */
            ret = false;
            for(i = p->len - 1; i >= 0; i--) {
                if (p->tab[i] != 0) {
                    ret = true;
                    break;
                }
            }
            JS_FreeValue(ctx, val);
            return ret;
        }
    case JS_TAG_OBJECT:
        {
            JSObject *p = JS_VALUE_GET_OBJ(val);
            bool ret = !p->is_HTMLDDA;
            JS_FreeValue(ctx, val);
            return ret;
        }
        break;
    default:
        if (JS_TAG_IS_FLOAT64(tag)) {
            double d = JS_VALUE_GET_FLOAT64(val);
            return !isnan(d) && d != 0;
        } else {
            JS_FreeValue(ctx, val);
            return true;
        }
    }
}

int JS_ToBool(JSContext *ctx, JSValueConst val)
{
    return JS_ToBoolFree(ctx, js_dup(val));
}

