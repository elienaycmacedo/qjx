/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static void js_new_callsite_data2(JSContext *ctx, JSCallSiteData *csd, const char *filename, int line_num, int col_num)
{
    csd->func = JS_NULL;
    csd->func_name = JS_NULL;
    csd->native = false;
    csd->constructor = false;
    csd->line_num = line_num;
    csd->col_num = col_num;
    /* filename is UTF-8 encoded if needed (original argument to __JS_EvalInternal()) */
    csd->filename = JS_NewString(ctx, filename);
    if (JS_IsException(csd->filename)) {
        csd->filename = JS_NULL;
        JS_FreeValue(ctx, JS_GetException(ctx)); // Clear exception.
    }
}

static JSValue js_callsite_getfield(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    JSCallSiteData *csd = JS_GetOpaque2(ctx, this_val, JS_CLASS_CALL_SITE);
    if (!csd)
        return JS_EXCEPTION;
    JSValue *field = (void *)((char *)csd + magic);
    return js_dup(*field);
}

static JSValue js_callsite_isnative(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSCallSiteData *csd = JS_GetOpaque2(ctx, this_val, JS_CLASS_CALL_SITE);
    if (!csd)
        return JS_EXCEPTION;
    return js_bool(csd->native);
}

static JSValue js_callsite_isconstructor(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSCallSiteData *csd = JS_GetOpaque2(ctx, this_val, JS_CLASS_CALL_SITE);
    if (!csd)
        return JS_EXCEPTION;
    return js_bool(csd->constructor);
}

static JSValue js_callsite_getnumber(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    JSCallSiteData *csd = JS_GetOpaque2(ctx, this_val, JS_CLASS_CALL_SITE);
    if (!csd)
        return JS_EXCEPTION;
    int *field = (void *)((char *)csd + magic);
    /* V8 returns null when the frame has no source position (native frames) */
    if (*field < 0)
        return JS_NULL;
    return js_int32(*field);
}

enum { CS_TOSTRING, CS_TOJSON, CS_NAME, CS_FILE, CS_TOPLEVEL, CS_FALSE, CS_NULL, CS_UNDEFINED };

static const struct { const char *name; int magic; } js_callsite_methods[] = {
    { "toString", CS_TOSTRING }, { "toJSON", CS_TOJSON }, { "getMethodName", CS_NAME },
    { "getScriptNameOrSourceURL", CS_FILE }, { "isToplevel", CS_TOPLEVEL }, { "isEval", CS_FALSE },
    { "isAsync", CS_FALSE }, { "isPromiseAll", CS_FALSE }, { "getPromiseIndex", CS_NULL },
    { "getThis", CS_UNDEFINED }, { "getTypeName", CS_UNDEFINED }, { "getEvalOrigin", CS_UNDEFINED },
};

static JSValue js_callsite_misc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic)
{
    JSCallSiteData *csd = JS_GetOpaque2(ctx, this_val, JS_CLASS_CALL_SITE);
    const char *name, *file;
    JSValue ret;

    if (!csd)
        return JS_EXCEPTION;
    switch (magic) {
    case CS_NAME:
        return JS_IsNull(csd->func_name) ? js_empty_string(ctx->rt) : js_dup(csd->func_name);
    case CS_FILE:
        return js_dup(csd->filename);
    case CS_TOPLEVEL:
        return js_bool(!csd->native && JS_IsNull(csd->func_name) && JS_IsUndefined(csd->func));
    case CS_FALSE:
        return JS_FALSE;
    case CS_NULL:
        return JS_NULL;
    case CS_UNDEFINED:
        return JS_UNDEFINED;
    case CS_TOJSON:
        ret = JS_NewObject(ctx);
        if (JS_IsException(ret))
            return ret;
        JS_DefinePropertyValueStr(ctx, ret, "sourceURL", js_dup(csd->filename), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, ret, "lineNumber", js_int32(csd->line_num), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, ret, "columnNumber", js_int32(csd->col_num), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, ret, "functionName",
                                  JS_IsNull(csd->func_name) ? js_empty_string(ctx->rt) : js_dup(csd->func_name),
                                  JS_PROP_C_W_E);
        return ret;
    }
    name = JS_IsNull(csd->func_name) ? NULL : JS_ToCString(ctx, csd->func_name);
    file = JS_IsNull(csd->filename) ? NULL : JS_ToCString(ctx, csd->filename);
    DynBuf dbuf;
    js_dbuf_init(ctx, &dbuf);
    if (csd->constructor)
        dbuf_putstr(&dbuf, "new ");
    dbuf_putstr(&dbuf, name && *name ? name : "<anonymous>");
    dbuf_putstr(&dbuf, " (");
    dbuf_putstr(&dbuf, csd->native || !file ? "native" : file);
    if (!csd->native && csd->line_num >= 0)
        dbuf_printf(&dbuf, ":%d:%d", csd->line_num, csd->col_num);
    dbuf_putc(&dbuf, ')');
    JS_FreeCString(ctx, name);
    JS_FreeCString(ctx, file);
    if (dbuf_error(&dbuf))
        ret = JS_ThrowOutOfMemory(ctx);
    else
        ret = JS_NewStringLen(ctx, (char *)dbuf.buf, dbuf.size);
    dbuf_free(&dbuf);
    return ret;
}

