/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
/* Atomics */
#ifdef CONFIG_ATOMICS

typedef enum AtomicsOpEnum {
    ATOMICS_OP_ADD,
    ATOMICS_OP_AND,
    ATOMICS_OP_OR,
    ATOMICS_OP_SUB,
    ATOMICS_OP_XOR,
    ATOMICS_OP_EXCHANGE,
    ATOMICS_OP_COMPARE_EXCHANGE,
    ATOMICS_OP_LOAD,
} AtomicsOpEnum;

static JSObject *js_atomics_get_buf(JSContext *ctx,
                                    JSValueConst obj, JSValueConst idx_val,
                                    JSArrayBuffer **pabuf,
                                    uint64_t *pindex, int is_waitable,
                                    bool is_write)
{
    JSObject *p;
    JSTypedArray *ta;
    JSArrayBuffer *abuf;
    uint64_t idx;
    uint32_t len;
    bool err;

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        goto fail;
    p = JS_VALUE_GET_OBJ(obj);
    if (is_waitable)
        err = (p->class_id != JS_CLASS_INT32_ARRAY &&
               p->class_id != JS_CLASS_BIG_INT64_ARRAY);
    else
        err = !(p->class_id >= JS_CLASS_INT8_ARRAY &&
                p->class_id <= JS_CLASS_BIG_UINT64_ARRAY);
    if (err) {
    fail:
        JS_ThrowTypeError(ctx, "Argument needs to be a typed array.");
        return NULL;
    }
    ta = p->u.typed_array;
    abuf = ta->buffer->u.array_buffer;
    if (!abuf->shared) {
        if (is_waitable == 2) {
            JS_ThrowTypeError(ctx, "not a SharedArrayBuffer TypedArray");
            return NULL;
        }
        if (abuf->detached) {
            JS_ThrowTypeErrorDetachedArrayBuffer(ctx);
            return NULL;
        }
    }
    if (is_write && abuf->immutable) {
        JS_ThrowTypeError(ctx, "ArrayBuffer is immutable");
        return NULL;
    }
    if (typed_array_is_oob(p)) {
        JS_ThrowTypeErrorArrayBufferOOB(ctx);
        return NULL;
    }
    /* the length is read before the index conversion */
    len = p->u.array.count;
    if (JS_ToIndex(ctx, &idx, idx_val)) {
        return NULL;
    }
    if (idx >= len) {
        JS_ThrowRangeError(ctx, "Access index out of bounds for atomic access.");
        return NULL;
    }
    if (pabuf)
        *pabuf = abuf;
    *pindex = idx;
    return p;
}

/* check if an evil .valueOf has resized or detached the array */
static int js_atomics_revalidate(JSContext *ctx, JSObject *p, uint64_t idx)
{
    if (typed_array_is_oob(p)) {
        JS_ThrowTypeErrorArrayBufferOOB(ctx);
        return -1;
    }
    if (idx >= p->u.array.count) {
        JS_ThrowRangeError(ctx, "Access index out of bounds for atomic access.");
        return -1;
    }
    return 0;
}

