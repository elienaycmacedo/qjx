/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static JSValue js_array_iterator_next(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv,
                                      int *pdone, int magic)
{
    JSArrayIteratorData *it;
    uint32_t len, idx;
    JSValue val, obj;
    JSObject *p;

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ARRAY_ITERATOR);
    if (!it)
        goto fail1;
    if (JS_IsUndefined(it->obj))
        goto done;
    p = JS_VALUE_GET_OBJ(it->obj);
    idx = it->idx;
    if (is_typed_array(p->class_id)) {
        if (typed_array_is_oob(p)) {
            JS_ThrowTypeErrorArrayBufferOOB(ctx);
            goto fail1;
        }
        len = p->u.array.count;
    } else {
        if (js_get_length32(ctx, &len, it->obj)) {
        fail1:
            *pdone = false;
            return JS_EXCEPTION;
        }
        /* a getter may have finished the iterator */
        if (JS_IsUndefined(it->obj))
            goto done;
    }
    if (idx >= len) {
        JS_FreeValue(ctx, it->obj);
        it->obj = JS_UNDEFINED;
    done:
        *pdone = true;
        return JS_UNDEFINED;
    }
    it->idx = idx + 1;
    *pdone = false;
    if (it->kind == JS_ITERATOR_KIND_KEY) {
        return js_uint32(idx);
    } else {
        val = JS_GetPropertyUint32(ctx, it->obj, idx);
        if (JS_IsException(val))
            return JS_EXCEPTION;
        if (it->kind == JS_ITERATOR_KIND_VALUE) {
            return val;
        } else {
            JSValueConst args[2];
            JSValue num;
            num = js_uint32(idx);
            args[0] = num;
            args[1] = val;
            obj = js_create_array(ctx, 2, args);
            JS_FreeValue(ctx, val);
            JS_FreeValue(ctx, num);
            return obj;
        }
    }
}

typedef struct JSIteratorWrapData {
    JSValue wrapped_iter;
    JSValue wrapped_next;
} JSIteratorWrapData;

static void js_iterator_wrap_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorWrapData *it = p->u.iterator_wrap_data;
    if (it) {
        JS_FreeValueRT(rt, it->wrapped_iter);
        JS_FreeValueRT(rt, it->wrapped_next);
        js_free_rt(rt, it);
    }
}

static void js_iterator_wrap_mark(JSRuntime *rt, JSValueConst val,
                                  JS_MarkFunc *mark_func)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorWrapData *it = p->u.iterator_wrap_data;
    if (it) {
        JS_MarkValue(rt, it->wrapped_iter, mark_func);
        JS_MarkValue(rt, it->wrapped_next, mark_func);
    }
}

/* like JS_IteratorNext2() but the result is not checked */
static JSValue js_iterator_wrap_call(JSContext *ctx, JSValueConst obj,
                                     JSValueConst method, int *pdone)
{
    if (JS_IsObject(method)) {
        JSObject *p = JS_VALUE_GET_OBJ(method);
        if (p->class_id == JS_CLASS_C_FUNCTION &&
            p->u.cfunc.cproto == JS_CFUNC_iterator_next)
            return JS_IteratorNext2(ctx, obj, method, 0, NULL, pdone);
    }
    *pdone = 2;
    return JS_Call(ctx, method, obj, 0, NULL);
}

static JSValue js_iterator_wrap_next(JSContext *ctx, JSValueConst this_val,
                                     int argc, JSValueConst *argv,
                                     int *pdone, int magic)
{
    JSIteratorWrapData *it;
    JSValue method, ret;
    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_WRAP);
    if (!it)
        return JS_EXCEPTION;
    if (magic == GEN_MAGIC_NEXT)
        return js_iterator_wrap_call(ctx, it->wrapped_iter, it->wrapped_next, pdone);
    method = JS_GetProperty(ctx, it->wrapped_iter, JS_ATOM_return);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    if (JS_IsNull(method) || JS_IsUndefined(method)) {
        *pdone = true;
        return JS_UNDEFINED;
    }
    ret = js_iterator_wrap_call(ctx, it->wrapped_iter, method, pdone);
    JS_FreeValue(ctx, method);
    return ret;
}

static const JSCFunctionListEntry js_iterator_wrap_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF(&builtin[JS_ATOM_next], 0, js_iterator_wrap_next, GEN_MAGIC_NEXT ),
    JS_ITERATOR_NEXT_DEF(&builtin[JS_ATOM_return], 0, js_iterator_wrap_next, GEN_MAGIC_RETURN ),
};

static int check_iterator(JSContext *ctx, JSValueConst obj);

static JSValue js_iterator_constructor_getset(JSContext *ctx,
                                              JSValueConst this_val,
                                              int argc, JSValueConst *argv,
                                              int magic,
                                              JSValueConst *func_data)
{
    int ret;

    if (magic) { // setter (the getter is registered with magic == 0)
        // SetterThatIgnoresPrototypeProperties(%Iterator.prototype%, "constructor", v)
        // argv[0] is the assigned value; it defaults to undefined because the
        // setter is registered with length 1 (see JS_AddIntrinsicBaseObjects).
        if (check_iterator(ctx, this_val) < 0)
            return JS_EXCEPTION;
        if (js_same_value(ctx, this_val, ctx->class_proto[JS_CLASS_ITERATOR]))
            return JS_ThrowTypeError(ctx, "Cannot assign to read-only property");
        ret = JS_GetOwnProperty(ctx, NULL, this_val, JS_ATOM_constructor);
        if (ret < 0)
            return JS_EXCEPTION;
        if (ret) {
            if (JS_SetProperty(ctx, this_val, JS_ATOM_constructor, js_dup(argv[0])) < 0)
                return JS_EXCEPTION;
        } else {
            if (JS_DefinePropertyValue(ctx, this_val, JS_ATOM_constructor,
                                       js_dup(argv[0]),
                                       JS_PROP_C_W_E | JS_PROP_THROW) < 0)
                return JS_EXCEPTION;
        }
        return JS_UNDEFINED;
    }
    return js_dup(func_data[0]);
}

static JSValue js_iterator_constructor(JSContext *ctx, JSValueConst new_target,
                                       int argc, JSValueConst *argv)
{
    JSObject *p;

    if (JS_TAG_OBJECT != JS_VALUE_GET_TAG(new_target))
        return JS_ThrowTypeError(ctx, "calling Iterator constructor without new is invalid");
    p = JS_VALUE_GET_OBJ(new_target);
    if (p->class_id == JS_CLASS_C_FUNCTION)
        if (p->u.cfunc.c_function.generic == js_iterator_constructor)
            return JS_ThrowTypeError(ctx, "Iterator cannot be constructed directly");
    return js_create_from_ctor(ctx, new_target, JS_CLASS_ITERATOR);
}

typedef struct JSIteratorConcatData {
    uint32_t index : 31; // elements (not pairs!) in values[] array
    uint32_t done : 1;
    uint32_t count : 31;
    uint32_t running : 1;
    JSValue iter, next, values[]; // array of (object, method) pairs
} JSIteratorConcatData;

static void js_iterator_concat_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorConcatData *it = p->u.iterator_concat_data;
    if (it) {
        JS_FreeValueRT(rt, it->iter);
        JS_FreeValueRT(rt, it->next);
        for (uint32_t i = it->index; i < it->count; i++)
            JS_FreeValueRT(rt, it->values[i]);
        js_free_rt(rt, it);
    }
}

static void js_iterator_concat_mark(JSRuntime *rt, JSValueConst val,
                                    JS_MarkFunc *mark_func)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorConcatData *it = p->u.iterator_concat_data;
    if (it) {
        JS_MarkValue(rt, it->iter, mark_func);
        JS_MarkValue(rt, it->next, mark_func);
        for (uint32_t i = it->index; i < it->count; i++)
            JS_MarkValue(rt, it->values[i], mark_func);
    }
}

static JSValue js_iterator_concat_next(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv,
                                       int *pdone, int magic)
{
    JSValue iter, item, next, val, *obj, *meth;
    JSIteratorConcatData *it;
    int done;

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_CONCAT);
    if (!it)
        return JS_EXCEPTION;
    if (it->running)
        return JS_ThrowTypeError(ctx, "already running");
    if (it->done) {
        *pdone = true;
        return JS_UNDEFINED;
    }
    it->running = true;