static const JSCFunctionListEntry js_callsite_proto_funcs[] = {
    JS_CFUNC_DEF(&builtin[JS_ATOM_isNative], 0, js_callsite_isnative),
    JS_CFUNC_DEF(&builtin[JS_ATOM_isConstructor], 0, js_callsite_isconstructor),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_getFileName], 0, js_callsite_getfield, offsetof(JSCallSiteData, filename)),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_getFunction], 0, js_callsite_getfield, offsetof(JSCallSiteData, func)),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_getFunctionName], 0, js_callsite_getfield, offsetof(JSCallSiteData, func_name)),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_getColumnNumber], 0, js_callsite_getnumber, offsetof(JSCallSiteData, col_num)),
    JS_CFUNC_MAGIC_DEF(&builtin[JS_ATOM_getLineNumber], 0, js_callsite_getnumber, offsetof(JSCallSiteData, line_num)),
    JS_PROP_STRING_DEF(&builtin[JS_ATOM_Symbol_toStringTag], "CallSite", JS_PROP_CONFIGURABLE ),
};

static const JSClassShortDef js_callsite_class_def[] = {
    { JS_ATOM_CallSite, js_callsite_finalizer, js_callsite_mark }, /* JS_CLASS_CALL_SITE */
};

static int _JS_AddIntrinsicCallSite(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;

    if (!JS_IsRegisteredClass(rt, JS_CLASS_CALL_SITE)) {
        if (init_class_range(rt, js_callsite_class_def, JS_CLASS_CALL_SITE,
                             countof(js_callsite_class_def)))
            return -1;
    }
    ctx->class_proto[JS_CLASS_CALL_SITE] = JS_NewObject(ctx);
    for (size_t i = 0; i < countof(js_callsite_methods); i++) {
        JS_DefinePropertyValueStr(ctx, ctx->class_proto[JS_CLASS_CALL_SITE], js_callsite_methods[i].name,
                                  JS_NewCFunctionMagic(ctx, js_callsite_misc, js_callsite_methods[i].name, 0,
                                                       JS_CFUNC_generic_magic, js_callsite_methods[i].magic),
                                  js_callsite_methods[i].magic == CS_TOJSON ? JS_PROP_C_W_E : JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return JS_SetPropertyFunctionList(ctx, ctx->class_proto[JS_CLASS_CALL_SITE],
                                      js_callsite_proto_funcs,
                                      countof(js_callsite_proto_funcs));
}

/* DOMException */
typedef struct JSDOMExceptionData {
    JSValue name;
    JSValue message;
    int code;
} JSDOMExceptionData;

typedef struct JSDOMExceptionNameDef {
    const char * const name;
    const char * const code_name;
} JSDOMExceptionNameDef;

static const JSDOMExceptionNameDef js_dom_exception_names_table[] = {
    { "IndexSizeError", "INDEX_SIZE_ERR" },
    { NULL, "DOMSTRING_SIZE_ERR" },
    { "HierarchyRequestError", "HIERARCHY_REQUEST_ERR" },
    { "WrongDocumentError", "WRONG_DOCUMENT_ERR" },
    { "InvalidCharacterError", "INVALID_CHARACTER_ERR" },
    { NULL, "NO_DATA_ALLOWED_ERR" },
    { "NoModificationAllowedError", "NO_MODIFICATION_ALLOWED_ERR" },
    { "NotFoundError", "NOT_FOUND_ERR" },
    { "NotSupportedError", "NOT_SUPPORTED_ERR" },
    { "InUseAttributeError", "INUSE_ATTRIBUTE_ERR" },
    { "InvalidStateError", "INVALID_STATE_ERR" },
    { "SyntaxError", "SYNTAX_ERR" },
    { "InvalidModificationError", "INVALID_MODIFICATION_ERR" },
    { "NamespaceError", "NAMESPACE_ERR" },
    { "InvalidAccessError", "INVALID_ACCESS_ERR" },
    { NULL, "VALIDATION_ERR" },
    { "TypeMismatchError", "TYPE_MISMATCH_ERR" },
    { "SecurityError", "SECURITY_ERR" },
    { "NetworkError", "NETWORK_ERR" },
    { "AbortError", "ABORT_ERR" },
    { "URLMismatchError", "URL_MISMATCH_ERR" },
    { "QuotaExceededError", "QUOTA_EXCEEDED_ERR" },
    { "TimeoutError", "TIMEOUT_ERR" },
    { "InvalidNodeTypeError", "INVALID_NODE_TYPE_ERR" },
    { "DataCloneError", "DATA_CLONE_ERR" }
};