static JSValue js_atomics_op(JSContext *ctx,
                             JSValueConst this_obj,
                             int argc, JSValueConst *argv, int op)
{
    int size_log2;
    uint64_t v, a, rep_val, idx;
    void *ptr;
    JSObject *p;
    JSValue ret;

    p = js_atomics_get_buf(ctx, argv[0], argv[1], NULL, &idx, 0,
                           op != ATOMICS_OP_LOAD);
    if (!p)
        return JS_EXCEPTION;
    size_log2 = typed_array_size_log2(p->class_id);
    rep_val = 0;
    if (op == ATOMICS_OP_LOAD) {
        v = 0;
    } else {
        if (size_log2 == 3) {
            int64_t v64;
            if (JS_ToBigInt64(ctx, &v64, argv[2]))
                return JS_EXCEPTION;
            v = v64;
            if (op == ATOMICS_OP_COMPARE_EXCHANGE) {
                if (JS_ToBigInt64(ctx, &v64, argv[3]))
                    return JS_EXCEPTION;
                rep_val = v64;
            }
        } else {
			uint32_t v32;
			if (JS_ToUint32(ctx, &v32, argv[2]))
				return JS_EXCEPTION;
			v = v32;
			if (op == ATOMICS_OP_COMPARE_EXCHANGE) {
				if (JS_ToUint32(ctx, &v32, argv[3]))
					return JS_EXCEPTION;
				rep_val = v32;
			}
        }
   }

    if (js_atomics_revalidate(ctx, p, idx))
        return JS_EXCEPTION;

    ptr = p->u.array.u.uint8_ptr + ((uintptr_t)idx << size_log2);

   switch(op | (size_log2 << 3)) {

#define OP(op_name, func_name)                          \
    case ATOMICS_OP_ ## op_name | (0 << 3):             \
       a = func_name((_Atomic uint8_t *)ptr, v);        \
       break;                                           \
    case ATOMICS_OP_ ## op_name | (1 << 3):             \
        a = func_name((_Atomic uint16_t *)ptr, v);      \
        break;                                          \
    case ATOMICS_OP_ ## op_name | (2 << 3):             \
        a = func_name((_Atomic uint32_t *)ptr, v);      \
        break;                                          \
    case ATOMICS_OP_ ## op_name | (3 << 3):             \
        a = func_name((_Atomic uint64_t *)ptr, v);      \
        break;
        OP(ADD, atomic_fetch_add)
        OP(AND, atomic_fetch_and)
        OP(OR, atomic_fetch_or)
        OP(SUB, atomic_fetch_sub)
        OP(XOR, atomic_fetch_xor)
        OP(EXCHANGE, atomic_exchange)
#undef OP

    case ATOMICS_OP_LOAD | (0 << 3):
        a = atomic_load((_Atomic uint8_t *)ptr);
        break;
    case ATOMICS_OP_LOAD | (1 << 3):
        a = atomic_load((_Atomic uint16_t *)ptr);
        break;
    case ATOMICS_OP_LOAD | (2 << 3):
        a = atomic_load((_Atomic uint32_t *)ptr);
        break;
    case ATOMICS_OP_LOAD | (3 << 3):
        a = atomic_load((_Atomic uint64_t *)ptr);
        break;
    case ATOMICS_OP_COMPARE_EXCHANGE | (0 << 3):
        {
            uint8_t v1 = v;
            atomic_compare_exchange_strong((_Atomic uint8_t *)ptr, &v1, rep_val);
            a = v1;
        }
        break;
    case ATOMICS_OP_COMPARE_EXCHANGE | (1 << 3):
        {
            uint16_t v1 = v;
            atomic_compare_exchange_strong((_Atomic uint16_t *)ptr, &v1, rep_val);
            a = v1;
        }
        break;
    case ATOMICS_OP_COMPARE_EXCHANGE | (2 << 3):
        {
            uint32_t v1 = v;
            atomic_compare_exchange_strong((_Atomic uint32_t *)ptr, &v1, rep_val);
            a = v1;
        }
        break;
    case ATOMICS_OP_COMPARE_EXCHANGE | (3 << 3):
        {
            uint64_t v1 = v;
            atomic_compare_exchange_strong((_Atomic uint64_t *)ptr, &v1, rep_val);
            a = v1;
        }
        break;
    default:
        abort();
    }

    switch(p->class_id) {
    case JS_CLASS_INT8_ARRAY:
        a = (int8_t)a;
        goto done;
    case JS_CLASS_UINT8_ARRAY:
        a = (uint8_t)a;
        goto done;
    case JS_CLASS_INT16_ARRAY:
        a = (int16_t)a;
        goto done;
    case JS_CLASS_UINT16_ARRAY:
        a = (uint16_t)a;
        goto done;
    case JS_CLASS_INT32_ARRAY:
    done:
        ret = js_int32(a);
        break;
    case JS_CLASS_UINT32_ARRAY:
        ret = js_uint32(a);
        break;
    case JS_CLASS_BIG_INT64_ARRAY:
        ret = JS_NewBigInt64(ctx, a);
        break;
    case JS_CLASS_BIG_UINT64_ARRAY:
        ret = JS_NewBigUint64(ctx, a);
        break;
    default:
        abort();
    }
    return ret;
}

