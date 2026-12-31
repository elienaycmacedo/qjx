/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static JSValue js_function_proto(JSContext *ctx, JSValueConst this_val,
                                 int argc, JSValueConst *argv)
{
    return JS_UNDEFINED;
}

// CreateDynamicFunction from the spec
/* XXX: add a specific eval mode so that Function("}), ({") is rejected */
/* offset of a character once the string is converted to UTF-8 */
static size_t js_utf8_offset(JSString *p, uint32_t pos)
{
    size_t len = 0;
    uint32_t i, c;

    for (i = 0; i < pos; i++) {
        c = string_get(p, i);
        if (c < 0x80) {
            len++;
        } else if (c < 0x800) {
            len += 2;
        } else if (is_hi_surrogate(c) && i + 1 < p->len &&
                   is_lo_surrogate(string_get(p, i + 1))) {
            len += 4;
            i++;
        } else {
            len += 3;
        }
    }
    return len;
}

static JSValue js_function_constructor(JSContext *ctx, JSValueConst new_target,
                                       int argc, JSValueConst *argv, int magic)
{
    JSFunctionKindEnum func_kind = magic;
    int i, n, ret, count;
    JSValue s, code, proto, obj = JS_UNDEFINED;
    JSValue *strs;
    JSValueConst body_arg;
    StringBuffer b_s, *b = &b_s;
    JSCompileInfo info;
    JSString *p;
    uint32_t params_end;

    // the last element is the body, the others are the parameters
    n = max_int(argc, 1);
    strs = js_malloc(ctx, n * sizeof(*strs));
    if (!strs)
        return JS_EXCEPTION;
    for(count = 0; count < argc; count++) {
        code = js_get_code_for_eval(ctx, argv[count]);
        if (JS_IsUndefined(code))
            code = JS_ToString(ctx, argv[count]);
        if (JS_IsException(code))
            goto fail2;
        strs[count] = code;
    }
    if (argc == 0)
        strs[count++] = JS_AtomToString(ctx, JS_ATOM_empty_string);
    n = count - 1; // number of parameters
    body_arg = argc > 0 ? argv[n] : vc(strs)[n];

    string_buffer_init(ctx, b, 0);
    string_buffer_putc8(b, '(');

    if (func_kind == JS_FUNC_ASYNC || func_kind == JS_FUNC_ASYNC_GENERATOR) {
        string_buffer_puts8(b, "async ");
    }
    string_buffer_puts8(b, "function");

    if (func_kind == JS_FUNC_GENERATOR || func_kind == JS_FUNC_ASYNC_GENERATOR) {
        string_buffer_putc8(b, '*');
    }
    string_buffer_puts8(b, " anonymous(");

    for(i = 0; i < n; i++) {
        if (i != 0) {
            string_buffer_putc8(b, ',');
        }
        if (string_buffer_concat_value(b, strs[i]))
            goto fail;
    }
    params_end = b->len + 1;
    string_buffer_puts8(b, "\n) {\n");
    if (string_buffer_concat_value(b, strs[n]))
        goto fail;
    string_buffer_puts8(b, "\n})");
    s = string_buffer_end(b);
    if (JS_IsException(s))
        goto fail2;

    if (ctx->rt->dynamic_code_hooks.ensure_can_compile) {
        // the hook sees the source text without the parentheses
        p = JS_VALUE_GET_STRING(s);
        code = js_sub_string(ctx, p, 1, p->len - 1);
        if (JS_IsException(code)) {
            JS_FreeValue(ctx, s);
            goto fail2;
        }
        info = (JSCompileInfo){
            .type = JS_COMPILE_FUNCTION,
            .code_string = code,
            .body_string = strs[n],
            .body_arg = body_arg,
            .param_count = n,
            .param_strings = vc(strs),
            .param_args = argv,
        };
        ret = js_ensure_can_compile(ctx, &info);
        JS_FreeValue(ctx, code);
        if (ret) {
            JS_FreeValue(ctx, s);
            goto fail2;
        }
    }

    ctx->rt->dyn_params_end = js_utf8_offset(JS_VALUE_GET_STRING(s), params_end);
    obj = js_eval_string(ctx, ctx->global_obj, s, JS_EVAL_TYPE_INDIRECT, -1);
    ctx->rt->dyn_params_end = 0;
    JS_FreeValue(ctx, s);
    for(i = 0; i < count; i++)
        JS_FreeValue(ctx, strs[i]);
    js_free(ctx, strs);
    if (JS_IsException(obj))
        goto fail1;
    if (!JS_IsUndefined(new_target)) {
        /* set the prototype */
        proto = JS_GetProperty(ctx, new_target, JS_ATOM_prototype);
        if (JS_IsException(proto))
            goto fail1;
        if (!JS_IsObject(proto)) {
            JSContext *realm;
            JS_FreeValue(ctx, proto);
            realm = JS_GetFunctionRealm(ctx, new_target);
            if (!realm)
                goto fail1;
            proto = js_dup(realm->class_proto[func_kind_to_class_id[func_kind]]);
        }
        ret = JS_SetPrototypeInternal(ctx, obj, proto, true);
        JS_FreeValue(ctx, proto);
        if (ret < 0)
            goto fail1;
    }
    return obj;

 fail:
    string_buffer_free(b);
 fail2:
    for(i = 0; i < count; i++)
        JS_FreeValue(ctx, strs[i]);
    js_free(ctx, strs);
    return JS_EXCEPTION;
 fail1:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static __exception int js_get_length32(JSContext *ctx, uint32_t *pres,
                                       JSValueConst obj)
{
    JSValue len_val;
    len_val = JS_GetProperty(ctx, obj, JS_ATOM_length);
    if (JS_IsException(len_val)) {
        *pres = 0;
        return -1;
    }
    return JS_ToUint32Free(ctx, pres, len_val);
}

static __exception int js_get_length64(JSContext *ctx, int64_t *pres,
                                       JSValueConst obj)
{
    JSValue len_val;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        /* length is the first property of arrays, and of arguments objects
           while they keep their initial shape */
        JSObject *p = JS_VALUE_GET_OBJ(obj);
        if (p->class_id == JS_CLASS_ARRAY ||
            ((p->class_id == JS_CLASS_ARGUMENTS ||
              p->class_id == JS_CLASS_MAPPED_ARGUMENTS) &&
             (p->shape == ctx->arguments_shape ||
              p->shape == ctx->mapped_arguments_shape))) {
            len_val = p->prop[0].u.value;
            if (likely(JS_VALUE_GET_TAG(len_val) == JS_TAG_INT)) {
                int32_t v = JS_VALUE_GET_INT(len_val);
                *pres = v < 0 ? 0 : v;
                return 0;
            }
        }
    }
    len_val = JS_GetProperty(ctx, obj, JS_ATOM_length);
    if (JS_IsException(len_val)) {
        *pres = 0;
        return -1;
    }
    return JS_ToLengthFree(ctx, pres, len_val);
}

