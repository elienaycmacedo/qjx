/*
 * quickts: decorators, the run time part. See quickts_decorator.h for the
 * part that is in the parser.
 *
 * A class with decorators has a hidden variable that holds a function, made
 * by js_ts_decorators(). The class code calls it with
 *
 *     (value, index, operation, self)
 *
 * and its data is an array with what has to be remembered between the
 * evaluation of the class and the construction of its instances: one record
 * for each decorated member, and the functions given to addInitializer().
 * Everything is kept in plain arrays for the garbage collector's sake; no
 * user code can reach them.
 *
 * This is the 2023-11 version of the TC39 proposal, as Bun, esbuild and
 * TypeScript 5 implement it.
 *
 * Included from core/object/closures.c, a part of wirch.c.
 */

typedef enum {
    TS_DECO_ADD,            /* start record `index`; value: its decorators */
    TS_DECO_SET,            /* record[slot] = value */
    TS_DECO_GET,            /* record[slot] */
    TS_DECO_CLASS_DECS,     /* value: the decorators of the class */
    TS_DECO_APPLY,          /* decorate the members; value: the class */
    TS_DECO_APPLY_CLASS,    /* value: the class, self: its name; -> class */
    TS_DECO_INIT,           /* the initial value of a field or accessor */
    TS_DECO_EXTRA,          /* addInitializer() of a field or accessor */
    TS_DECO_EXTRA_METHODS,  /* idem, of the methods; index: static */
    TS_DECO_EXTRA_CLASS,    /* idem, of the class, which is `self` */
} TSDecoOp;

/* the slot goes with TS_DECO_SET and TS_DECO_GET */
#define TS_DECO_OP(op, slot) ((op) | (slot) << 8)

/* A record */
typedef enum {
    TS_REC_DECORATORS,
    TS_REC_FLAGS,           /* TSDecoKind and TS_DECO_* flags, 0: none */
    TS_REC_KEY,
    TS_REC_FN,              /* private method, getter, setter; get of accessor */
    TS_REC_FN2,             /* private accessor: set */
    TS_REC_HAS,             /* private: the functions of context.access */
    TS_REC_ACCESS_GET,
    TS_REC_ACCESS_SET,
    TS_REC_INIT,            /* functions that change the initial value */
    TS_REC_EXTRA,           /* functions given to addInitializer() */
} TSRecordSlot;

typedef enum {
    TS_DECO_CLASS,
    TS_DECO_METHOD,
    TS_DECO_GETTER,
    TS_DECO_SETTER,
    TS_DECO_ACCESSOR,
    TS_DECO_FIELD,
} TSDecoKind;

#define TS_DECO_STATIC  (1 << 3)
#define TS_DECO_PRIVATE (1 << 4)

/* The state: these, and then the records */
enum {
    TS_STATE_METADATA,
    TS_STATE_CLASS_DECS,
    TS_STATE_EXTRA_INSTANCE,
    TS_STATE_EXTRA_STATIC,
    TS_STATE_EXTRA_CLASS,
    TS_STATE_RECORDS,
};