static JSValue js_atomics_store(JSContext *ctx,
                                JSValueConst this_obj,
                                int argc, JSValueConst *argv)
{
    int size_log2;
    uint64_t idx;
    void *ptr;
    JSObject *p;
    JSValue ret;

    p = js_atomics_get_buf(ctx, argv[0], argv[1], NULL, &idx, 0, true);
    if (!p)
        return JS_EXCEPTION;
    size_log2 = typed_array_size_log2(p->class_id);
    if (size_log2 == 3) {
        int64_t v64;
        ret = JS_ToBigIntFree(ctx, js_dup(argv[2]));
        if (JS_IsException(ret))
            return ret;
        if (JS_ToBigInt64(ctx, &v64, ret)) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
        if (js_atomics_revalidate(ctx, p, idx)) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
        ptr = p->u.array.u.uint8_ptr + ((uintptr_t)idx << size_log2);
        atomic_store((_Atomic uint64_t *)ptr, v64);
    } else {
        uint32_t v;
        /* XXX: spec, would be simpler to return the written value */
        ret = JS_ToIntegerFree(ctx, js_dup(argv[2]));
        if (JS_IsException(ret))
            return ret;
        if (JS_ToUint32(ctx, &v, ret)) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
        if (js_atomics_revalidate(ctx, p, idx)) {
            JS_FreeValue(ctx, ret);
            return JS_EXCEPTION;
        }
        ptr = p->u.array.u.uint8_ptr + ((uintptr_t)idx << size_log2);
        switch(size_log2) {
        case 0:
            atomic_store((_Atomic uint8_t *)ptr, v);
            break;
        case 1:
            atomic_store((_Atomic uint16_t *)ptr, v);
            break;
        case 2:
            atomic_store((_Atomic uint32_t *)ptr, v);
            break;
        default:
            abort();
        }
    }
    return ret;
}

static JSValue js_atomics_isLockFree(JSContext *ctx,
                                     JSValueConst this_obj,
                                     int argc, JSValueConst *argv)
{
    int v, ret;
    if (JS_ToInt32Sat(ctx, &v, argv[0]))
        return JS_EXCEPTION;
    ret = (v == 1 || v == 2 || v == 4 || v == 8);
    return js_bool(ret);
}

typedef struct JSAtomicsWaiter {
    struct list_head link;
    bool linked;
    js_cond_t cond; /* not used by waitAsync() */
    int32_t *ptr;
    /* the rest is for waitAsync() only; rt is NULL for wait() */
    JSRuntime *rt;
    JSContext *ctx;
    struct list_head rt_link;
    uint64_t deadline; /* in ns, UINT64_MAX if none */
    JSValue resolve;
    JSValue buffer; /* so that no other buffer gets the same address */
} JSAtomicsWaiter;

static js_once_t js_atomics_once = JS_ONCE_INIT;
static js_mutex_t js_atomics_mutex;
static struct list_head js_atomics_waiter_list =
    LIST_HEAD_INIT(js_atomics_waiter_list);

// no-op: Atomics.pause() is not allowed to block or yield to another
// thread, only to hint the CPU that it should back off for a bit;
// the amount of work we do here is a good enough substitute
static JSValue js_atomics_pause(JSContext *ctx, JSValueConst this_obj,
                                int argc, JSValueConst *argv)
{
    double d;

    if (argc > 0) {
        switch (JS_VALUE_GET_NORM_TAG(argv[0])) {
        case JS_TAG_FLOAT64: // accepted if and only if fraction == 0.0
            d = JS_VALUE_GET_FLOAT64(argv[0]);
            if (isfinite(d))
                if (0 == modf(d, &d))
                    break;
            // fallthru
        default:
            return JS_ThrowTypeError(ctx, "not an integral number");
        case JS_TAG_UNDEFINED:
        case JS_TAG_INT:
            break;
        }
    }
    return JS_UNDEFINED;
}