next:
    if (it->index >= it->count) {
        *pdone = true;
        val = JS_UNDEFINED;
        goto done;
    }
    obj = &it->values[it->index + 0];
    meth = &it->values[it->index + 1];
    iter = it->iter;
    if (JS_IsUndefined(iter)) {
        iter = JS_GetIterator2(ctx, *obj, *meth);
        if (JS_IsException(iter))
            goto fail;
        it->iter = iter;
    }
    next = it->next;
    if (JS_IsUndefined(next)) {
        next = js_get_next_method(ctx, iter);
        if (JS_IsException(next))
            goto fail;
        it->next = next;
    }
    item = JS_IteratorNext2(ctx, iter, next, 0, NULL, &done);
    if (JS_IsException(item))
        goto fail;
    if (!done) {
        *pdone = false;
        val = item;
        goto done;
    }
    // done==1 means really done, done==2 means "unknown, inspect object"
    if (done == 2) {
        val = JS_GetProperty(ctx, item, JS_ATOM_done);
        if (JS_IsException(val)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        done = JS_ToBoolFree(ctx, val);
    }
    if (done) {
        JS_FreeValue(ctx, item);
        JS_FreeValue(ctx, iter);
        JS_FreeValue(ctx, next);
        it->iter = JS_UNDEFINED;
        it->next = JS_UNDEFINED;
        JS_FreeValue(ctx, *meth);
        JS_FreeValue(ctx, *obj);
        it->index += 2;
        goto next;
    }
    val = JS_GetProperty(ctx, item, JS_ATOM_value);
    JS_FreeValue(ctx, item);
    if (JS_IsException(val))
        goto fail;
    *pdone = false;
done:
    it->running = false;
    return val;
fail:
    /* an abrupt completion finishes the iterator */
    it->done = true;
    val = JS_EXCEPTION;
    goto done;
}

static JSValue js_iterator_concat_return(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv,
                                         int *pdone, int magic)
{
    JSIteratorConcatData *it;
    JSValue *pval;
    int res;

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_CONCAT);
    if (!it)
        return JS_EXCEPTION;
    if (it->running)
        return JS_ThrowTypeError(ctx, "already running");
    if (it->done) {
        /* a completed generator does not run IteratorClose */
        *pdone = true;
        return JS_UNDEFINED;
    }
    res = 0;
    if (!JS_IsUndefined(it->iter)) {
        it->running = true;
        res = JS_IteratorClose(ctx, it->iter, /*is_exception_pending*/false);
        it->running = false;
    }
    // the remaining iterables are never opened
    while (it->index < it->count) {
        pval = &it->values[it->index++];
        JS_FreeValue(ctx, *pval);
        *pval = JS_UNDEFINED;
    }
    JS_FreeValue(ctx, it->iter);
    JS_FreeValue(ctx, it->next);
    it->iter = JS_UNDEFINED;
    it->next = JS_UNDEFINED;
    it->done = true;
    *pdone = true;
    if (res < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue js_iterator_concat(JSContext *ctx, JSValueConst this_val,
                                  int argc, JSValueConst *argv)
{
    JSIteratorConcatData *it;
    JSValue obj, method;

    it = js_malloc(ctx, sizeof(*it) + 2*argc * sizeof(it->values[0]));
    if (!it)
        return JS_EXCEPTION;
    it->running = false;
    it->done = false;
    it->index = 0;
    it->count = 0;
    it->iter = JS_UNDEFINED;
    it->next = JS_UNDEFINED;
    for (int i = 0; i < argc; i++) {
        JSValueConst obj = argv[i];
        if (!JS_IsObject(obj)) {
            js_throw_type(ctx, "Iterator.% expects all arguments to be objects");
            goto fail;
        }
        method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_iterator);
        if (JS_IsException(method))
            goto fail;
        if (!JS_IsFunction(ctx, method)) {
            js_throw_type(ctx, "Iterator.% expects all arguments to be iterable");
            JS_FreeValue(ctx, method);
            goto fail;
        }
        it->values[it->count++] = js_dup(obj);
        it->values[it->count++] = method;
    }
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_CONCAT);
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaqueInternal(obj, it);
    return obj;
fail:
    for (uint32_t i = 0; i < it->count; i++)
        JS_FreeValue(ctx, it->values[i]);
    js_free(ctx, it);
    return JS_EXCEPTION;
}

/* Iterator.zip() and Iterator.zipKeyed(): the joint iteration proposal. The
 * result is an Iterator Helper of class JS_CLASS_ITERATOR_ZIP, whose next()
 * and return() js_iterator_helper_next sends here. The order of the property
 * reads and calls follows the JavaScript version these functions replace. */
typedef enum {
    JS_ZIP_SHORTEST,
    JS_ZIP_LONGEST,
    JS_ZIP_STRICT,
} JSZipMode;

typedef enum {
    JS_ZIP_NEW,
    JS_ZIP_SUSPENDED,
    JS_ZIP_EXECUTING,
    JS_ZIP_COMPLETE,
} JSZipState;

typedef struct JSIteratorZipData {
    uint8_t mode;     /* JSZipMode */
    uint8_t state;    /* JSZipState */
    uint8_t keyed;    /* zipKeyed: the results are objects keyed by keys[] */
    uint32_t count;   /* entries in iters[], nexts[], pads[] and keys[] */
    uint32_t size;    /* allocated entries */
    uint32_t alive;   /* iterators not done yet */
    JSValue *iters;   /* JS_UNDEFINED once an iterator is done or closed */
    JSValue *nexts;
    JSValue *pads;
    JSAtom *keys;     /* zipKeyed only */
} JSIteratorZipData;

static void js_iterator_zip_free(JSRuntime *rt, JSIteratorZipData *it)
{
    for (uint32_t i = 0; i < it->count; i++) {
        JS_FreeValueRT(rt, it->iters[i]);
        JS_FreeValueRT(rt, it->nexts[i]);
        JS_FreeValueRT(rt, it->pads[i]);
        if (it->keyed)
            JS_FreeAtomRT(rt, it->keys[i]);
    }
    js_free_rt(rt, it->iters);
    js_free_rt(rt, it->nexts);
    js_free_rt(rt, it->pads);
    js_free_rt(rt, it->keys);
    js_free_rt(rt, it);
}

static void js_iterator_zip_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorZipData *it = p->u.iterator_zip_data;
    if (it)
        js_iterator_zip_free(rt, it);
}

static void js_iterator_zip_mark(JSRuntime *rt, JSValueConst val,
                                 JS_MarkFunc *mark_func)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorZipData *it = p->u.iterator_zip_data;
    if (it) {
        for (uint32_t i = 0; i < it->count; i++) {
            JS_MarkValue(rt, it->iters[i], mark_func);
            JS_MarkValue(rt, it->nexts[i], mark_func);
            JS_MarkValue(rt, it->pads[i], mark_func);
        }
    }
}

/* one more entry, all undefined; -1 when out of memory */
static int js_iterator_zip_grow(JSContext *ctx, JSIteratorZipData *it)
{
    if (it->count >= it->size) {
        uint32_t size = it->size ? it->size * 2 : 4;
        JSValue *a;
        JSAtom *k;
        a = js_realloc(ctx, it->iters, size * sizeof(*a));
        if (!a)
            return -1;
        it->iters = a;
        a = js_realloc(ctx, it->nexts, size * sizeof(*a));
        if (!a)
            return -1;
        it->nexts = a;
        a = js_realloc(ctx, it->pads, size * sizeof(*a));
        if (!a)
            return -1;
        it->pads = a;
        if (it->keyed) {
            k = js_realloc(ctx, it->keys, size * sizeof(*k));
            if (!k)
                return -1;
            it->keys = k;
        }
        it->size = size;
    }
    it->iters[it->count] = JS_UNDEFINED;
    it->nexts[it->count] = JS_UNDEFINED;
    it->pads[it->count] = JS_UNDEFINED;
    if (it->keyed)
        it->keys[it->count] = JS_ATOM_NULL;
    it->count++;
    return 0;
}

/* closes |iter| (consumed) when it is truthy; returns the exception that its
   return() threw, or JS_UNDEFINED */
static JSValue js_iterator_zip_close(JSContext *ctx, JSValue iter)
{
    JSValue method, ret, ex = JS_UNDEFINED;

    if (!JS_ToBool(ctx, iter))
        goto done;
    method = JS_GetProperty(ctx, iter, JS_ATOM_return);
    if (JS_IsException(method)) {
        ex = JS_GetException(ctx);
        goto done;
    }
    if (JS_ToBool(ctx, method)) {
        ret = JS_Call(ctx, method, iter, 0, NULL);
        if (JS_IsException(ret))
            ex = JS_GetException(ctx);
        else
            JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, method);
done:
    JS_FreeValue(ctx, iter);
    return ex;
}

/* closes the first |count| iterators, the last first; returns the first
   truthy exception thrown, or JS_UNDEFINED */
static JSValue js_iterator_zip_close_all(JSContext *ctx, JSIteratorZipData *it,
                                         uint32_t count)
{
    JSValue ex = JS_UNDEFINED, e, iter;

    for (uint32_t i = count; i-- > 0;) {
        iter = it->iters[i];
        it->iters[i] = JS_UNDEFINED;
        e = js_iterator_zip_close(ctx, iter);
        if (!JS_ToBool(ctx, ex)) {
            JS_FreeValue(ctx, ex);
            ex = e;
        } else {
            JS_FreeValue(ctx, e);
        }
    }
    return ex;
}

/* throws the exception of js_iterator_zip_close_all when it is truthy */
static int js_iterator_zip_rethrow(JSContext *ctx, JSValue ex)
{
    if (JS_ToBool(ctx, ex)) {
        JS_Throw(ctx, ex);
        return -1;
    }
    JS_FreeValue(ctx, ex);
    return 0;
}