/* Append to an array that only this file sees; frees val */
static int ts_deco_push(JSContext *ctx, JSValueConst array, JSValue val)
{
    int64_t len;

    if (JS_IsException(val))
        return -1;
    if (JS_GetLength(ctx, array, &len)) {
        JS_FreeValue(ctx, val);
        return -1;
    }
    return JS_DefinePropertyValueUint32(ctx, array, len, val, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

/* context.addInitializer; data: whether it is too late, the list */
static JSValue js_ts_add_initializer(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv,
                                     int magic, JSValueConst *data)
{
    int64_t done;

    if (JS_GetLength(ctx, data[0], &done))
        return JS_EXCEPTION;
    if (done)
        return JS_ThrowTypeError(ctx, "Already initialized");
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "Function expected");
    if (ts_deco_push(ctx, data[1], js_dup(argv[0])))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

/* context.access.{has,get,set} of a public member; data: the key */
static JSValue js_ts_access(JSContext *ctx, JSValueConst this_val,
                            int argc, JSValueConst *argv,
                            int magic, JSValueConst *data)
{
    JSValueConst obj = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue ret = JS_UNDEFINED;
    JSAtom key;
    int r;

    if (magic == 0 && !JS_IsObject(obj))
        return JS_ThrowTypeError(ctx, "invalid 'in' operand");
    key = JS_ValueToAtom(ctx, data[0]);
    if (key == JS_ATOM_NULL)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        r = JS_HasProperty(ctx, obj, key);
        ret = r < 0 ? JS_EXCEPTION : js_bool(r);
        break;
    case 1:
        ret = JS_GetProperty(ctx, obj, key);
        break;
    default:
        if (JS_SetProperty(ctx, obj, key, js_dup(argc > 1 ? argv[1] : JS_UNDEFINED)) < 0)
            ret = JS_EXCEPTION;
        break;
    }
    JS_FreeAtom(ctx, key);
    return ret;
}

/* The second argument of a decorator. `rec` is undefined for a class; `done`
   is the array that tells addInitializer() to stop. */
static JSValue ts_deco_context(JSContext *ctx, JSValueConst state, JSValueConst rec,
                               int flags, JSValueConst name, JSValueConst extra,
                               JSValueConst done)
{
    static const char *const kinds[] = {
        "class", "method", "getter", "setter", "accessor", "field",
    };
    static const char *const access_names[] = { "has", "get", "set" };
    int kind = flags & 7, i;
    JSValue obj, access;
    JSValueConst data[2] = { done, extra };

    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "kind", JS_NewString(ctx, kinds[kind]), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, obj, "name", js_dup(name), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, obj, "metadata", JS_GetPropertyUint32(ctx, state, TS_STATE_METADATA), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, obj, "addInitializer", JS_NewCFunctionData(ctx, js_ts_add_initializer, 1, 0, 2, data), JS_PROP_C_W_E) < 0)
        goto fail;
    if (kind == TS_DECO_CLASS)
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "static", js_bool(flags & TS_DECO_STATIC), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(ctx, obj, "private", js_bool(flags & TS_DECO_PRIVATE), JS_PROP_C_W_E) < 0)
        goto fail;
    access = JS_NewObject(ctx);
    if (JS_IsException(access))
        goto fail;
    for (i = 0; i < 3; i++) {
        JSValue fn;
        if ((i == 1 && kind == TS_DECO_SETTER) || (i == 2 && kind < TS_DECO_SETTER))
            continue;
        if (flags & TS_DECO_PRIVATE)
            fn = JS_GetPropertyUint32(ctx, rec, TS_REC_HAS + i);
        else
            fn = JS_NewCFunctionData(ctx, js_ts_access, i == 2 ? 2 : 1, i, 1, &name);
        if (JS_IsException(fn) ||
            JS_DefinePropertyValueStr(ctx, access, access_names[i], fn, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, access);
            goto fail;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "access", access, JS_PROP_C_W_E) < 0)
        goto fail;
    return obj;
 fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

/* undefined, or a function: 0, 1; else throw */
static int ts_deco_expect_function(JSContext *ctx, JSValueConst val)
{
    if (JS_IsUndefined(val))
        return 0;
    if (JS_IsFunction(ctx, val))
        return 1;
    JS_ThrowTypeError(ctx, "Function expected");
    return -1;
}

/* Call the decorators in `list`, last to first. val[0] is what is decorated,
   and val[1] the setter of an accessor; both are replaced. */