/* wakes up the thread of the runtime */
void JS_SetAsyncWaitFunc(JSRuntime *rt, JSAsyncWaitFunc *func, void *opaque)
{
    rt->async_wait_func = func;
    rt->async_wait_opaque = opaque;
}

static void js_atomics_free_waiter(JSRuntime *rt, JSAtomicsWaiter *waiter)
{
    list_del(&waiter->rt_link);
    JS_FreeValueRT(rt, waiter->resolve);
    JS_FreeValueRT(rt, waiter->buffer);
    js_free_rt(rt, waiter);
}

static void js_atomics_free_waiters(JSRuntime *rt)
{
    struct list_head *el, *el1;

    if (list_empty(&rt->async_waiters))
        return;
    js_mutex_lock(&js_atomics_mutex);
    list_for_each(el, &rt->async_waiters)
        list_del(&list_entry(el, JSAtomicsWaiter, rt_link)->link);
    js_mutex_unlock(&js_atomics_mutex);
    list_for_each_safe(el, el1, &rt->async_waiters)
        js_atomics_free_waiter(rt, list_entry(el, JSAtomicsWaiter, rt_link));
}

int64_t JS_PollAsyncWaiters(JSRuntime *rt)
{
    struct list_head *el, *el1, done;
    JSAtomicsWaiter *waiter;
    uint64_t now, next = UINT64_MAX;
    JSValue val, ret;

    if (list_empty(&rt->async_waiters))
        return -1;
    now = js__hrtime_ns();
    init_list_head(&done);
    js_mutex_lock(&js_atomics_mutex);
    list_for_each_safe(el, el1, &rt->async_notified) {
        list_del(el);
        list_add_tail(el, &done);
    }
    list_for_each(el, &rt->async_waiters) {
        waiter = list_entry(el, JSAtomicsWaiter, rt_link);
        if (!waiter->linked)
            continue;
        if (waiter->deadline <= now) {
            /* 'linked' stays true: it was not notified */
            list_del(&waiter->link);
            list_add_tail(&waiter->link, &done);
        } else if (waiter->deadline < next) {
            next = waiter->deadline;
        }
    }
    js_mutex_unlock(&js_atomics_mutex);

    list_for_each_safe(el, el1, &done) {
        JSContext *ctx;
        waiter = list_entry(el, JSAtomicsWaiter, link);
        ctx = waiter->ctx;
        val = JS_AtomToString(ctx, waiter->linked ? JS_ATOM_timed_out : JS_ATOM_ok);
        ret = JS_Call(ctx, waiter->resolve, JS_UNDEFINED, 1, vc(&val));
        if (JS_IsException(ret))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, ret);
        JS_FreeValue(ctx, val);
        js_atomics_free_waiter(rt, waiter);
    }
    if (list_empty(&rt->async_waiters))
        return -1;
    if (next == UINT64_MAX)
        return INT64_MAX;
    /* rounded up, so that the caller does not come back too early */
    return (next - now + 999999) / 1000000;
}