static __exception int js_set_length64(JSContext *ctx, JSValueConst obj,
                                       int64_t len)
{
    return JS_SetProperty(ctx, obj, JS_ATOM_length, js_int64(len));
}

static void free_arg_list(JSContext *ctx, JSValue *tab, uint32_t len)
{
    uint32_t i;
    for(i = 0; i < len; i++) {
        JS_FreeValue(ctx, tab[i]);
    }
    js_free(ctx, tab);
}

/* the arguments of a call made with an array-like object, in buf when they
   fit in buf_len values; free them with free_arg_list_buf */
static JSValue *build_arg_list_buf(JSContext *ctx, uint32_t *plen,
                                   JSValueConst array_arg,
                                   JSValue *buf, uint32_t buf_len)
{
    int64_t len, i;
    JSValue *tab, ret;
    JSObject *p;

    if (JS_VALUE_GET_TAG(array_arg) != JS_TAG_OBJECT) {
        JS_ThrowTypeError(ctx, "not an object");
        return NULL;
    }
    if (js_get_length64(ctx, &len, array_arg))
        return NULL;
    if (len > JS_MAX_LOCAL_VARS) {
        // XXX: check for stack overflow?
        JS_ThrowRangeError(ctx, "too many arguments in function call (only %d allowed)",
                           JS_MAX_LOCAL_VARS);
        return NULL;
    }
    if (buf && len <= buf_len) {
        tab = buf;
    } else {
        /* avoid allocating 0 bytes */
        tab = js_malloc(ctx, sizeof(tab[0]) * max_uint32(1, len));
        if (!tab)
            return NULL;
    }
    p = JS_VALUE_GET_OBJ(array_arg);
    if ((p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_ARGUMENTS) &&
        p->fast_array &&
        len == p->u.array.count) {
        for(i = 0; i < len; i++) {
            tab[i] = js_dup(p->u.array.u.values[i]);
        }
    } else if (p->class_id == JS_CLASS_MAPPED_ARGUMENTS && p->fast_array &&
               len == p->u.array.count) {
        for(i = 0; i < len; i++) {
            tab[i] = js_dup(*p->u.array.u.var_refs[i]->pvalue);
        }
    } else {
        for(i = 0; i < len; i++) {
            ret = JS_GetPropertyUint32(ctx, array_arg, i);
            if (JS_IsException(ret)) {
                while (i > 0)
                    JS_FreeValue(ctx, tab[--i]);
                if (tab != buf)
                    js_free(ctx, tab);
                return NULL;
            }
            tab[i] = ret;
        }
    }
    *plen = len;
    return tab;
}