static int ts_deco_call_all(JSContext *ctx, JSValueConst state, JSValueConst rec,
                            JSValueConst list, int flags, JSValueConst name,
                            JSValue *val)
{
    static const char *const parts[] = { "get", "set", "init" };
    int kind = flags & 7, i, r, ret = -1;
    int64_t n;
    JSValue extra, init = JS_UNDEFINED;

    if (JS_GetLength(ctx, list, &n))
        return -1;
    if (kind == TS_DECO_CLASS)
        extra = JS_GetPropertyUint32(ctx, state, TS_STATE_EXTRA_CLASS);
    else if (kind <= TS_DECO_SETTER)
        extra = JS_GetPropertyUint32(ctx, state, flags & TS_DECO_STATIC ?
                                     TS_STATE_EXTRA_STATIC : TS_STATE_EXTRA_INSTANCE);
    else
        extra = JS_GetPropertyUint32(ctx, rec, TS_REC_EXTRA);
    if (kind >= TS_DECO_ACCESSOR)
        init = JS_GetPropertyUint32(ctx, rec, TS_REC_INIT);
    if (JS_IsException(extra) || JS_IsException(init))
        goto done;

    while (n-- > 0) {
        JSValue dec, res, done, arg[2];

        done = JS_NewArray(ctx);
        if (JS_IsException(done))
            goto done;
        arg[1] = ts_deco_context(ctx, state, rec, flags, name, extra, done);
        if (JS_IsException(arg[1])) {
            JS_FreeValue(ctx, done);
            goto done;
        }
        if (kind == TS_DECO_ACCESSOR) {
            arg[0] = JS_NewObject(ctx);
            if (!JS_IsException(arg[0]) &&
                (JS_DefinePropertyValueStr(ctx, arg[0], "get", js_dup(val[0]), JS_PROP_C_W_E) < 0 ||
                 JS_DefinePropertyValueStr(ctx, arg[0], "set", js_dup(val[1]), JS_PROP_C_W_E) < 0)) {
                JS_FreeValue(ctx, arg[0]);
                arg[0] = JS_EXCEPTION;
            }
        } else {
            arg[0] = js_dup(val[0]);
        }
        dec = JS_IsException(arg[0]) ? JS_EXCEPTION : JS_GetPropertyUint32(ctx, list, n);
        res = JS_IsException(dec) ? JS_EXCEPTION :
            JS_Call(ctx, dec, JS_UNDEFINED, 2, vc(arg));
        JS_FreeValue(ctx, dec);
        JS_FreeValue(ctx, arg[0]);
        JS_FreeValue(ctx, arg[1]);
        r = JS_IsException(res) ? -1 : ts_deco_push(ctx, done, JS_TRUE);
        JS_FreeValue(ctx, done);
        if (r < 0) {
            JS_FreeValue(ctx, res);
            goto done;
        }

        if (kind == TS_DECO_ACCESSOR && !JS_IsUndefined(res)) {
            if (!JS_IsObject(res)) {
                JS_ThrowTypeError(ctx, "Object expected");
                r = -1;
            }
            for (i = 0; i < 3 && r >= 0; i++) {
                JSValue fn = JS_GetPropertyStr(ctx, res, parts[i]);
                r = JS_IsException(fn) ? -1 : ts_deco_expect_function(ctx, fn);
                if (r > 0 && i == 2) {
                    r = ts_deco_push(ctx, init, js_dup(fn));
                } else if (r > 0) {
                    JS_FreeValue(ctx, val[i]);
                    val[i] = js_dup(fn);
                }
                JS_FreeValue(ctx, fn);
            }
        } else {
            r = ts_deco_expect_function(ctx, res);
            if (r > 0 && kind == TS_DECO_FIELD) {
                r = ts_deco_push(ctx, init, js_dup(res));
            } else if (r > 0) {
                JS_FreeValue(ctx, val[0]);
                val[0] = js_dup(res);
            }
        }
        JS_FreeValue(ctx, res);
        if (r < 0)
            goto done;
    }
    ret = 0;
 done:
    JS_FreeValue(ctx, extra);
    JS_FreeValue(ctx, init);
    return ret;
}