static int js_iterator_zip_check(JSContext *ctx, JSValueConst v, const char *s)
{
    if (JS_IsObject(v))
        return 0;
    JS_ThrowTypeError(ctx, "%s", s);
    return -1;
}

/* v[Symbol.iterator] when it is truthy, called on v; otherwise v itself */
static JSValue js_iterator_zip_open(JSContext *ctx, JSValue v)
{
    JSValue method, iter;

    method = JS_GetProperty(ctx, v, JS_ATOM_Symbol_iterator);
    if (JS_IsException(method)) {
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    if (!JS_ToBool(ctx, method)) {
        JS_FreeValue(ctx, method);
        return v;
    }
    iter = JS_Call(ctx, method, v, 0, NULL);
    JS_FreeValue(ctx, method);
    JS_FreeValue(ctx, v);
    return iter;
}

/* calls |obj|[Symbol.iterator] as obj[Symbol.iterator]() does */
static JSValue js_iterator_zip_get_iterator(JSContext *ctx, JSValueConst obj)
{
    JSValue method, iter;

    method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_iterator);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    iter = JS_Call(ctx, method, obj, 0, NULL);
    JS_FreeValue(ctx, method);
    return iter;
}

/* the options: mode and padding; -1 on exception */
static int js_iterator_zip_options(JSContext *ctx, JSValueConst options,
                                   JSZipMode *pmode, JSValue *ppadding)
{
    JSValue mode, padding;
    const char *s;
    size_t len;
    int res = -1;

    *ppadding = JS_UNDEFINED;
    *pmode = JS_ZIP_SHORTEST;
    if (JS_IsUndefined(options))
        return 0;
    if (js_iterator_zip_check(ctx, options, "bad options"))
        return -1;
    mode = JS_GetPropertyStr(ctx, options, "mode");
    if (JS_IsException(mode))
        return -1;
    if (!JS_IsUndefined(mode)) {
        if (!JS_IsString(mode))
            goto bad_mode;
        s = JS_ToCStringLen(ctx, &len, mode);
        if (!s)
            goto done;
        if (len == 6 && !memcmp(s, "strict", 6))
            *pmode = JS_ZIP_STRICT;
        else if (len == 7 && !memcmp(s, "longest", 7))
            *pmode = JS_ZIP_LONGEST;
        else if (!(len == 8 && !memcmp(s, "shortest", 8)))
            s = (JS_FreeCString(ctx, s), NULL);
        if (!s)
            goto bad_mode;
        JS_FreeCString(ctx, s);
    }
    if (*pmode == JS_ZIP_LONGEST) {
        padding = JS_GetPropertyStr(ctx, options, "padding");
        if (JS_IsException(padding))
            goto done;
        if (!JS_IsUndefined(padding) &&
            js_iterator_zip_check(ctx, padding, "bad padding")) {
            JS_FreeValue(ctx, padding);
            goto done;
        }
        *ppadding = padding;
    }
    res = 0;
    goto done;
bad_mode:
    JS_ThrowTypeError(ctx, "bad mode");
done:
    JS_FreeValue(ctx, mode);
    return res;
}

/* Iterator.zip: the iterators from |iterables| and, in longest mode, the
   padding from |padding|; -1 on exception, with the iterators closed */
static int js_iterator_zip_init(JSContext *ctx, JSIteratorZipData *it,
                                JSValueConst iterables, JSValueConst padding)
{
    JSValue iterablesiter, paddingiter = JS_UNDEFINED, next = JS_UNDEFINED;
    JSValue item = JS_UNDEFINED, iter, v, e;
    uint32_t i;
    int done;

    iterablesiter = js_iterator_zip_get_iterator(ctx, iterables);
    if (JS_IsException(iterablesiter))
        return -1;
    next = JS_GetProperty(ctx, iterablesiter, JS_ATOM_next);
    if (JS_IsException(next))
        goto fail;
    for (;;) {
        item = JS_Call(ctx, next, iterablesiter, 0, NULL);
        if (JS_IsException(item)) {
            /* don't close |iterablesiter| when next() throws */
            JS_FreeValue(ctx, iterablesiter);
            iterablesiter = JS_UNDEFINED;
            goto fail;
        }
        /* the order of the reads of .done and .value is observable */
        v = JS_GetProperty(ctx, item, JS_ATOM_done);
        if (JS_IsException(v))
            goto fail;
        if (JS_ToBoolFree(ctx, v))
            break;
        iter = JS_GetProperty(ctx, item, JS_ATOM_value);
        JS_FreeValue(ctx, item);
        item = JS_UNDEFINED;
        if (JS_IsException(iter))
            goto fail;
        if (js_iterator_zip_check(ctx, iter, "bad iterator")) {
            JS_FreeValue(ctx, iter);
            goto fail;
        }
        iter = js_iterator_zip_open(ctx, iter);
        if (JS_IsException(iter))
            goto fail;
        v = JS_GetProperty(ctx, iter, JS_ATOM_next);
        if (JS_IsException(v)) {
            /* not counted yet, so not closed */
            JS_FreeValue(ctx, iter);
            goto fail;
        }
        if (js_iterator_zip_grow(ctx, it)) {
            JS_FreeValue(ctx, iter);
            JS_FreeValue(ctx, v);
            goto fail;
        }
        it->iters[it->count - 1] = iter;
        it->nexts[it->count - 1] = v;
    }
    JS_FreeValue(ctx, item);
    item = JS_UNDEFINED;
    JS_FreeValue(ctx, next);
    next = JS_UNDEFINED;
    JS_FreeValue(ctx, iterablesiter);
    iterablesiter = JS_UNDEFINED;
    if (JS_ToBool(ctx, padding)) {
        paddingiter = js_iterator_zip_get_iterator(ctx, padding);
        if (JS_IsException(paddingiter)) {
            paddingiter = JS_UNDEFINED;
            goto fail;
        }
        next = JS_GetProperty(ctx, paddingiter, JS_ATOM_next);
        if (JS_IsException(next))
            goto fail;
        done = false;
        for (i = 0; i < it->count; i++) {
            item = JS_Call(ctx, next, paddingiter, 0, NULL);
            if (JS_IsException(item))
                goto padding_fail;
            v = JS_GetProperty(ctx, item, JS_ATOM_done);
            if (JS_IsException(v))
                goto padding_fail;
            done = JS_ToBoolFree(ctx, v);
            v = JS_GetProperty(ctx, item, JS_ATOM_value);
            JS_FreeValue(ctx, item);
            item = JS_UNDEFINED;
            if (JS_IsException(v))
                goto padding_fail;
            if (done) {
                JS_FreeValue(ctx, v);
                break;
            }
            it->pads[i] = v;
        }
        JS_FreeValue(ctx, next);
        next = JS_UNDEFINED;
        iter = paddingiter;
        paddingiter = JS_UNDEFINED;
        if (!done) {
            /* an exception of return() still bubbles up */
            e = js_iterator_zip_close(ctx, iter);
            if (JS_ToBool(ctx, e)) {
                JS_Throw(ctx, e);
                goto fail;
            }
            JS_FreeValue(ctx, e);
        } else {
            JS_FreeValue(ctx, iter);
        }
    }
    return 0;
padding_fail:
    /* don't close |paddingiter| when next(), .done or .value throws */
    JS_FreeValue(ctx, paddingiter);
    paddingiter = JS_UNDEFINED;
fail:
    e = JS_GetException(ctx);
    JS_FreeValue(ctx, item);
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, js_iterator_zip_close_all(ctx, it, it->count));
    JS_FreeValue(ctx, js_iterator_zip_close(ctx, iterablesiter));
    JS_FreeValue(ctx, js_iterator_zip_close(ctx, paddingiter));
    JS_Throw(ctx, e);
    return -1;
}

/* Iterator.zipKeyed: the iterators from the own enumerable properties of
   |iterables| whose value is not undefined, in the order of their keys */