static void free_arg_list_buf(JSContext *ctx, JSValue *tab, uint32_t len,
                              JSValue *buf)
{
    uint32_t i;
    for(i = 0; i < len; i++) {
        JS_FreeValue(ctx, tab[i]);
    }
    if (tab != buf)
        js_free(ctx, tab);
}

/* XXX: should use ValueArray */
static JSValue *build_arg_list(JSContext *ctx, uint32_t *plen,
                               JSValueConst array_arg)
{
    return build_arg_list_buf(ctx, plen, array_arg, NULL, 0);
}

/* magic value: 0 = normal apply, 1 = apply for constructor, 2 =
   Reflect.apply */
static JSValue js_function_apply(JSContext *ctx, JSValueConst this_val,
                                 int argc, JSValueConst *argv, int magic)
{
    JSValueConst this_arg, array_arg;
    uint32_t len;
    JSValue *tab, ret, buf[16];

    if (check_function(ctx, this_val))
        return JS_EXCEPTION;
    this_arg = argv[0];
    array_arg = argv[1];
    if ((JS_VALUE_GET_TAG(array_arg) == JS_TAG_UNDEFINED ||
         JS_VALUE_GET_TAG(array_arg) == JS_TAG_NULL) && magic != 2) {
        return JS_Call(ctx, this_val, this_arg, 0, NULL);
    }
    if (magic == 0 && !JS_IsObject(array_arg))
        return js_throw_type(ctx, "second argument to Function.prototype.% must be an Array-like object");
    tab = build_arg_list_buf(ctx, &len, array_arg, buf, countof(buf));
    if (!tab)
        return JS_EXCEPTION;
    if (magic & 1) {
        ret = JS_CallConstructor2(ctx, this_val, this_arg, len, vc(tab));
    } else {
        ret = JS_Call(ctx, this_val, this_arg, len, vc(tab));
    }
    free_arg_list_buf(ctx, tab, len, buf);
    return ret;
}

static JSValue js_function_call(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    if (argc <= 0) {
        return JS_Call(ctx, this_val, JS_UNDEFINED, 0, NULL);
    } else {
        return JS_Call(ctx, this_val, argv[0], argc - 1, argv + 1);
    }
}