/* the result of waitAsync(); takes ownership of value */
static JSValue js_atomics_async_result(JSContext *ctx, bool async, JSValue value)
{
    JSValue obj;

    if (JS_IsException(value))
        return value;
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, value);
        return obj;
    }
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_async, js_bool(async), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, value);
        goto fail;
    }
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_value, value, JS_PROP_C_W_E) < 0) {
    fail:
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

/* magic: true for waitAsync() */
static JSValue js_atomics_wait(JSContext *ctx,
                               JSValueConst this_obj,
                               int argc, JSValueConst *argv, int is_async)
{
    int64_t v;
    int32_t v32;
    void *ptr;
    int64_t timeout;
    uint64_t idx;
    JSObject *p;
    JSAtomicsWaiter waiter_s, *waiter;
    int ret, size_log2, res;
    double d;
    JSValue promise = JS_UNDEFINED, resolving_funcs[2];

    p = js_atomics_get_buf(ctx, argv[0], argv[1], NULL, &idx, 2, false);
    if (!p)
        return JS_EXCEPTION;
    size_log2 = typed_array_size_log2(p->class_id);
    if (size_log2 == 3) {
        if (JS_ToBigInt64(ctx, &v, argv[2]))
            return JS_EXCEPTION;
    } else {
        if (JS_ToInt32(ctx, &v32, argv[2]))
            return JS_EXCEPTION;
        v = v32;
    }
    if (JS_ToFloat64(ctx, &d, argv[3]))
        return JS_EXCEPTION;
    if (isnan(d) || d >= 0x1p63)
        timeout = INT64_MAX;
    else if (d < 0)
        timeout = 0;
    else
        timeout = (int64_t)d;
    if (!is_async && !ctx->rt->can_block)
        return JS_ThrowTypeError(ctx, "cannot block in this thread");

    /* check if an evil .valueOf has resized or detached the array */
    if (idx >= p->u.array.count)
        return JS_ThrowRangeError(ctx, "Access index out of bounds for atomic access.");

    ptr = p->u.array.u.uint8_ptr + ((uintptr_t)idx << size_log2);

    waiter = NULL;
    if (is_async && !(d <= 0)) {
        /* everything that can fail comes before the waiter is in the list */
        promise = JS_NewPromiseCapability(ctx, resolving_funcs);
        if (JS_IsException(promise))
            return JS_EXCEPTION;
        JS_FreeValue(ctx, resolving_funcs[1]);
        promise = js_atomics_async_result(ctx, true, promise);
        waiter = JS_IsException(promise) ? NULL : js_mallocz(ctx, sizeof(*waiter));
        if (!waiter) {
            JS_FreeValue(ctx, promise);
            JS_FreeValue(ctx, resolving_funcs[0]);
            return JS_EXCEPTION;
        }
        waiter->rt = ctx->rt;
        waiter->ctx = ctx;
        waiter->resolve = resolving_funcs[0];
        waiter->buffer = js_dup(JS_MKPTR(JS_TAG_OBJECT, p->u.array.u1.typed_array->buffer));
        waiter->deadline = UINT64_MAX;
        if (d < 1e12) /* more than 30 years is forever */
            waiter->deadline = js__hrtime_ns() + (uint64_t)(d * 1e6);
        list_add_tail(&waiter->rt_link, &ctx->rt->async_waiters);
    }

    /* XXX: inefficient if large number of waiters, should hash on
       'ptr' value */
    js_mutex_lock(&js_atomics_mutex);
    if (size_log2 == 3) {
        res = *(int64_t *)ptr != v;
    } else {
        res = *(int32_t *)ptr != v;
    }
    if (is_async) {
        if (!res && waiter) {
            waiter->ptr = ptr;
            waiter->linked = true;
            list_add_tail(&waiter->link, &js_atomics_waiter_list);
        }
        js_mutex_unlock(&js_atomics_mutex);
        if (!res && waiter)
            return promise;
        if (waiter) {
            JS_FreeValue(ctx, promise);
            js_atomics_free_waiter(ctx->rt, waiter);
        }
        return js_atomics_async_result(ctx, false,
            JS_AtomToString(ctx, res ? JS_ATOM_not_equal : JS_ATOM_timed_out));
    }
    if (res) {
        js_mutex_unlock(&js_atomics_mutex);
        return JS_AtomToString(ctx, JS_ATOM_not_equal);
    }

    waiter = &waiter_s;
    waiter->rt = NULL;
    waiter->ptr = ptr;
    js_cond_init(&waiter->cond);
    waiter->linked = true;
    list_add_tail(&waiter->link, &js_atomics_waiter_list);
    ctx->rt->atomics_waiter = waiter;

    /* the system can wake a thread for no reason, or a little before the time */
    if (timeout > INT64_C(1000000000000)) { /* more than 30 years is forever */
        while (waiter->linked && !ctx->rt->atomics_stopped)
            js_cond_wait(&waiter->cond, &js_atomics_mutex);
    } else {
        uint64_t now, left, deadline = js__hrtime_ns() + (uint64_t)timeout * 1000000;
        while (waiter->linked && !ctx->rt->atomics_stopped &&
               (now = js__hrtime_ns()) < deadline) {
            left = min_int64(deadline - now, INT64_C(86400000000000)); /* a day */
            /* whole milliseconds, rounded up */
            js_cond_timedwait(&waiter->cond, &js_atomics_mutex,
                              (left + 999999) / 1000000 * 1000000);
        }
    }
    ret = waiter->linked ? -1 : 0;
    if (waiter->linked)
        list_del(&waiter->link);
    ctx->rt->atomics_waiter = NULL;
    if (ctx->rt->atomics_stopped)
        ret = -2;
    js_mutex_unlock(&js_atomics_mutex);
    js_cond_destroy(&waiter->cond);
    if (ret == -2) {
        JS_ThrowInternalError(ctx, "interrupted");
        JS_SetUncatchableError(ctx, ctx->rt->current_exception);
        return JS_EXCEPTION;
    }
    if (ret == -1) {
        return JS_AtomToString(ctx, JS_ATOM_timed_out);
    } else {
        return JS_AtomToString(ctx, JS_ATOM_ok);
    }
}

static JSValue js_atomics_notify(JSContext *ctx,
                                 JSValueConst this_obj,
                                 int argc, JSValueConst *argv)
{
    struct list_head *el, *el1, waiter_list;
    int size_log2;
    int count;
    int32_t n;
    void *ptr;
    uint64_t idx;
    JSObject *p;
    JSArrayBuffer *abuf;
    JSAtomicsWaiter *waiter;

    p = js_atomics_get_buf(ctx, argv[0], argv[1], &abuf, &idx, 1, false);
    if (!p)
        return JS_EXCEPTION;
    size_log2 = typed_array_size_log2(p->class_id);

    if (JS_IsUndefined(argv[2])) {
        count = INT32_MAX;
    } else {
        if (JS_ToInt32Clamp(ctx, &count, argv[2], 0, INT32_MAX, 0))
            return JS_EXCEPTION;
    }

    n = 0;
    if (abuf->shared && count > 0) {
        ptr = p->u.array.u.uint8_ptr + ((uintptr_t)idx << size_log2);

        js_mutex_lock(&js_atomics_mutex);
        init_list_head(&waiter_list);
        list_for_each_safe(el, el1, &js_atomics_waiter_list) {
            waiter = list_entry(el, JSAtomicsWaiter, link);
            if (waiter->ptr == ptr) {
                list_del(&waiter->link);
                waiter->linked = false;
                list_add_tail(&waiter->link, &waiter_list);
                n++;
                if (n >= count)
                    break;
            }
        }
        list_for_each_safe(el, el1, &waiter_list) {
            waiter = list_entry(el, JSAtomicsWaiter, link);
            if (waiter->rt) {
                JSRuntime *rt = waiter->rt;
                list_del(&waiter->link);
                list_add_tail(&waiter->link, &rt->async_notified);
                if (rt->async_wait_func)
                    rt->async_wait_func(rt, rt->async_wait_opaque);
            } else {
                js_cond_signal(&waiter->cond);
            }
        }
        js_mutex_unlock(&js_atomics_mutex);
    }
    return js_int32(n);
}

static const JSCFunctionListEntry js_atomics_funcs[] = {
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_add], 3, js_atomics_op, ATOMICS_OP_ADD ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_and], 3, js_atomics_op, ATOMICS_OP_AND ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_or], 3, js_atomics_op, ATOMICS_OP_OR ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_sub], 3, js_atomics_op, ATOMICS_OP_SUB ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_xor], 3, js_atomics_op, ATOMICS_OP_XOR ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_exchange], 3, js_atomics_op, ATOMICS_OP_EXCHANGE ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_compareExchange], 4, js_atomics_op, ATOMICS_OP_COMPARE_EXCHANGE ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_load], 2, js_atomics_op, ATOMICS_OP_LOAD ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_store], 3, js_atomics_store ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_isLockFree], 1, js_atomics_isLockFree ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_pause], 0, js_atomics_pause ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_wait], 4, js_atomics_wait, false ),
    JS_CFUNC_MAGIC_DEF("waitAsync", 4, js_atomics_wait, true ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_notify], 3, js_atomics_notify ),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "Atomics", JS_PROP_CONFIGURABLE ),
};