static int js_iterator_zip_keyed_init(JSContext *ctx, JSIteratorZipData *it,
                                      JSValueConst iterables, JSValueConst padding)
{
    JSPropertyEnum *tab = NULL;
    uint32_t len = 0, i, n;
    JSValue iter, v, e;
    int flags, res;

    if (JS_GetOwnPropertyNamesInternal(ctx, &tab, &len, JS_VALUE_GET_OBJ(iterables),
                                       JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK))
        return -1;
    /* every key has a place, as in the JavaScript version, so that an
       iterator whose next getter throws is closed with the others */
    for (i = 0; i < len; i++) {
        if (js_iterator_zip_grow(ctx, it))
            goto fail;
    }
    n = 0;
    for (i = 0; i < len; i++) {
        /* a getter may make a later property non-enumerable: each one is
           checked when it is reached */
        res = JS_GetOwnPropertyFlagsInternal(ctx, &flags, JS_VALUE_GET_OBJ(iterables),
                                             tab[i].atom);
        if (res < 0)
            goto fail;
        if (res == 0 || !(flags & JS_PROP_ENUMERABLE))
            continue;
        iter = JS_GetProperty(ctx, iterables, tab[i].atom);
        if (JS_IsException(iter))
            goto fail;
        if (JS_IsUndefined(iter))
            continue;
        if (js_iterator_zip_check(ctx, iter, "bad iterator")) {
            JS_FreeValue(ctx, iter);
            goto fail;
        }
        iter = js_iterator_zip_open(ctx, iter);
        if (JS_IsException(iter))
            goto fail;
        it->iters[n] = iter;
        it->keys[n] = JS_DupAtom(ctx, tab[i].atom);
        n++;
        v = JS_GetProperty(ctx, iter, JS_ATOM_next);
        if (JS_IsException(v))
            goto fail;
        it->nexts[n - 1] = v;
    }
    /* the entries past |n| were spliced out */
    for (i = n; i < it->count; i++)
        JS_FreeAtom(ctx, it->keys[i]);
    it->count = n;
    js_free_prop_enum(ctx, tab, len);
    tab = NULL;
    if (it->mode == JS_ZIP_LONGEST && JS_ToBool(ctx, padding)) {
        for (i = 0; i < it->count; i++) {
            v = JS_GetProperty(ctx, padding, it->keys[i]);
            if (JS_IsException(v))
                goto fail;
            it->pads[i] = v;
        }
    }
    return 0;
fail:
    e = JS_GetException(ctx);
    if (tab)
        js_free_prop_enum(ctx, tab, len);
    JS_FreeValue(ctx, js_iterator_zip_close_all(ctx, it, it->count));
    JS_Throw(ctx, e);
    return -1;
}

static JSValue js_iterator_zip(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv, int keyed)
{
    JSValueConst iterables = argv[0];
    JSValue padding, obj;
    JSIteratorZipData *it;
    JSZipMode mode;
    int res;

    if (js_iterator_zip_check(ctx, iterables, "bad iterables"))
        return JS_EXCEPTION;
    if (js_iterator_zip_options(ctx, argc > 1 ? argv[1] : JS_UNDEFINED,
                                &mode, &padding))
        return JS_EXCEPTION;
    it = js_mallocz(ctx, sizeof(*it));
    if (!it) {
        JS_FreeValue(ctx, padding);
        return JS_EXCEPTION;
    }
    it->mode = mode;
    it->state = JS_ZIP_NEW;
    it->keyed = keyed;
    if (keyed)
        res = js_iterator_zip_keyed_init(ctx, it, iterables, padding);
    else
        res = js_iterator_zip_init(ctx, it, iterables, padding);
    JS_FreeValue(ctx, padding);
    if (res)
        goto fail;
    it->alive = it->count;
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_ZIP);
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaqueInternal(obj, it);
    return obj;
fail:
    js_iterator_zip_free(ctx->rt, it);
    return JS_EXCEPTION;
}

static JSValue js_iterator_zip_next(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv,
                                    int *pdone, int magic)
{
    JSIteratorZipData *it;
    JSValue result, v, *values;
    uint32_t i, dones, nvalues;
    int ret;

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_ZIP);
    if (!it)
        return JS_EXCEPTION;
    if (magic == GEN_MAGIC_RETURN) {
        switch (it->state) {
        case JS_ZIP_NEW:
            it->state = JS_ZIP_COMPLETE;
            break;
        case JS_ZIP_SUSPENDED:
            it->state = JS_ZIP_EXECUTING;
            break;
        case JS_ZIP_EXECUTING:
            return JS_ThrowTypeError(ctx, "running zipper");
        default:
            *pdone = true;
            return JS_UNDEFINED;
        }
        if (js_iterator_zip_rethrow(ctx, js_iterator_zip_close_all(ctx, it, it->count)))
            return JS_EXCEPTION;
        it->state = JS_ZIP_COMPLETE;
        *pdone = true;
        return JS_UNDEFINED;
    }
    switch (it->state) {
    case JS_ZIP_NEW:
    case JS_ZIP_SUSPENDED:
        it->state = JS_ZIP_EXECUTING;
        break;
    case JS_ZIP_EXECUTING:
        return JS_ThrowTypeError(ctx, "running zipper");
    default:
        *pdone = true;
        return JS_UNDEFINED;
    }
    values = js_malloc(ctx, max_int(it->count, 1) * sizeof(*values));
    if (!values)
        return JS_EXCEPTION;
    dones = 0;
    nvalues = 0;
    for (i = 0; i < it->count; i++)
        values[i] = JS_UNDEFINED;
    for (i = 0; i < it->count; i++) {
        if (JS_IsUndefined(it->iters[i])) {
            if (it->mode != JS_ZIP_LONGEST) {
                JS_ThrowInternalError(ctx, "bug");
                goto fail;
            }
            values[i] = js_dup(it->pads[i]);
            continue;
        }
        result = JS_Call(ctx, it->nexts[i], it->iters[i], 0, NULL);
        if (JS_IsException(result)) {
            v = JS_GetException(ctx);
            it->alive = 0;
            JS_FreeValue(ctx, it->iters[i]);
            it->iters[i] = JS_UNDEFINED;
            JS_FreeValue(ctx, js_iterator_zip_close_all(ctx, it, it->count));
            JS_Throw(ctx, v);
            goto fail;
        }
        /* the order of the reads of .done and .value is observable */
        v = JS_GetProperty(ctx, result, JS_ATOM_done);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, result);
            goto fail;
        }
        if (!JS_ToBoolFree(ctx, v)) {
            if (it->mode == JS_ZIP_STRICT && dones > 0) {
                JS_FreeValue(ctx, result);
                JS_FreeValue(ctx, js_iterator_zip_close_all(ctx, it, it->count));
                JS_ThrowTypeError(ctx, "mismatched inputs");
                goto fail;
            }
            v = JS_GetProperty(ctx, result, JS_ATOM_value);
            JS_FreeValue(ctx, result);
            if (JS_IsException(v))
                goto fail;
            values[i] = v;
            nvalues++;
            continue;
        }
        JS_FreeValue(ctx, result);
        it->alive--;
        dones++;
        JS_FreeValue(ctx, it->iters[i]);
        it->iters[i] = JS_UNDEFINED;
        switch (it->mode) {
        case JS_ZIP_SHORTEST:
            if (js_iterator_zip_rethrow(ctx, js_iterator_zip_close_all(ctx, it, it->count)))
                goto fail;
            goto complete;
        case JS_ZIP_LONGEST:
            if (it->alive < 1)
                goto complete;
            values[i] = js_dup(it->pads[i]);
            break;
        case JS_ZIP_STRICT:
            if (nvalues > 0) {
                JS_FreeValue(ctx, js_iterator_zip_close_all(ctx, it, it->count));
                JS_ThrowTypeError(ctx, "mismatched inputs");
                goto fail;
            }
            break;
        }
    }
    if (nvalues == 0)
        goto complete;
    if (it->keyed) {
        result = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(result))
            goto fail;
        for (i = 0; i < it->count; i++) {
            ret = JS_DefinePropertyValue(ctx, result, it->keys[i], values[i],
                                         JS_PROP_C_W_E | JS_PROP_THROW);
            values[i] = JS_UNDEFINED;
            if (ret < 0) {
                JS_FreeValue(ctx, result);
                goto fail;
            }
        }
    } else {
        result = JS_NewArrayFrom(ctx, it->count, values);
        js_free(ctx, values);
        values = NULL;
        if (JS_IsException(result))
            return JS_EXCEPTION;
        it->state = JS_ZIP_SUSPENDED;
        *pdone = false;
        return result;
    }
    js_free(ctx, values);
    it->state = JS_ZIP_SUSPENDED;
    *pdone = false;
    return result;
complete:
    for (i = 0; i < it->count; i++)
        JS_FreeValue(ctx, values[i]);
    js_free(ctx, values);
    it->state = JS_ZIP_COMPLETE;
    *pdone = true;
    return JS_UNDEFINED;
fail:
    for (i = 0; i < it->count; i++)
        JS_FreeValue(ctx, values[i]);
    js_free(ctx, values);
    return JS_EXCEPTION;
}

static JSValue js_iterator_from(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    JSValue method, iter, next, wrapper;
    JSIteratorWrapData *it;
    int ret;

    JSValueConst obj = argv[0];
    if (!JS_IsObject(obj) && !JS_IsString(obj))
        return JS_ThrowTypeError(ctx, "GetIteratorFlattenable expects its first argument to be an object or a string");
    method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_iterator);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    if (JS_IsNull(method) || JS_IsUndefined(method)) {
        iter = js_dup(obj);
    } else {
        iter = JS_GetIterator2(ctx, obj, method);
    }
    JS_FreeValue(ctx, method);
    if (JS_IsException(iter))
        return JS_EXCEPTION;
    if (!JS_IsObject(iter)) {
        JS_FreeValue(ctx, iter);
        return JS_ThrowTypeErrorNotAnObject(ctx);
    }

    /* GetIteratorDirect */
    next = js_get_next_method(ctx, iter);
    if (JS_IsException(next)) {
        JS_FreeValue(ctx, iter);
        return JS_EXCEPTION;
    }
    ret = JS_OrdinaryIsInstanceOf(ctx, iter, ctx->iterator_ctor);
    if (ret < 0)
        goto fail;
    if (ret) {
        JS_FreeValue(ctx, next);
        return iter;
    }

    wrapper = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_WRAP);
    if (JS_IsException(wrapper))
        goto fail;
    it = js_malloc(ctx, sizeof(*it));
    if (!it) {
        JS_FreeValue(ctx, wrapper);
        goto fail;
    }
    it->wrapped_iter = iter;
    it->wrapped_next = next;
    JS_SetOpaqueInternal(wrapper, it);
    return wrapper;