/* Decorate one member of `target`, the class or its prototype */
static int ts_deco_member(JSContext *ctx, JSValueConst state, JSValueConst rec,
                          int flags, JSValueConst target)
{
    int kind = flags & 7, ret = -1, r;
    JSValue val[2] = { JS_UNDEFINED, JS_UNDEFINED }, list, key;
    JSAtom atom = JS_ATOM_NULL;

    list = JS_GetPropertyUint32(ctx, rec, TS_REC_DECORATORS);
    key = JS_GetPropertyUint32(ctx, rec, TS_REC_KEY);
    if (JS_IsException(list) || JS_IsException(key))
        goto done;
    if (kind == TS_DECO_FIELD) {
        ret = ts_deco_call_all(ctx, state, rec, list, flags, key, val);
        goto done;
    }
    if (flags & TS_DECO_PRIVATE) {
        val[0] = JS_GetPropertyUint32(ctx, rec, TS_REC_FN);
        val[1] = JS_GetPropertyUint32(ctx, rec, TS_REC_FN2);
        if (ts_deco_call_all(ctx, state, rec, list, flags, key, val))
            goto done;
        r = JS_DefinePropertyValueUint32(ctx, rec, TS_REC_FN, val[0], JS_PROP_C_W_E);
        val[0] = JS_UNDEFINED;
        if (r < 0)
            goto done;
        r = JS_DefinePropertyValueUint32(ctx, rec, TS_REC_FN2, val[1], JS_PROP_C_W_E);
        val[1] = JS_UNDEFINED;
        ret = r < 0 ? -1 : 0;
        goto done;
    }

    atom = JS_ValueToAtom(ctx, key);
    if (atom == JS_ATOM_NULL)
        goto done;
    {
        JSPropertyDescriptor desc;
        r = JS_GetOwnProperty(ctx, &desc, target, atom);
        if (r < 0)
            goto done;
        if (r) {
            switch (kind) {
            case TS_DECO_METHOD:
                val[0] = js_dup(desc.value);
                break;
            case TS_DECO_SETTER:
                val[0] = js_dup(desc.setter);
                break;
            default:
                val[0] = js_dup(desc.getter);
                val[1] = js_dup(desc.setter);
                break;
            }
            js_free_desc(ctx, &desc);
        }
    }
    if (ts_deco_call_all(ctx, state, rec, list, flags, key, val))
        goto done;
    switch (kind) {
    case TS_DECO_METHOD:
        r = JS_DefineProperty(ctx, target, atom, val[0], JS_UNDEFINED, JS_UNDEFINED,
                              JS_PROP_HAS_VALUE | JS_PROP_THROW);
        break;
    case TS_DECO_GETTER:
        r = JS_DefineProperty(ctx, target, atom, JS_UNDEFINED, val[0], JS_UNDEFINED,
                              JS_PROP_HAS_GET | JS_PROP_THROW);
        break;
    case TS_DECO_SETTER:
        r = JS_DefineProperty(ctx, target, atom, JS_UNDEFINED, JS_UNDEFINED, val[0],
                              JS_PROP_HAS_SET | JS_PROP_THROW);
        break;
    default:
        r = JS_DefineProperty(ctx, target, atom, JS_UNDEFINED, val[0], val[1],
                              JS_PROP_HAS_GET | JS_PROP_HAS_SET | JS_PROP_THROW);
        break;
    }
    ret = r < 0 ? -1 : 0;
 done:
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, val[0]);
    JS_FreeValue(ctx, val[1]);
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, key);
    return ret;
}

/* Symbol.metadata, if somebody defined it; or what stands for it */
static JSAtom ts_deco_metadata_key(JSContext *ctx)
{
    JSValue global, ctor, sym;
    JSAtom atom;

    global = JS_GetGlobalObject(ctx);
    ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JS_FreeValue(ctx, global);
    if (JS_IsException(ctor))
        return JS_ATOM_NULL;
    sym = JS_GetPropertyStr(ctx, ctor, "metadata");
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(sym))
        return JS_ATOM_NULL;
    if (!JS_IsSymbol(sym)) {
        JS_FreeValue(ctx, sym);
        sym = JS_NewSymbol(ctx, "Symbol.metadata", true);
        if (JS_IsException(sym))
            return JS_ATOM_NULL;
    }
    atom = JS_ValueToAtom(ctx, sym);
    JS_FreeValue(ctx, sym);
    return atom;
}