static JSValue js_function_bind(JSContext *ctx, JSValueConst this_val,
                                int argc, JSValueConst *argv)
{
    JSBoundFunction *bf;
    JSValue func_obj, name1, len_val;
    JSObject *p;
    int arg_count, i, ret;

    if (check_callback(ctx, this_val, "|this| is not a function inside Function.prototype.bind"))
        return JS_EXCEPTION;

    JSValue prototype = JS_GetPrototype(ctx, this_val);

    if (JS_IsException(prototype))
        return JS_EXCEPTION;
    
    func_obj = JS_NewObjectProtoClass(ctx, prototype,
                                 JS_CLASS_BOUND_FUNCTION);
    
    JS_FreeValue(ctx, prototype);

    if (JS_IsException(func_obj))
        return JS_EXCEPTION;
    p = JS_VALUE_GET_OBJ(func_obj);
    p->is_constructor = JS_IsConstructor(ctx, this_val);
    arg_count = max_int(0, argc - 1);
    bf = js_malloc(ctx, sizeof(*bf) + arg_count * sizeof(JSValue));
    if (!bf)
        goto exception;
    bf->func_obj = js_dup(this_val);
    bf->this_val = js_dup(argv[0]);
    bf->argc = arg_count;
    for(i = 0; i < arg_count; i++) {
        bf->argv[i] = js_dup(argv[i + 1]);
    }
    p->u.bound_function = bf;

    /* XXX: the spec could be simpler by only using GetOwnProperty */
    ret = JS_GetOwnProperty(ctx, NULL, this_val, JS_ATOM_length);
    if (ret < 0)
        goto exception;
    if (!ret) {
        len_val = js_int32(0);
    } else {
        len_val = JS_GetProperty(ctx, this_val, JS_ATOM_length);
        if (JS_IsException(len_val))
            goto exception;
        if (JS_VALUE_GET_TAG(len_val) == JS_TAG_INT) {
            /* most common case */
            int len1 = JS_VALUE_GET_INT(len_val);
            if (len1 <= arg_count)
                len1 = 0;
            else
                len1 -= arg_count;
            len_val = js_int32(len1);
        } else if (JS_VALUE_GET_NORM_TAG(len_val) == JS_TAG_FLOAT64) {
            double d = JS_VALUE_GET_FLOAT64(len_val);
            if (isnan(d)) {
                d = 0.0;
            } else {
                d = trunc(d);
                if (d <= (double)arg_count)
                    d = 0.0;
                else
                    d -= (double)arg_count; /* also converts -0 to +0 */
            }
            len_val = js_number(d);
        } else {
            JS_FreeValue(ctx, len_val);
            len_val = js_int32(0);
        }
    }
    JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_length,
                           len_val, JS_PROP_CONFIGURABLE);

    name1 = JS_GetProperty(ctx, this_val, JS_ATOM_name);
    if (JS_IsException(name1))
        goto exception;
    if (!JS_IsString(name1)) {
        JS_FreeValue(ctx, name1);
        name1 = js_empty_string(ctx->rt);
    }
    name1 = JS_ConcatString3(ctx, "bound ", name1, "");
    if (JS_IsException(name1))
        goto exception;
    JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_name, name1,
                           JS_PROP_CONFIGURABLE);
    return func_obj;
 exception:
    JS_FreeValue(ctx, func_obj);
    return JS_EXCEPTION;
}