fail:
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, next);
    return JS_EXCEPTION;
}

static int check_iterator(JSContext *ctx, JSValueConst obj)
{
    if (!JS_IsObject(obj)) {
        js_throw_type(ctx, "Iterator.prototype.% requires that |this| be an Object.");
        return -1;
    }
    return 0;
}

typedef struct JSIteratorHelperData {
    JSValue obj;
    JSValue next;
    JSValue func; // predicate (filter) or mapper (flatMap, map)
    JSValue inner; // innerValue (flatMap)
    JSValue inner_next; // next method of innerValue (flatMap)
    JSValue *buf; // buffered values (chunks, windows)
    int64_t count; // limit (drop, take), counter (filter, map, flatMap) or
                   // chunk/window size (chunks, windows)
    int buf_count; // number of values in |buf|
    int buf_size; // allocated size of |buf|
    JSIteratorHelperKindEnum kind : 8;
    uint8_t executing : 1;
    uint8_t done : 1;
    uint8_t started : 1; // next() was called at least once
    uint8_t allow_partial : 1; // yield a partial final window (windows)
} JSIteratorHelperData;

static JSValue js_create_iterator_helper(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv, int magic)
{
    JSValueConst func;
    JSValue obj, method;
    int64_t count;
    bool allow_partial;
    JSIteratorHelperData *it;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    func = JS_UNDEFINED;
    count = 0;
    allow_partial = false;

    switch(magic) {
    case JS_ITERATOR_HELPER_KIND_CHUNKS:
    case JS_ITERATOR_HELPER_KIND_WINDOWS:
        {
            const char *name;
            double d;
            bool ok;

            name = magic == JS_ITERATOR_HELPER_KIND_CHUNKS ? "chunkSize"
                                                           : "windowSize";
            // note: no coercion, the argument must be an integral number
            d = NAN;
            if (JS_IsNumber(argv[0]) && JS_ToFloat64(ctx, &d, argv[0]))
                goto fail;
            if (!isfinite(d) || trunc(d) != d) {
                js_throw_type(ctx, "Iterator.prototype.% requires that first argument be an integral Number.");
                goto fail;
            }
            if (d < 1 || d > UINT32_MAX) {
                js_throw_method(ctx, JS_RANGE_ERROR, "Iterator.prototype.% requires that first argument be between 1 and 2**32 - 1.");
                goto fail;
            }
            count = (int64_t)d;
            if (magic == JS_ITERATOR_HELPER_KIND_WINDOWS && argc > 1 &&
                !JS_IsUndefined(argv[1])) {
                ok = false;
                if (JS_IsString(argv[1])) {
                    const char *str = JS_ToCString(ctx, argv[1]);
                    if (!str)
                        goto fail;
                    allow_partial = !strcmp(str, "allow-partial");
                    ok = allow_partial || !strcmp(str, "only-full");
                    JS_FreeCString(ctx, str);
                }
                if (!ok) {
                    js_throw_type(ctx, "Iterator.prototype.% requires that second argument be \"only-full\" or \"allow-partial\".");
                    goto fail;
                }
            }
        }
        break;
    case JS_ITERATOR_HELPER_KIND_DROP:
    case JS_ITERATOR_HELPER_KIND_TAKE:
        {
            JSValue v;
            double dlimit;
            v = JS_ToNumber(ctx, argv[0]);
            if (JS_IsException(v))
                goto fail;
            JS_ToFloat64Free(ctx, &dlimit, v);
            if (isnan(dlimit))
                goto range_error;
            if (isfinite(dlimit) && dlimit > MAX_SAFE_INTEGER)
                goto range_error;
            dlimit = trunc(dlimit);
            if (dlimit < 0)
                goto range_error;
            // +Infinity means "no limit"; use MAX_SAFE_INTEGER
            count = isfinite(dlimit) ? (int64_t)dlimit : MAX_SAFE_INTEGER;
        }
        break;
    case JS_ITERATOR_HELPER_KIND_FILTER:
    case JS_ITERATOR_HELPER_KIND_FLAT_MAP:
    case JS_ITERATOR_HELPER_KIND_MAP:
        {
            func = argv[0];
            if (check_callback(ctx, func, "Iterator.prototype.% callback must be a function."))
                goto fail;
        }
        break;
    default:
        abort();
        break;
    }

    // exceptions from GetIteratorDirect don't close the iterator
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_HELPER);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, method);
        goto fail;
    }
    it = js_malloc(ctx, sizeof(*it));
    if (!it) {
        JS_FreeValue(ctx, obj);
        JS_FreeValue(ctx, method);
        goto fail;
    }
    it->kind = magic;
    it->obj = js_dup(this_val);
    it->func = js_dup(func);
    it->next = method;
    it->inner = JS_UNDEFINED;
    it->inner_next = JS_UNDEFINED;
    it->started = 0;
    it->buf = NULL;
    it->count = count;
    it->buf_count = 0;
    it->buf_size = 0;
    it->executing = 0;
    it->done = 0;
    it->allow_partial = allow_partial;
    JS_SetOpaqueInternal(obj, it);
    return obj;
range_error:
    js_throw_method(ctx, JS_RANGE_ERROR, "Iterator.prototype.% argument must be non-negative safe integer or +Infinity");