static const JSCFunctionListEntry js_atomics_obj[] = {
    JS_OBJECT_DEF(&builtin[JS_ATOM_Atomics], js_atomics_funcs, countof(js_atomics_funcs), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE ),
};

static void js__atomics_init(void) {
    js_mutex_init(&js_atomics_mutex);
}

void JS_StopAtomicsWait(JSRuntime *rt)
{
    js_once(&js_atomics_once, js__atomics_init);
    js_mutex_lock(&js_atomics_mutex);
    rt->atomics_stopped = true;
    if (rt->atomics_waiter)
        js_cond_signal(&rt->atomics_waiter->cond);
    js_mutex_unlock(&js_atomics_mutex);
}

/* TODO(saghul) make this public and not dependent on typed arrays? */
static int JS_AddIntrinsicAtomics(JSContext *ctx)
{
    js_once(&js_atomics_once, js__atomics_init);

    /* add Atomics as autoinit object */
    return JS_SetPropertyFunctionList(ctx, ctx->global_obj, js_atomics_obj, countof(js_atomics_obj));
}

#else

void JS_SetAsyncWaitFunc(JSRuntime *rt, JSAsyncWaitFunc *func, void *opaque)
{
}

int64_t JS_PollAsyncWaiters(JSRuntime *rt)
{
    return -1;
}