/* Create the metadata object, that inherits from the one of the base class */
static int ts_deco_start(JSContext *ctx, JSValueConst state, JSValueConst ctor)
{
    JSValue base, parent, obj;
    JSAtom key;

    key = ts_deco_metadata_key(ctx);
    if (key == JS_ATOM_NULL)
        return -1;
    base = JS_GetPrototype(ctx, ctor);
    parent = JS_IsObject(base) ? JS_GetProperty(ctx, base, key) : JS_UNDEFINED;
    JS_FreeValue(ctx, base);
    JS_FreeAtom(ctx, key);
    if (JS_IsException(parent))
        return -1;
    obj = JS_NewObjectProto(ctx, JS_IsObject(parent) ? parent : JS_NULL);
    JS_FreeValue(ctx, parent);
    if (JS_IsException(obj))
        return -1;
    return JS_DefinePropertyValueUint32(ctx, state, TS_STATE_METADATA, obj, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int ts_deco_define_metadata(JSContext *ctx, JSValueConst state, JSValueConst ctor)
{
    JSAtom key = ts_deco_metadata_key(ctx);
    JSValue obj;
    int r;

    if (key == JS_ATOM_NULL)
        return -1;
    obj = JS_GetPropertyUint32(ctx, state, TS_STATE_METADATA);
    r = JS_IsException(obj) ? -1 :
        JS_DefinePropertyValue(ctx, ctor, key, obj, JS_PROP_C_W_E | JS_PROP_THROW);
    JS_FreeAtom(ctx, key);
    return r < 0 ? -1 : 0;
}

static int ts_deco_apply(JSContext *ctx, JSValueConst state, JSValueConst ctor)
{
    int64_t len, n;
    int pass, i, flags, ret = 0;
    bool started = false;
    JSValue proto, class_decs;

    class_decs = JS_GetPropertyUint32(ctx, state, TS_STATE_CLASS_DECS);
    proto = JS_GetProperty(ctx, ctor, JS_ATOM_prototype);
    if (JS_IsException(class_decs) || JS_IsException(proto) || JS_GetLength(ctx, state, &len))
        goto fail;
    if (JS_IsObject(class_decs)) {
        started = true;
        if (ts_deco_start(ctx, state, ctor))
            goto fail;
    }
    /* static methods and accessors, those of the instances, static fields
       and fields */
    for (pass = 0; pass < 4 && ret == 0; pass++) {
        for (i = TS_STATE_RECORDS; i < len && ret == 0; i++) {
            JSValue rec = JS_GetPropertyUint32(ctx, state, i), v, list;
            if (JS_IsException(rec))
                goto fail;
            v = JS_GetPropertyUint32(ctx, rec, TS_REC_FLAGS);
            flags = JS_VALUE_GET_INT(v);
            if (flags != 0 && ((flags & 7) == TS_DECO_FIELD) == (pass >= 2) &&
                !(flags & TS_DECO_STATIC) == (pass & 1)) {
                list = JS_GetPropertyUint32(ctx, rec, TS_REC_DECORATORS);
                n = 0;
                if (JS_IsException(list) || JS_GetLength(ctx, list, &n))
                    ret = -1;
                JS_FreeValue(ctx, list);
                if (n > 0 && !started) {
                    started = true;
                    ret = ts_deco_start(ctx, state, ctor);
                }
                if (n > 0 && ret == 0)
                    ret = ts_deco_member(ctx, state, rec, flags,
                                         flags & TS_DECO_STATIC ? ctor : vc(&proto)[0]);
            }
            JS_FreeValue(ctx, rec);
        }
    }
    if (ret == 0 && started && !JS_IsObject(class_decs))
        ret = ts_deco_define_metadata(ctx, state, ctor);
    JS_FreeValue(ctx, class_decs);
    JS_FreeValue(ctx, proto);
    return ret;
 fail:
    JS_FreeValue(ctx, class_decs);
    JS_FreeValue(ctx, proto);
    return -1;
}

static JSValue ts_deco_apply_class(JSContext *ctx, JSValueConst state, JSValueConst ctor,
                                   JSValueConst name)
{
    JSValue val[2] = { js_dup(ctor), JS_UNDEFINED }, list, name1 = js_dup(name);
    int r;

    if (JS_IsUndefined(name)) {
        /* an anonymous class was given a name, but only the class knows */
        JSPropertyDescriptor desc;
        r = JS_GetOwnProperty(ctx, &desc, ctor, JS_ATOM_name);
        if (r < 0)
            goto fail;
        if (r) {
            if (JS_IsString(desc.value))
                name1 = js_dup(desc.value);
            js_free_desc(ctx, &desc);
        }
        if (JS_IsUndefined(name1))
            name1 = JS_AtomToString(ctx, JS_ATOM_empty_string);
    }
    list = JS_GetPropertyUint32(ctx, state, TS_STATE_CLASS_DECS);
    r = JS_IsException(list) ? -1 :
        ts_deco_call_all(ctx, state, JS_UNDEFINED, list, TS_DECO_CLASS, name1, val);
    JS_FreeValue(ctx, list);
    if (r || ts_deco_define_metadata(ctx, state, val[0]))
        goto fail;
    JS_FreeValue(ctx, name1);
    return val[0];
 fail:
    JS_FreeValue(ctx, name1);
    JS_FreeValue(ctx, val[0]);
    return JS_EXCEPTION;
}

/* Call the functions of `list`, and free it. With `chain`, last to first and
   each gets what the previous one returned; val is freed. */
static JSValue ts_deco_run(JSContext *ctx, JSValue list, JSValueConst self,
                           bool chain, JSValue val)
{
    int64_t len = 0, i;

    if (JS_IsException(list) || JS_GetLength(ctx, list, &len))
        goto fail;
    for (i = 0; i < len; i++) {
        JSValue res, fn = JS_GetPropertyUint32(ctx, list, chain ? len - 1 - i : i);
        if (JS_IsException(fn))
            goto fail;
        res = JS_Call(ctx, fn, self, chain, vc(&val));
        JS_FreeValue(ctx, fn);
        if (JS_IsException(res))
            goto fail;
        if (chain) {
            JS_FreeValue(ctx, val);
            val = res;
        } else {
            JS_FreeValue(ctx, res);
        }
    }
    JS_FreeValue(ctx, list);
    return val;
 fail:
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static JSValue js_ts_decorators_call(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv,
                                     int magic, JSValueConst *data)
{
    JSValueConst state = data[0], self = argc > 3 ? argv[3] : JS_UNDEFINED;
    int index = JS_VALUE_GET_INT(argv[1]), op = JS_VALUE_GET_INT(argv[2]), i;
    JSValue rec, ret;

    switch (op & 0xff) {
    case TS_DECO_ADD:
        rec = JS_NewArray(ctx);
        if (JS_IsException(rec))
            return rec;
        for (i = 0; i <= TS_REC_EXTRA; i++) {
            JSValue v = i == TS_REC_DECORATORS ? js_dup(argv[0]) :
                i == TS_REC_FLAGS ? js_int32(0) :
                i >= TS_REC_INIT ? JS_NewArray(ctx) : JS_UNDEFINED;
            if (ts_deco_push(ctx, rec, v)) {
                JS_FreeValue(ctx, rec);
                return JS_EXCEPTION;
            }
        }
        if (ts_deco_push(ctx, state, rec))
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    case TS_DECO_CLASS_DECS:
        if (JS_DefinePropertyValueUint32(ctx, state, TS_STATE_CLASS_DECS,
                                         js_dup(argv[0]), JS_PROP_C_W_E) < 0)
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    case TS_DECO_APPLY:
        return ts_deco_apply(ctx, state, argv[0]) ? JS_EXCEPTION : JS_UNDEFINED;
    case TS_DECO_APPLY_CLASS:
        return ts_deco_apply_class(ctx, state, argv[0], self);
    case TS_DECO_EXTRA_METHODS:
        return ts_deco_run(ctx, JS_GetPropertyUint32(ctx, state, index ? TS_STATE_EXTRA_STATIC : TS_STATE_EXTRA_INSTANCE),
                           self, false, JS_UNDEFINED);
    case TS_DECO_EXTRA_CLASS:
        return ts_deco_run(ctx, JS_GetPropertyUint32(ctx, state, TS_STATE_EXTRA_CLASS),
                           argv[0], false, JS_UNDEFINED);
    }

    rec = JS_GetPropertyUint32(ctx, state, TS_STATE_RECORDS + index);
    if (JS_IsException(rec))
        return rec;
    switch (op & 0xff) {
    case TS_DECO_SET:
        ret = JS_DefinePropertyValueUint32(ctx, rec, op >> 8, js_dup(argv[0]),
                                           JS_PROP_C_W_E) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
        break;
    case TS_DECO_GET:
        ret = JS_GetPropertyUint32(ctx, rec, op >> 8);
        break;
    case TS_DECO_INIT:
        ret = ts_deco_run(ctx, JS_GetPropertyUint32(ctx, rec, TS_REC_INIT),
                          self, true, js_dup(argv[0]));
        break;
    case TS_DECO_EXTRA:
        ret = ts_deco_run(ctx, JS_GetPropertyUint32(ctx, rec, TS_REC_EXTRA),
                          self, false, JS_UNDEFINED);
        break;
    default:
        abort();
    }
    JS_FreeValue(ctx, rec);
    return ret;
}

/* The value of OP_SPECIAL_OBJECT_DECORATORS */
static JSValue js_ts_decorators(JSContext *ctx)
{
    JSValue state, func;
    int i;

    state = JS_NewArray(ctx);
    if (JS_IsException(state))
        return state;
    for (i = 0; i < TS_STATE_RECORDS; i++) {
        if (ts_deco_push(ctx, state, i >= TS_STATE_EXTRA_INSTANCE ?
                         JS_NewArray(ctx) : JS_UNDEFINED)) {
            JS_FreeValue(ctx, state);
            return JS_EXCEPTION;
        }
    }
    func = JS_NewCFunctionData(ctx, js_ts_decorators_call, 0, 0, 1, vc(&state));
    JS_FreeValue(ctx, state);
    return func;
}

/* The decorators of TypeScript before TC39's, see quickts_legacy.h */

enum {
    TS_LEGACY_FIELD,        /* __decorate(..., void 0) */
    TS_LEGACY_METHOD,       /* __decorate(..., null): methods and accessors */
    TS_LEGACY_CLASS,        /* C = __decorate(..., C) */
};

/* tsc's __param(index, decorator): (target, key) => decorator(target, key, index) */
static JSValue js_ts_legacy_param(JSContext *ctx, JSValueConst this_val, int argc,
                                  JSValueConst *argv, int magic, JSValueConst *data)
{
    JSValueConst args[3];
    JSValue r;

    args[0] = argc > 0 ? argv[0] : JS_UNDEFINED;
    args[1] = argc > 1 ? argv[1] : JS_UNDEFINED;
    args[2] = data[1];
    r = JS_Call(ctx, data[0], JS_UNDEFINED, 3, args);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

/* object[name](args...) of a global object, or undefined when it is not a function */
static JSValue ts_legacy_global_call(JSContext *ctx, JSValueConst object, const char *name,
                                     int argc, JSValueConst *argv, bool *found)
{
    JSValue f, r;

    *found = false;
    if (!JS_IsObject(object))
        return JS_UNDEFINED;
    f = JS_GetPropertyStr(ctx, object, name);
    if (JS_IsException(f))
        return f;
    if (!JS_IsFunction(ctx, f)) {
        JS_FreeValue(ctx, f);
        return JS_UNDEFINED;
    }
    *found = true;
    r = JS_Call(ctx, f, object, argc, argv);
    JS_FreeValue(ctx, f);
    return r;
}

/* tsc's __decorate, with __param and __metadata: (decorators, parameters,
   metadata, target, key, kind). parameters[i] >= 0 is the index of the
   parameter of decorators[i]; metadata is key, value, key, value... for
   Reflect.metadata. kind is TS_LEGACY_FIELD (desc void 0), TS_LEGACY_METHOD
   (desc null) or TS_LEGACY_CLASS (only the class). */
static JSValue js_ts_legacy_decorate(JSContext *ctx, JSValueConst this_val, int argc,
                                     JSValueConst *argv)
{
    JSValueConst target = argv[3], key = argv[4];
    JSValue global, reflect = JS_UNDEFINED, object = JS_UNDEFINED, list, desc = JS_UNDEFINED,
        r = JS_UNDEFINED, v, d;
    int64_t n_decs, n_meta, i, count = 0;
    int kind, param;
    bool found;

    if (JS_ToInt32(ctx, &kind, argv[5]) || JS_GetLength(ctx, argv[0], &n_decs) ||
        JS_GetLength(ctx, argv[2], &n_meta))
        return JS_EXCEPTION;
    list = JS_NewArray(ctx);
    if (JS_IsException(list))
        return list;
    global = JS_GetGlobalObject(ctx);
    reflect = JS_GetPropertyStr(ctx, global, "Reflect");
    object = JS_GetPropertyStr(ctx, global, "Object");
    JS_FreeValue(ctx, global);
    if (JS_IsException(reflect) || JS_IsException(object))
        goto fail;
    for (i = 0; i < n_decs; i++) {
        d = JS_GetPropertyInt64(ctx, argv[0], i);
        if (JS_IsException(d))
            goto fail;
        v = JS_GetPropertyInt64(ctx, argv[1], i);
        if (JS_IsException(v) || JS_ToInt32Free(ctx, &param, v)) {
            JS_FreeValue(ctx, d);
            goto fail;
        }
        if (param >= 0) {
            JSValueConst data[2];
            data[0] = d;
            data[1] = js_int32(param);
            v = JS_NewCFunctionData(ctx, js_ts_legacy_param, 2, 0, 2, data);
            JS_FreeValue(ctx, d);
            if (JS_IsException(v))
                goto fail;
            d = v;
        }
        if (JS_SetPropertyInt64(ctx, list, count++, d) < 0)
            goto fail;
    }
    for (i = 0; i + 1 < n_meta; i += 2) {
        JSValueConst args[2];
        JSValue k = JS_GetPropertyInt64(ctx, argv[2], i), m;
        if (JS_IsException(k))
            goto fail;
        m = JS_GetPropertyInt64(ctx, argv[2], i + 1);
        if (JS_IsException(m)) {
            JS_FreeValue(ctx, k);
            goto fail;
        }
        args[0] = k;
        args[1] = m;
        v = ts_legacy_global_call(ctx, reflect, "metadata", 2, args, &found);
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, m);
        if (JS_IsException(v) || JS_SetPropertyInt64(ctx, list, count++, v) < 0)
            goto fail;
    }
    if (kind == TS_LEGACY_CLASS) {
        r = js_dup(target);
    } else if (kind == TS_LEGACY_METHOD) {
        JSValueConst args[2];
        args[0] = target;
        args[1] = key;
        desc = ts_legacy_global_call(ctx, object, "getOwnPropertyDescriptor", 2, args, &found);
        if (JS_IsException(desc))
            goto fail;
        r = js_dup(desc);
    }
    {
        JSValueConst args[4];
        args[0] = list;
        args[1] = target;
        args[2] = key;
        args[3] = desc;
        v = ts_legacy_global_call(ctx, reflect, "decorate", kind == TS_LEGACY_CLASS ? 2 : 4, args, &found);
        if (JS_IsException(v))
            goto fail;
    }
    if (found) {
        JS_FreeValue(ctx, r);
        r = v;
    } else {
        for (i = count - 1; i >= 0; i--) {
            JSValueConst args[3];
            int truthy;
            d = JS_GetPropertyInt64(ctx, list, i);
            if (JS_IsException(d))
                goto fail;
            if (!JS_ToBool(ctx, d)) {
                JS_FreeValue(ctx, d);
                continue;
            }
            if (kind == TS_LEGACY_CLASS) {
                args[0] = r;
                v = JS_Call(ctx, d, JS_UNDEFINED, 1, args);
            } else {
                args[0] = target;
                args[1] = key;
                args[2] = r;
                v = JS_Call(ctx, d, JS_UNDEFINED, 3, args);
            }
            JS_FreeValue(ctx, d);
            if (JS_IsException(v))
                goto fail;
            truthy = JS_ToBool(ctx, v);
            if (truthy) {
                JS_FreeValue(ctx, r);
                r = v;
            } else {
                JS_FreeValue(ctx, v);
            }
        }
    }
    if (kind != TS_LEGACY_CLASS && JS_ToBool(ctx, r)) {
        JSValueConst args[3];
        args[0] = target;
        args[1] = key;
        args[2] = r;
        v = ts_legacy_global_call(ctx, object, "defineProperty", 3, args, &found);
        if (JS_IsException(v))
            goto fail;
        JS_FreeValue(ctx, v);
    }
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, desc);
    JS_FreeValue(ctx, reflect);
    JS_FreeValue(ctx, object);
    return r;
fail:
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, desc);
    JS_FreeValue(ctx, reflect);
    JS_FreeValue(ctx, object);
    JS_FreeValue(ctx, r);
    return JS_EXCEPTION;
}