fail:
    JS_IteratorClose(ctx, this_val, true);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_func(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv, int magic)
{
    JSValue item, method, ret, func, index_val, r;
    JSValueConst args[2];
    int64_t idx;
    int done;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    func = JS_UNDEFINED;
    method = JS_UNDEFINED;
    if (check_callback(ctx, argv[0], magic == JS_ITERATOR_HELPER_KIND_FOR_EACH ?
                       "Iterator.prototype.% requires the callback argument to be callable." :
                       "Iterator.prototype.% callback must be a function."))
        goto fail;
    func = js_dup(argv[0]);
    /* GetIteratorDirect: propagates as is, no IteratorClose */
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        goto step_fail;

    r = JS_UNDEFINED;

    switch(magic) {
    case JS_ITERATOR_HELPER_KIND_EVERY:
        {
            r = JS_TRUE;
            for (idx = 0; /*empty*/; idx++) {
                item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
                if (JS_IsException(item))
                    goto step_fail;
                if (done)
                    break;
                index_val = js_int64(idx);
                args[0] = item;
                args[1] = index_val;
                ret = JS_Call(ctx, func, JS_UNDEFINED, countof(args), args);
                JS_FreeValue(ctx, item);
                JS_FreeValue(ctx, index_val);
                if (JS_IsException(ret))
                    goto fail;
                if (!JS_ToBoolFree(ctx, ret)) {
                    if (JS_IteratorClose(ctx, this_val, false) < 0)
                        r = JS_EXCEPTION;
                    else
                        r = JS_FALSE;
                    break;
                }
                index_val = JS_UNDEFINED;
                ret = JS_UNDEFINED;
                item = JS_UNDEFINED;
            }
        }
        break;
    case JS_ITERATOR_HELPER_KIND_FIND:
        {
            for (idx = 0; /*empty*/; idx++) {
                item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
                if (JS_IsException(item))
                    goto step_fail;
                if (done)
                    break;
                index_val = js_int64(idx);
                args[0] = item;
                args[1] = index_val;
                ret = JS_Call(ctx, func, JS_UNDEFINED, countof(args), args);
                JS_FreeValue(ctx, index_val);
                if (JS_IsException(ret)) {
                    JS_FreeValue(ctx, item);
                    goto fail;
                }
                if (JS_ToBoolFree(ctx, ret)) {
                    if (JS_IteratorClose(ctx, this_val, false) < 0) {
                        JS_FreeValue(ctx, item);
                        r = JS_EXCEPTION;
                    } else {
                        r = item;
                    }
                    break;
                }
                JS_FreeValue(ctx, item);
                index_val = JS_UNDEFINED;
                ret = JS_UNDEFINED;
                item = JS_UNDEFINED;
            }
        }
        break;
    case JS_ITERATOR_HELPER_KIND_FOR_EACH:
        {
            for (idx = 0; /*empty*/; idx++) {
                item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
                if (JS_IsException(item))
                    goto step_fail;
                if (done)
                    break;
                index_val = js_int64(idx);
                args[0] = item;
                args[1] = index_val;
                ret = JS_Call(ctx, func, JS_UNDEFINED, countof(args), args);
                JS_FreeValue(ctx, item);
                JS_FreeValue(ctx, index_val);
                if (JS_IsException(ret))
                    goto fail;
                JS_FreeValue(ctx, ret);
                index_val = JS_UNDEFINED;
                ret = JS_UNDEFINED;
                item = JS_UNDEFINED;
            }
        }
        break;
    case JS_ITERATOR_HELPER_KIND_SOME:
        {
            r = JS_FALSE;
            for (idx = 0; /*empty*/; idx++) {
                item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
                if (JS_IsException(item))
                    goto step_fail;
                if (done)
                    break;
                index_val = js_int64(idx);
                args[0] = item;
                args[1] = index_val;
                ret = JS_Call(ctx, func, JS_UNDEFINED, countof(args), args);
                JS_FreeValue(ctx, item);
                JS_FreeValue(ctx, index_val);
                if (JS_IsException(ret))
                    goto fail;
                if (JS_ToBoolFree(ctx, ret)) {
                    if (JS_IteratorClose(ctx, this_val, false) < 0)
                        r = JS_EXCEPTION;
                    else
                        r = JS_TRUE;
                    break;
                }
                index_val = JS_UNDEFINED;
                ret = JS_UNDEFINED;
                item = JS_UNDEFINED;
            }
        }
        break;
    default:
        abort();
        break;
    }

    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return r;
fail:
    // IfAbruptCloseIterator
    JS_IteratorClose(ctx, this_val, true);
step_fail:
    /* GetIteratorDirect and IteratorStepValue leave the iterator alone */
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_includes(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv)
{
    JSValue item, method;
    int64_t to_skip, skipped;
    double d;
    int done;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;

    // skippedElements is deliberately not coerced: anything that isn't an
    // integral Number (or +/-Infinity) is a TypeError, and the underlying
    // iterator is closed before the error propagates.
    to_skip = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsNumber(argv[1])) {
            JS_ThrowTypeError(ctx, "not a number");
            goto fail;
        }
        JS_ToFloat64(ctx, &d, argv[1]); // cannot fail
        if (isnan(d) || (isfinite(d) && trunc(d) != d)) {
            JS_ThrowTypeError(ctx, "not an integral number");
            goto fail;
        }
        if (d < 0 || (isfinite(d) && d > MAX_SAFE_INTEGER)) {
            JS_ThrowRangeError(ctx, "must be positive");
            goto fail;
        }
        // +Infinity means "skip everything"; use MAX_SAFE_INTEGER
        to_skip = isfinite(d) ? (int64_t)d : MAX_SAFE_INTEGER;
    }

    // Note: a failure here propagates without closing the iterator.
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        return JS_EXCEPTION;

    for (skipped = 0; /*empty*/; /*empty*/) {
        item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
        if (JS_IsException(item)) {
            // IteratorStepValue marks the iterator done, it does not close it.
            JS_FreeValue(ctx, method);
            return JS_EXCEPTION;
        }
        if (done) {
            JS_FreeValue(ctx, method);
            return JS_FALSE;
        }
        if (skipped < to_skip) {
            skipped++;
        } else if (js_same_value_zero(ctx, item, argv[0])) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, method);
            if (JS_IteratorClose(ctx, this_val, false) < 0)
                return JS_EXCEPTION;
            return JS_TRUE;
        }
        JS_FreeValue(ctx, item);
    }
fail:
    JS_IteratorClose(ctx, this_val, true);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_reduce(JSContext *ctx, JSValueConst this_val,
                                        int argc, JSValueConst *argv)
{
    JSValue item, method, ret, func, index_val, acc;
    JSValueConst args[3];
    int64_t idx;
    int done;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    acc = JS_UNDEFINED;
    func = JS_UNDEFINED;
    method = JS_UNDEFINED;
    if (check_callback(ctx, argv[0], "Iterator.prototype.% reducer argument must be a function."))
        goto exception;
    func = js_dup(argv[0]);
    /* GetIteratorDirect: propagates as is, no IteratorClose */
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        goto step_exception;
    if (argc > 1) {
        acc = js_dup(argv[1]);
        idx = 0;
    } else {
        acc = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
        if (JS_IsException(acc))
            goto step_exception;
        if (done) {
            /* the iterator is already done, don't close it */
            JS_ThrowTypeError(ctx, "Iterator.prototype.reduce requires an initial value or an iterator that is not done.");
            goto step_exception;
        }
        idx = 1;
    }
    for (/* empty */; /*empty*/; idx++) {
        item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
        if (JS_IsException(item))
            goto step_exception;
        if (done)
            break;
        index_val = js_int64(idx);
        args[0] = acc;
        args[1] = item;
        args[2] = index_val;
        ret = JS_Call(ctx, func, JS_UNDEFINED, countof(args), args);
        JS_FreeValue(ctx, item);
        JS_FreeValue(ctx, index_val);
        if (JS_IsException(ret))
            goto exception;
        JS_FreeValue(ctx, acc);
        acc = ret;
        index_val = JS_UNDEFINED;
        ret = JS_UNDEFINED;
        item = JS_UNDEFINED;
    }
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return acc;
exception:
    // IfAbruptCloseIterator
    JS_IteratorClose(ctx, this_val, true);
step_exception:
    /* GetIteratorDirect and IteratorStepValue leave the iterator alone */
    JS_FreeValue(ctx, acc);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_toArray(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv)
{
    JSValue item, method, result;
    int64_t idx;
    int done;

    result = JS_UNDEFINED;
    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    result = JS_NewArray(ctx);
    if (JS_IsException(result))
        goto exception;
    for (idx = 0; /*empty*/; idx++) {
        item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
        if (JS_IsException(item))
            goto exception;
        if (done)
            break;
        if (JS_DefinePropertyValueInt64(ctx, result, idx, item,
                                        JS_PROP_C_W_E | JS_PROP_THROW) < 0)
            goto exception;
    }
    if (JS_SetProperty(ctx, result, JS_ATOM_length, js_uint32(idx)) < 0)
        goto exception;
    JS_FreeValue(ctx, method);
    return result;
exception:
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_join(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv)
{
    JSValue item, method, sep = JS_UNDEFINED;
    StringBuffer b_s, *b = &b_s;
    JSString *p = NULL;
    bool first;
    int c, done;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    c = ',';    /* default separator */
    if (!JS_IsUndefined(argv[0])) {
        sep = JS_ToString(ctx, argv[0]);
        if (JS_IsException(sep)) {
            JS_IteratorClose(ctx, this_val, /*is_exception_pending*/true);
            return JS_EXCEPTION;
        }
        p = JS_VALUE_GET_STRING(sep);
        if (p->len == 1 && !p->is_wide_char)
            c = str8(p)[0];
        else
            c = -1;
    }
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method)) {
        JS_FreeValue(ctx, sep);
        return JS_EXCEPTION;
    }
    string_buffer_init(ctx, b, 0);
    for (first = true; /*empty*/; first = false) {
        item = JS_IteratorNext(ctx, this_val, method, 0, NULL, &done);
        if (JS_IsException(item))
            goto fail;
        if (done)
            break;
        if (!first) {
            if (c >= 0)
                string_buffer_putc8(b, c);
            else
                string_buffer_concat(b, p, 0, p->len);
        }
        /* nullish values contribute the empty string */
        if (JS_IsNull(item) || JS_IsUndefined(item)) {
            JS_FreeValue(ctx, item);
            continue;
        }
        if (string_buffer_concat_value_free(b, item))
            goto close;
    }
    JS_FreeValue(ctx, method);
    JS_FreeValue(ctx, sep);
    return string_buffer_end(b);

close:
    JS_IteratorClose(ctx, this_val, /*is_exception_pending*/true);
fail:
    string_buffer_free(b);
    JS_FreeValue(ctx, method);
    JS_FreeValue(ctx, sep);
    return JS_EXCEPTION;
}

static JSValue js_async_dispose_to_undef(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv,
                                         int magic, JSValueConst *func_data);

static JSValue js_iterator_proto_dispose(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv)
{
    JSValue method;

    method = JS_GetProperty(ctx, this_val, JS_ATOM_return);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    if (JS_IsUndefined(method))
        return JS_UNDEFINED;
    return JS_CallFree(ctx, method, this_val, 0, NULL);
}

static JSValue js_async_iterator_proto_dispose(JSContext *ctx,
                                               JSValueConst this_val,
                                               int argc, JSValueConst *argv)
{
    JSValue method, ret, promise, undef_fn, then_args[1], result;
    JSValue undef = JS_UNDEFINED;

    method = JS_GetProperty(ctx, this_val, JS_ATOM_return);
    if (JS_IsException(method)) {
        JSValue exc = JS_GetException(ctx);
        JSValue p = js_promise_resolve(ctx, ctx->promise_ctor, 1, vc(&exc), 1);
        JS_FreeValue(ctx, exc);
        return p;
    }
    if (JS_IsUndefined(method)) {
        return js_promise_resolve(ctx, ctx->promise_ctor, 1, vc(&undef), 0);
    }
    ret = JS_Call(ctx, method, this_val, 0, NULL);
    JS_FreeValue(ctx, method);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        JSValue p = js_promise_resolve(ctx, ctx->promise_ctor, 1, vc(&exc), 1);
        JS_FreeValue(ctx, exc);
        return p;
    }
    /* Wrap in Promise.resolve(ret).then(() => undefined) */
    promise = js_promise_resolve(ctx, ctx->promise_ctor, 1, vc(&ret), 0);
    JS_FreeValue(ctx, ret);
    if (JS_IsException(promise))
        return promise;
    undef_fn = JS_NewCFunctionData(ctx, js_async_dispose_to_undef, 0, 0, 0,
                                   NULL);
    if (JS_IsException(undef_fn)) {
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    then_args[0] = undef_fn;
    result = JS_Invoke(ctx, promise, JS_ATOM_then, 1, vc(then_args));
    JS_FreeValue(ctx, undef_fn);
    JS_FreeValue(ctx, promise);
    return result;
}