static void js_atomics_free_waiters(JSRuntime *rt)
{
}

#endif /* CONFIG_ATOMICS */

static int js_uint8array_funcs_init(JSContext *ctx);

int JS_AddIntrinsicTypedArrays(JSContext *ctx)
{
    JSValue typed_array_base_func, typed_array_base_proto, obj;
    int i, ret;

    obj = JS_NewCConstructor(ctx, JS_CLASS_ARRAY_BUFFER, "ArrayBuffer",
                             js_array_buffer_constructor, 1, JS_CFUNC_constructor, 0,
                             JS_UNDEFINED,
                             js_array_buffer_funcs, countof(js_array_buffer_funcs),
                             js_array_buffer_proto_funcs, countof(js_array_buffer_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);

    obj = JS_NewCConstructor(ctx, JS_CLASS_SHARED_ARRAY_BUFFER, "SharedArrayBuffer",
                             js_shared_array_buffer_constructor, 1, JS_CFUNC_constructor, 0,
                             JS_UNDEFINED,
                             js_shared_array_buffer_funcs, countof(js_shared_array_buffer_funcs),
                             js_shared_array_buffer_proto_funcs, countof(js_shared_array_buffer_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);

    typed_array_base_func =
        JS_NewCConstructor(ctx, -1, "TypedArray",
                           js_typed_array_base_constructor, 0, JS_CFUNC_constructor_or_func, 0,
                           JS_UNDEFINED,
                           js_typed_array_base_funcs, countof(js_typed_array_base_funcs),
                           js_typed_array_base_proto_funcs, countof(js_typed_array_base_proto_funcs),
                           JS_NEW_CTOR_NO_GLOBAL);
    if (JS_IsException(typed_array_base_func))
        return -1;

    /* TypedArray.prototype.toString must be the same object as Array.prototype.toString */
    obj = JS_GetProperty(ctx, ctx->class_proto[JS_CLASS_ARRAY], JS_ATOM_toString);
    if (JS_IsException(obj))
        goto fail;
    /* XXX: should use alias method in JSCFunctionListEntry */ //@@@
    typed_array_base_proto = JS_GetProperty(ctx, typed_array_base_func, JS_ATOM_prototype);
    if (JS_IsException(typed_array_base_proto))
        goto fail;
    ret = JS_DefinePropertyValue(ctx, typed_array_base_proto, JS_ATOM_toString, obj,
                                 JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, typed_array_base_proto);
    if (ret < 0)
        goto fail;

    /* Used to squelch a -Wcast-function-type warning. */
    JSCFunctionType ft = { .generic_magic = js_typed_array_constructor };
    for(i = JS_CLASS_UINT8C_ARRAY; i < JS_CLASS_UINT8C_ARRAY + JS_TYPED_ARRAY_COUNT; i++) {
        char buf[ATOM_GET_STR_BUF_SIZE];
        const char *name;
        const JSCFunctionListEntry *bpe;

        name = JS_AtomGetStr(ctx, buf, sizeof(buf),
                             JS_ATOM_Uint8ClampedArray + i - JS_CLASS_UINT8C_ARRAY);
        bpe = js_typed_array_funcs + typed_array_size_log2(i);
        obj = JS_NewCConstructor(ctx, i, name,
                                 ft.generic, 3, JS_CFUNC_constructor_magic, i,
                                 typed_array_base_func,
                                 bpe, 1,
                                 bpe, 1,
                                 0);
        if (JS_IsException(obj)) {
        fail:
            JS_FreeValue(ctx, typed_array_base_func);
            return -1;
        }
        JS_FreeValue(ctx, obj);
    }
    JS_FreeValue(ctx, typed_array_base_func);

    /* Uint8Array base64/hex methods */
    if (js_uint8array_funcs_init(ctx))
        return -1;

    /* DataView */
    obj = JS_NewCConstructor(ctx, JS_CLASS_DATAVIEW, "DataView",
                             js_dataview_constructor, 1, JS_CFUNC_constructor, 0,
                             JS_UNDEFINED,
                             NULL, 0,
                             js_dataview_proto_funcs, countof(js_dataview_proto_funcs),
                             0);
    if (JS_IsException(obj))
        return -1;
    JS_FreeValue(ctx, obj);

    /* Atomics */
#ifdef CONFIG_ATOMICS
    if (JS_AddIntrinsicAtomics(ctx))
        return -1;
#endif
    return 0;
}

/* Performance */

static double ns_to_ms(int64_t ns)
{
    return (double)(ns / 1000000) + (double)(ns % 1000000) / 1e6;
}

static JSValue js_perf_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    uint64_t ns;

    // unsigned arithmetic because the embedder's clock may wrap around
    ns = (uint64_t)js_monotonic_ns(ctx->rt) - (uint64_t)ctx->monotonic_origin;
    return js_float64(ns_to_ms((int64_t)ns));
}

static const JSCFunctionListEntry js_perf_proto_funcs[] = {
    JS_CFUNC_DEF2("now", 0, js_perf_now, JS_PROP_ENUMERABLE),
};

int JS_AddPerformance(JSContext *ctx)
{
    // timeOrigin is wall clock time, now() is relative to it but monotonic
    ctx->monotonic_origin = js_monotonic_ns(ctx->rt);
    double time_origin = ns_to_ms(js_realtime_ns(ctx->rt));

    JSValue performance = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, performance, js_perf_proto_funcs, countof(js_perf_proto_funcs));
    JS_DefinePropertyValueStr(ctx, performance, "timeOrigin",
                           js_float64(time_origin),
                           JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(ctx, ctx->global_obj, "performance",
                           js_dup(performance),
                           JS_PROP_WRITABLE | JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, performance);
    return 0;
}

/* Equality comparisons and sameness */
int JS_IsEqual(JSContext *ctx, JSValueConst op1, JSValueConst op2)
{
    JSValue sp[2] = { js_dup(op1), js_dup(op2) };
    if (js_eq_slow(ctx, endof(sp), 0))
        return -1;
    return JS_VALUE_GET_BOOL(sp[0]);
}

bool JS_IsStrictEqual(JSContext *ctx, JSValueConst op1, JSValueConst op2)
{
    return js_strict_eq2(ctx, op1, op2, JS_EQ_STRICT);
}

bool JS_IsSameValue(JSContext *ctx, JSValueConst op1, JSValueConst op2)
{
    return js_same_value(ctx, op1, op2);
}

bool JS_IsSameValueZero(JSContext *ctx, JSValueConst op1, JSValueConst op2)
{
    return js_same_value_zero(ctx, op1, op2);
}

/* WeakRef */

typedef struct JSWeakRefData {
    JSValueConst target;
    JSValue obj;
} JSWeakRefData;

static JSWeakRefData js_weakref_sentinel;