static JSValue js_function_toString(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv)
{
    JSObject *p;
    JSFunctionKindEnum func_kind = JS_FUNC_NORMAL;

    if (check_callback(ctx, this_val, "Type error"))
        return JS_EXCEPTION;

    p = JS_VALUE_GET_OBJ(this_val);
    if (js_class_has_bytecode(p->class_id)) {
        JSFunctionBytecode *b = p->u.func.function_bytecode;
        /* `b->source` must be pure ASCII or UTF-8 encoded */
        if (b->source)
            return JS_NewStringLen(ctx, b->source, b->source_len);
    }
    {
        JSValue name;
        const char *pref, *suff;

        switch(func_kind) {
        default:
        case JS_FUNC_NORMAL:
            pref = "function ";
            break;
        case JS_FUNC_GENERATOR:
            pref = "function *";
            break;
        case JS_FUNC_ASYNC:
            pref = "async function ";
            break;
        case JS_FUNC_ASYNC_GENERATOR:
            pref = "async function *";
            break;
        }
        suff = "() {\n    [native code]\n}";
        // A bound function has no name: "bound f" would not be a valid one.
        // A proxy is callable even after it is revoked, so don't read
        // "name" through it: that throws for a revoked proxy and calls
        // the get trap otherwise.
        name = JS_UNDEFINED;
        if (p->class_id != JS_CLASS_PROXY && p->class_id != JS_CLASS_BOUND_FUNCTION)
            name = JS_GetProperty(ctx, this_val, JS_ATOM_name);
        if (tag_is_string(JS_VALUE_GET_TAG(name))) {
            // 'get $&' and the other accessors of RegExp: the text has to be
            // a valid function, and that is not a property name
            size_t len;
            bool valid;
            const char *str = JS_ToCStringLen(ctx, &len, name);
            if (!str) {
                JS_FreeValue(ctx, name);
                return JS_EXCEPTION;
            }
            valid = len == 0 || !strchr("&+*`'", str[len - 1]);
            JS_FreeCString(ctx, str);
            if (!valid) {
                JS_FreeValue(ctx, name);
                name = JS_UNDEFINED;
            }
        }
        if (JS_IsUndefined(name))
            name = js_empty_string(ctx->rt);
        return JS_ConcatString3(ctx, pref, name, suff);
    }
}

static JSValue js_function_hasInstance(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv)
{
    int ret;
    ret = JS_OrdinaryIsInstanceOf(ctx, argv[0], this_val);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return js_bool(ret);
}

static const JSCFunctionListEntry js_function_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_call], 1, js_function_call ),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_apply], 2, js_function_apply, 0 ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_bind], 1, js_function_bind ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_toString], 0, js_function_toString ),
    JS_CFUNC_DEF(&builtin[JS_ATOM_Symbol_hasInstance], 1, js_function_hasInstance ),
    JS_CGETSET_DEF(&builtin[JS_ATOM_fileName], js_function_proto_fileName, NULL ),
    JS_CGETSET_MAGIC_DEF(&builtin[JS_ATOM_lineNumber], js_function_proto_int32, NULL,
                         offsetof(JSFunctionBytecode, line_num)),
    JS_CGETSET_MAGIC_DEF(&builtin[JS_ATOM_columnNumber], js_function_proto_int32, NULL,
                         offsetof(JSFunctionBytecode, col_num)),
};

/* Error class */

static JSValue iterator_to_array(JSContext *ctx, JSValueConst items)
{
    JSValue iter, next_method = JS_UNDEFINED;
    JSValue v, r = JS_UNDEFINED;
    int64_t k;
    int done;

    iter = JS_GetIterator(ctx, items, false);
    if (JS_IsException(iter))
        goto exception;
    next_method = js_get_next_method(ctx, iter);
    if (JS_IsException(next_method))
        goto exception;
    r = JS_NewArray(ctx);
    if (JS_IsException(r))
        goto exception;
    for (k = 0;; k++) {
        v = JS_IteratorNext(ctx, iter, next_method, 0, NULL, &done);
        if (JS_IsException(v))
            goto exception_close;
        if (done)
            break;
        if (JS_DefinePropertyValueInt64(ctx, r, k, v,
                                        JS_PROP_C_W_E | JS_PROP_THROW) < 0)
            goto exception_close;
    }
 done:
    JS_FreeValue(ctx, next_method);
    JS_FreeValue(ctx, iter);
    return r;
 exception_close:
    JS_IteratorClose(ctx, iter, true);
 exception:
    JS_FreeValue(ctx, r);
    r = JS_EXCEPTION;
    goto done;
}