static JSValue js_iterator_proto_iterator(JSContext *ctx, JSValueConst this_val,
                                          int argc, JSValueConst *argv)
{
    return js_dup(this_val);
}

static JSValue js_iterator_proto_get_toStringTag(JSContext *ctx, JSValueConst this_val)
{
    return JS_AtomToString(ctx, JS_ATOM_Iterator);
}

static JSValue js_iterator_proto_set_toStringTag(JSContext *ctx, JSValueConst this_val, JSValueConst val)
{
    int res;

    if (check_iterator(ctx, this_val) < 0)
        return JS_EXCEPTION;
    if (js_same_value(ctx, this_val, ctx->class_proto[JS_CLASS_ITERATOR]))
        return JS_ThrowTypeError(ctx, "Cannot assign to read-only property");
    res = JS_GetOwnProperty(ctx, NULL, this_val, JS_ATOM_Symbol_toStringTag);
    if (res < 0)
        return JS_EXCEPTION;
    if (res) {
        if (JS_SetProperty(ctx, this_val, JS_ATOM_Symbol_toStringTag, js_dup(val)) < 0)
            return JS_EXCEPTION;
    } else {
        if (JS_DefinePropertyValueConst(ctx, this_val, JS_ATOM_Symbol_toStringTag, val, JS_PROP_C_W_E | JS_PROP_THROW) < 0)
            return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

static void js_iterator_helper_finalizer(JSRuntime *rt, JSValueConst val)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorHelperData *it = p->u.iterator_helper_data;
    if (it) {
        JS_FreeValueRT(rt, it->obj);
        JS_FreeValueRT(rt, it->func);
        JS_FreeValueRT(rt, it->next);
        JS_FreeValueRT(rt, it->inner);
        JS_FreeValueRT(rt, it->inner_next);
        while (it->buf_count > 0)
            JS_FreeValueRT(rt, it->buf[--it->buf_count]);
        js_free_rt(rt, it->buf);
        js_free_rt(rt, it);
    }
}

static void js_iterator_helper_mark(JSRuntime *rt, JSValueConst val,
                                   JS_MarkFunc *mark_func)
{
    JSObject *p = JS_VALUE_GET_OBJ(val);
    JSIteratorHelperData *it = p->u.iterator_helper_data;
    if (it) {
        JS_MarkValue(rt, it->obj, mark_func);
        JS_MarkValue(rt, it->func, mark_func);
        JS_MarkValue(rt, it->next, mark_func);
        JS_MarkValue(rt, it->inner, mark_func);
        JS_MarkValue(rt, it->inner_next, mark_func);
        for (int i = 0; i < it->buf_count; i++)
            JS_MarkValue(rt, it->buf[i], mark_func);
    }
}

static JSValue js_iterator_helper_next(JSContext *ctx, JSValueConst this_val,
                                      int argc, JSValueConst *argv,
                                      int *pdone, int magic)
{
    JSIteratorHelperData *it;
    bool finished;
    JSValue ret;

    *pdone = false;
    finished = false;

    // Iterator.concat() objects are Iterator Helpers too
    if (JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(this_val)->class_id == JS_CLASS_ITERATOR_CONCAT) {
        if (magic == GEN_MAGIC_RETURN)
            return js_iterator_concat_return(ctx, this_val, argc, argv, pdone,
                                             magic);
        return js_iterator_concat_next(ctx, this_val, argc, argv, pdone, magic);
    }
    // and so are Iterator.zip() and Iterator.zipKeyed() objects
    if (JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(this_val)->class_id == JS_CLASS_ITERATOR_ZIP) {
        *pdone = false;
        return js_iterator_zip_next(ctx, this_val, argc, argv, pdone, magic);
    }

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_HELPER);
    if (!it)
        return JS_EXCEPTION;
    if (it->executing)
        return JS_ThrowTypeError(ctx, "cannot invoke a running iterator");
    if (it->done) {
        *pdone = true;
        return JS_UNDEFINED;
    }
    if (magic == GEN_MAGIC_RETURN && !it->started) {
        /* suspended-start: the generator is completed before the
           underlying iterator is closed */
        it->done = 1;
        *pdone = true;
        if (JS_IteratorClose(ctx, it->obj, false))
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    }
    it->started = 1;
    it->executing = 1;

    switch (it->kind) {
    case JS_ITERATOR_HELPER_KIND_CHUNKS:
    case JS_ITERATOR_HELPER_KIND_WINDOWS:
        {
            bool windows = it->kind == JS_ITERATOR_HELPER_KIND_WINDOWS;
            JSValue item;

            if (magic == GEN_MAGIC_RETURN)
                goto close;
            for (;;) {
                item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
                if (JS_IsException(item))
                    goto step_fail;
                if (*pdone) {
                    JS_FreeValue(ctx, item);
                    // flush the buffer, then stop
                    finished = true;
                    ret = JS_UNDEFINED;
                    if (it->buf_count < 1)
                        goto done;
                    if (windows) {
                        /* a full window was already yielded */
                        if (!it->allow_partial || it->buf_count >= it->count)
                            goto done;
                        ret = js_create_array(ctx, it->buf_count, vc(it->buf));
                    } else {
                        ret = JS_NewArrayFrom(ctx, it->buf_count, it->buf);
                        it->buf_count = 0; // ownership transferred
                    }
                    if (JS_IsException(ret))
                        goto step_fail;
                    *pdone = false;
                    goto done;
                }
                if (windows && it->buf_count == it->count) {
                    /* slide the window */
                    JS_FreeValue(ctx, it->buf[0]);
                    it->buf_count--;
                    memmove(it->buf, &it->buf[1],
                            it->buf_count * sizeof(*it->buf));
                }
                if (js_resize_array(ctx, (void **)&it->buf, sizeof(*it->buf),
                                    &it->buf_size, it->buf_count + 1)) {
                    JS_FreeValue(ctx, item);
                    goto step_fail;
                }
                it->buf[it->buf_count++] = item;
                if (it->buf_count == it->count) {
                    if (windows) {
                        ret = js_create_array(ctx, it->buf_count, vc(it->buf));
                    } else {
                        ret = JS_NewArrayFrom(ctx, it->buf_count, it->buf);
                        it->buf_count = 0; // ownership transferred
                    }
                    if (JS_IsException(ret))
                        goto step_fail;
                    goto done;
                }
            }
        }
        break;
    case JS_ITERATOR_HELPER_KIND_DROP:
        {
            JSValue item;
            if (magic == GEN_MAGIC_RETURN)
                goto close;
            while (it->count > 0) {
                it->count--;
                item = JS_IteratorNext1(ctx, it->obj, it->next, 0, NULL, pdone,
                                        JS_ITERATOR_NEXT_DROP_VALUE);
                if (JS_IsException(item))
                    goto step_fail;
                if (*pdone) {
                    ret = JS_UNDEFINED;
                    goto done;
                }
            }
            item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
            if (JS_IsException(item))
                goto step_fail;
            ret = item;
            goto done;
        }
        break;
    case JS_ITERATOR_HELPER_KIND_FILTER:
        {
            JSValue item, selected, index_val;
            JSValueConst args[2];
            if (magic == GEN_MAGIC_RETURN)
                goto close;
        filter_again:
            item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
            if (JS_IsException(item))
                goto step_fail;
            if (*pdone) {
                ret = item;
                goto done;
            }
            index_val = js_int64(it->count++);
            args[0] = item;
            args[1] = index_val;
            selected = JS_Call(ctx, it->func, JS_UNDEFINED, countof(args), args);
            JS_FreeValue(ctx, index_val);
            if (JS_IsException(selected)) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            if (JS_ToBoolFree(ctx, selected)) {
                ret = item;
                goto done;
            }
            JS_FreeValue(ctx, item);
            goto filter_again;
        }
        break;
    case JS_ITERATOR_HELPER_KIND_FLAT_MAP:
        {
            JSValue item, method, index_val, iter;
            JSValueConst args[2];
            if (magic == GEN_MAGIC_RETURN)
                goto close;
        flat_map_again:
            if (JS_IsUndefined(it->inner)) {
                item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
                if (JS_IsException(item))
                    goto step_fail;
                if (*pdone) {
                    ret = item;
                    goto done;
                }
                index_val = js_int64(it->count++);
                args[0] = item;
                args[1] = index_val;
                ret = JS_Call(ctx, it->func, JS_UNDEFINED, countof(args), args);
                JS_FreeValue(ctx, item);
                JS_FreeValue(ctx, index_val);
                if (JS_IsException(ret))
                    goto fail;
                if (!JS_IsObject(ret)) {
                    JS_FreeValue(ctx, ret);
                    JS_ThrowTypeError(ctx, "not an object");
                    goto fail;
                }
                method = JS_GetProperty(ctx, ret, JS_ATOM_Symbol_iterator);
                if (JS_IsException(method)) {
                    JS_FreeValue(ctx, ret);
                    goto fail;
                }
                if (JS_IsNull(method) || JS_IsUndefined(method)) {
                    JS_FreeValue(ctx, method);
                    iter = ret;
                } else {
                    iter = JS_GetIterator2(ctx, ret, method);
                    JS_FreeValue(ctx, method);
                    JS_FreeValue(ctx, ret);
                    if (JS_IsException(iter))
                        goto fail;
                }

                it->inner = iter;
                method = JS_GetProperty(ctx, it->inner, JS_ATOM_next);
                if (JS_IsException(method)) {
                inner_fail:
                    // the outer iterator is closed at |fail|
                    JS_FreeValue(ctx, it->inner);
                    it->inner = JS_UNDEFINED;
                    JS_FreeValue(ctx, it->inner_next);
                    it->inner_next = JS_UNDEFINED;
                    goto fail;
                }
                it->inner_next = method;
            }

            item = JS_IteratorNext(ctx, it->inner, it->inner_next, 0, NULL, pdone);
            if (JS_IsException(item))
                goto inner_fail;
            if (*pdone) {
                *pdone = false; // The outer iterator must continue.
                JS_FreeValue(ctx, it->inner);
                it->inner = JS_UNDEFINED;
                JS_FreeValue(ctx, it->inner_next);
                it->inner_next = JS_UNDEFINED;
                goto flat_map_again;
            }
            ret = item;
            goto done;
        }
        break;
    case JS_ITERATOR_HELPER_KIND_MAP:
        {
            JSValue item, index_val;
            JSValueConst args[2];
            if (magic == GEN_MAGIC_RETURN)
                goto close;
            item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
            if (JS_IsException(item))
                goto step_fail;
            if (*pdone) {
                ret = item;
                goto done;
            }
            index_val = js_int64(it->count++);
            args[0] = item;
            args[1] = index_val;
            ret = JS_Call(ctx, it->func, JS_UNDEFINED, countof(args), args);
            JS_FreeValue(ctx, index_val);
            JS_FreeValue(ctx, item);
            if (JS_IsException(ret))
                goto fail;
            goto done;
        }
        break;
    case JS_ITERATOR_HELPER_KIND_TAKE:
        {
            JSValue item;
            if (magic == GEN_MAGIC_RETURN || it->count == 0)
                goto close;
            it->count--;
            item = JS_IteratorNext(ctx, it->obj, it->next, 0, NULL, pdone);
            if (JS_IsException(item))
                goto step_fail;
            ret = item;
            goto done;
        }
        break;
    default:
        abort();
    }

close:
    *pdone = true;
    ret = JS_UNDEFINED;
    if (!JS_IsUndefined(it->inner)) {
        if (JS_IteratorClose(ctx, it->inner, false))
            ret = JS_EXCEPTION;
        JS_FreeValue(ctx, it->inner);
        it->inner = JS_UNDEFINED;
        JS_FreeValue(ctx, it->inner_next);
        it->inner_next = JS_UNDEFINED;
    }
    if (JS_IteratorClose(ctx, it->obj, JS_IsException(ret)))
        ret = JS_EXCEPTION;

done:
    it->done = finished || (magic == GEN_MAGIC_NEXT ? *pdone : 1);
    it->executing = 0;
    if (it->done && it->buf) {
        while (it->buf_count > 0)
            JS_FreeValue(ctx, it->buf[--it->buf_count]);
        js_free(ctx, it->buf);
        it->buf = NULL;
        it->buf_size = 0;
    }
    return ret;
step_fail:
    // IteratorStepValue doesn't close the iterator
    finished = true;
    ret = JS_EXCEPTION;
    goto done;
fail:
    // IfAbruptCloseIterator
    finished = true;
    JS_IteratorClose(ctx, it->obj, true);
    ret = JS_EXCEPTION;
    goto done;
}

static const JSCFunctionListEntry js_iterator_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_concat], 0, js_iterator_concat ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_from], 1, js_iterator_from ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_zip], 1, js_iterator_zip, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_zipKeyed], 1, js_iterator_zip, 1 ),
};

static const JSCFunctionListEntry js_iterator_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_toArray], 0, js_iterator_proto_toArray ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_forEach], 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_FOR_EACH ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_some], 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_SOME ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_every], 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_EVERY ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_find], 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_FIND),
    JS_CFUNC_DEF(&builtin[JS_ATOM_reduce], 1, js_iterator_proto_reduce ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_map], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_MAP ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_filter], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_FILTER ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_take], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_TAKE ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_drop], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_DROP ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_flatMap], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_FLAT_MAP ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_chunks], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_CHUNKS ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_windows], 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_WINDOWS ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_includes], 1, js_iterator_proto_includes ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_join], 1, js_iterator_proto_join ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_Symbol_iterator], 0, js_iterator_proto_iterator ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_Symbol_dispose], 0, js_iterator_proto_dispose ),
    JS_CGETSET_DEF(&builtin[JS_ATOM_Symbol_toStringTag], js_iterator_proto_get_toStringTag, js_iterator_proto_set_toStringTag),
};

static const JSCFunctionListEntry js_iterator_helper_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF(&builtin[JS_ATOM_next], 0, js_iterator_helper_next, GEN_MAGIC_NEXT ),
    JS_ITERATOR_NEXT_DEF(&builtin[JS_ATOM_return], 0, js_iterator_helper_next, GEN_MAGIC_RETURN ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "Iterator Helper", JS_PROP_CONFIGURABLE ),
};

static const JSCFunctionListEntry js_array_unscopables_funcs[] = {
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_at], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_copyWithin], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_entries], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_fill], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_find], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_findIndex], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_findLast], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_findLastIndex], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_flat], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_flatMap], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_includes], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_keys], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_toReversed], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_toSorted], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_toSpliced], 1, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF(&builtin[JS_ATOM_values], 1, JS_PROP_C_W_E),
};

static const JSCFunctionListEntry js_array_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_at], 1, js_array_at ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_with], 2, js_array_with ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_concat], 1, js_array_concat ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_every], 1, js_array_every, special_every ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_some], 1, js_array_every, special_some ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_forEach], 1, js_array_every, special_forEach ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_map], 1, js_array_every, special_map ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_filter], 1, js_array_every, special_filter ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_reduce], 1, js_array_reduce, special_reduce ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_reduceRight], 1, js_array_reduce, special_reduceRight ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_fill], 1, js_array_fill ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_find], 1, js_array_find, ArrayFind ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_findIndex], 1, js_array_find, ArrayFindIndex ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_findLast], 1, js_array_find, ArrayFindLast ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_findLastIndex], 1, js_array_find, ArrayFindLastIndex ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_indexOf], 1, js_array_indexOf ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_lastIndexOf], 1, js_array_lastIndexOf ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_includes], 1, js_array_includes ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_join], 1, js_array_join, 0 ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_toString], 0, js_array_toString ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_toLocaleString], 0, js_array_join, 1 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_pop], 0, js_array_pop, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_push], 1, js_array_push, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_shift], 0, js_array_pop, 1 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_unshift], 1, js_array_push, 1 ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_reverse], 0, js_array_reverse ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_toReversed], 0, js_array_toReversed ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_sort], 1, js_array_sort ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_toSorted], 1, js_array_toSorted ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_slice], 2, js_array_slice, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_splice], 2, js_array_slice, 1 ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_toSpliced], 2, js_array_toSpliced ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_copyWithin], 2, js_array_copyWithin ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_flatMap], 1, js_array_flatten, 1 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_flat], 0, js_array_flatten, 0 ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_values], 0, js_create_array_iterator, JS_ITERATOR_KIND_VALUE ),
    JS_ALIAS_DEF(&builtin[JS_ATOM_Symbol_iterator], &builtin[JS_ATOM_values] ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_keys], 0, js_create_array_iterator, JS_ITERATOR_KIND_KEY ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_entries], 0, js_create_array_iterator, JS_ITERATOR_KIND_KEY_AND_VALUE ),
    JS_OBJECT_DEF(&builtin[JS_ATOM_Symbol_unscopables], js_array_unscopables_funcs, countof(js_array_unscopables_funcs), JS_PROP_CONFIGURABLE ),
};

static const JSCFunctionListEntry js_array_iterator_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF(&builtin[JS_ATOM_next], 0, js_array_iterator_next, 0 ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "Array Iterator", JS_PROP_CONFIGURABLE ),
};

/* Number */

