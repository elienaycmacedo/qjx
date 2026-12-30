/*
 * quickts: CommonJS modules.
 *
 * JS_EVAL_FLAG_COMMONJS compiles a file the way Bun does: what decides
 * between the two formats is the source. `import` and `export` statements and
 * top-level `await` make it an ES module. `module`, `exports` or a top-level
 * `this` make it CommonJS, and so do `require`, `__filename` and `__dirname`
 * unless the file is a .mjs. A source with none of these is an ES module
 * unless the file is a .cjs. CommonJS is compiled as the body of
 *
 *     function (exports, require, module, __filename, __dirname) { ... }
 *
 * The CommonJS reading is tried first, and given up at the first statement
 * that needs the other one, most often in the first line. A TypeScript file
 * whose imports all turn out to be types goes back to CommonJS.
 *
 * What the host still has to pass is described by properties of the function:
 *
 *     used      true when it refers to `this` or to one of the arguments
 *     meta      true when `import.meta` is used: it is the sixth argument
 *     imports   [specifier, name, ...]: the functions of the JSX runtime, in
 *               the order of the arguments that follow
 *
 * In an ES module `require`, `__filename` and `__dirname` are read from
 * import.meta (`require`, `path` and `dir`) when nothing else defines them.
 *
 * Included from core/compiler/literals.c, a part of tuxpo.c.
 */

enum {
    TS_CJS_NONE,
    TS_CJS_BODY,        /* CommonJS; an ESM statement is an error */
    TS_CJS_TYPES,       /* idem, but the import statements are all types */
    TS_CJS_ESM,         /* an ES module, even if nothing in it says so */
};

/* what a CommonJS module refers to */
#define TS_CJS_USES_MODULE  (1 << 0)    /* module, exports or this */
#define TS_CJS_USES_REQUIRE (1 << 1)    /* require, __filename or __dirname */
#define TS_CJS_USES_META    (1 << 2)    /* import.meta */

#define TS_CJS_META "<import.meta>"

static bool ts_cjs_root(JSParseState *s)
{
    return s->cjs != TS_CJS_NONE && !s->cur_func->parent;
}

/* The source is an ES module after all: stop here, and compile it as one. */
static __exception int ts_cjs_not_commonjs(JSParseState *s)
{
    s->esm = true;
    return js_parse_error(s, "import and export need an ES module");
}

/* `import a, {b} from "x" with {...}`, known to name only types */
static __exception int ts_cjs_skip_import(JSParseState *s)
{
    while (s->token.val != TOK_STRING) {
        if (s->token.val == TOK_EOF || s->token.val == ';')
            return js_parse_error(s, "string expected");
        if (next_token(s))
            return -1;
    }
    if (next_token(s))
        return -1;
    if (s->token.val == TOK_WITH) {
        do {
            if (next_token(s))
                return -1;
            if (s->token.val == TOK_EOF)
                return js_parse_error(s, "expecting '}'");
        } while (s->token.val != '}');
        if (next_token(s))
            return -1;
    }
    return js_parse_expect_semi(s);
}

/* `export = value;`: module.exports in CommonJS. In an ES module, which a
   file with import statements is, it is the default export, and what
   require() gives for the module (JS_RequireModule), as tsc's CommonJS would. */
static __exception int ts_parse_export_equals(JSParseState *s)
{
    JSAtom module, exports = JS_ATOM_NULL;
    JSParsePos pos;
    int ret = -1;

    /* `export = Foo`, Foo a type only: tsc emits nothing */
    js_parse_get_pos(s, &pos);
    if (next_token(s) || next_token(s))
        return -1;
    if (s->token.val == TOK_IDENT && ts_is_type_name(s, s->token.u.ident.atom)) {
        if (next_token(s))
            return -1;
        if (s->token.val == ';' || s->token.val == '}' || s->token.val == TOK_EOF || s->got_lf)
            return js_parse_expect_semi(s);
    }
    if (js_parse_seek_token(s, &pos))
        return -1;
    /* `export = Foo` before `interface Foo`: see ts_export_equals_end() */
    {
        bool lone = false;
        JSAtom name = JS_ATOM_NULL;
        if (next_token(s) || next_token(s))
            return -1;
        if (s->token.val == TOK_IDENT) {
            name = JS_DupAtom(s->ctx, s->token.u.ident.atom);
            if (next_token(s)) {
                JS_FreeAtom(s->ctx, name);
                return -1;
            }
            lone = s->token.val == ';' || s->token.val == '}' || s->token.val == TOK_EOF || s->got_lf;
        }
        if (js_parse_seek_token(s, &pos)) {
            JS_FreeAtom(s->ctx, name);
            return -1;
        }
        JS_FreeAtom(s->ctx, s->ts_eq_name);
        s->ts_eq_name = lone ? name : JS_ATOM_NULL;
        if (!lone)
            JS_FreeAtom(s->ctx, name);
        s->ts_eq_start = s->cur_func->byte_code.size;
        s->ts_eq_export = s->cur_func->module && !s->cjs ? s->cur_func->module->export_entries_count : -1;
    }

    if (s->cur_func->module && !s->cjs) {
        JSModuleDef *m = s->cur_func->module;
        if (next_token(s) || next_token(s) || js_parse_assign_expr(s))
            return -1;
        set_object_name(s, JS_ATOM_default);
        if (define_var(s, s->cur_func, JS_ATOM__default_, JS_VAR_DEF_LET) < 0)
            return -1;
        emit_op(s, OP_scope_put_var_init);
        emit_atom(s, JS_ATOM__default_);
        emit_u16(s, 0);
        if (!add_export_entry(s, m, JS_ATOM__default_, JS_ATOM_default, JS_EXPORT_TYPE_LOCAL))
            return -1;
        m->ts_export_equals = true;
        s->ts_eq_end = s->cur_func->byte_code.size;
        return js_parse_expect_semi(s);
    }

    module = JS_NewAtom(s->ctx, "module");
    if (module == JS_ATOM_NULL)
        return -1;
    exports = JS_NewAtom(s->ctx, "exports");
    if (exports == JS_ATOM_NULL)
        goto done;
    ts_emit_get_var(s, module);
    if (next_token(s) || next_token(s) || js_parse_assign_expr(s))
        goto done;
    emit_op(s, OP_put_field);
    emit_atom(s, exports);
    s->ts_eq_end = s->cur_func->byte_code.size;
    ret = js_parse_expect_semi(s);
 done:
    JS_FreeAtom(s->ctx, module);
    JS_FreeAtom(s->ctx, exports);
    return ret;
}

/* The end of the file: `export = Foo`, Foo a type declared after it, emits
   nothing, as in tsc */
static void ts_export_equals_end(JSParseState *s, JSFunctionDef *fd)
{
    JSAtom name = s->ts_eq_name;
    JSModuleDef *m = fd->module;

    if (name == JS_ATOM_NULL)
        return;
    s->ts_eq_name = JS_ATOM_NULL;
    if (ts_is_type_name(s, name) && find_var(s->ctx, fd, name) < 0 && s->ts_eq_end > s->ts_eq_start &&
        !fd->byte_code.error) {
        uint8_t *buf = fd->byte_code.buf;
        free_bytecode_atoms(s->ctx->rt, buf + s->ts_eq_start, s->ts_eq_end - s->ts_eq_start, false);
        memset(buf + s->ts_eq_start, OP_nop, s->ts_eq_end - s->ts_eq_start);
        if (m && s->ts_eq_export >= 0 && s->ts_eq_export < m->export_entries_count) {
            JSExportEntry *me = &m->export_entries[s->ts_eq_export];
            JS_FreeAtom(s->ctx, me->local_name);
            JS_FreeAtom(s->ctx, me->export_name);
            memmove(me, me + 1, sizeof(*me) * (m->export_entries_count - s->ts_eq_export - 1));
            m->export_entries_count--;
            m->ts_export_equals = false;
        }
    }
    JS_FreeAtom(s->ctx, name);
}

/* The function that holds the body of a CommonJS module. */
static __exception int ts_cjs_init(JSParseState *s)
{
    static const char *const names[] = {
        "exports", "require", "module", "__filename", "__dirname",
    };
    JSFunctionDef *fd = s->cur_func;
    int i, ret;

    fd->has_this_binding = true;
    fd->has_arguments_binding = true;
    fd->arguments_allowed = true;
    fd->has_simple_parameter_list = true;
    fd->in_function_body = true;
    fd->func_type = JS_PARSE_FUNC_EXPR;
    for (i = 0; i < countof(names); i++) {
        JSAtom name = JS_NewAtom(s->ctx, names[i]);
        if (name == JS_ATOM_NULL)
            return -1;
        ret = add_arg(s->ctx, fd, name);
        JS_FreeAtom(s->ctx, name);
        if (ret < 0)
            return -1;
    }
    fd->defined_arg_count = i;
    return 0;
}

static __exception int ts_cjs_emit_meta(JSParseState *s)
{
    JSAtom name = JS_NewAtom(s->ctx, TS_CJS_META);

    if (name == JS_ATOM_NULL)
        return -1;
    s->cjs_uses |= TS_CJS_USES_META;
    s->esm_this = true;
    ts_emit_get_var(s, name);
    s->cur_func->last_opcode_pos = -1;  /* not a valid assignment target */
    JS_FreeAtom(s->ctx, name);
    return 0;
}

/* The end of the source: declare the arguments it turned out to need.
   *pimports is set to the list for the host, or to JS_UNDEFINED. */
static __exception int ts_cjs_finish(JSParseState *s, JSValue *pimports)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    TSJsxOptions *o = &s->jsx_opt;
    const char *source = o->source ? o->source : "react";
    int len = o->source ? (int)o->source_len : 5, i, n = 0;
    JSValue list, spec;
    JSAtom name;
    DynBuf b;

    fd->ts_this_undefined = s->esm_this;
    if (!(s->cjs_uses & TS_CJS_USES_META) && !o->used)
        return 0;
    name = JS_NewAtom(ctx, TS_CJS_META);
    if (name == JS_ATOM_NULL)
        return -1;
    i = add_arg(ctx, fd, name);
    JS_FreeAtom(ctx, name);
    if (i < 0)
        return -1;
    if (!o->used)
        return 0;
    list = JS_NewArray(ctx);
    if (JS_IsException(list))
        return -1;
    for (i = 0; i < TS_JSX_IMPORT_COUNT; i++) {
        if (!(o->used & (1 << i)))
            continue;
        name = ts_jsx_local_name(ctx, i);
        if (name == JS_ATOM_NULL)
            goto fail;
        if (add_arg(ctx, fd, name) < 0) {
            JS_FreeAtom(ctx, name);
            goto fail;
        }
        JS_FreeAtom(ctx, name);
        js_dbuf_init(ctx, &b);
        dbuf_put(&b, (const uint8_t *)source, len);
        if (i != TS_JSX_CREATE_ELEMENT)
            dbuf_putstr(&b, o->dev ? "/jsx-dev-runtime" : "/jsx-runtime");
        if (dbuf_error(&b)) {
            dbuf_free(&b);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        spec = JS_NewStringLen(ctx, (const char *)b.buf, b.size);
        dbuf_free(&b);
        if (JS_IsException(spec) ||
            JS_DefinePropertyValueUint32(ctx, list, n++, spec, JS_PROP_C_W_E) < 0)
            goto fail;
        spec = JS_NewString(ctx, ts_jsx_import_names[i]);
        if (JS_IsException(spec) ||
            JS_DefinePropertyValueUint32(ctx, list, n++, spec, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    *pimports = list;
    return 0;
 fail:
    JS_FreeValue(ctx, list);
    return -1;
}

/* The function the host will call. Takes `fun_obj` and `imports`. */
static JSValue ts_cjs_closure(JSContext *ctx, JSValue fun_obj, JSValue imports,
                              int uses)
{
    JSValue func = js_closure(ctx, fun_obj, NULL, NULL);

    if (JS_IsException(func)) {
        JS_FreeValue(ctx, imports);
        return JS_EXCEPTION;
    }
    if ((uses && JS_DefinePropertyValueStr(ctx, func, "used", JS_TRUE, JS_PROP_C_W_E) < 0) ||
        ((uses & TS_CJS_USES_META) && JS_DefinePropertyValueStr(ctx, func, "meta", JS_TRUE, JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, imports);
        goto fail;
    }
    if (!JS_IsUndefined(imports) &&
        JS_DefinePropertyValueStr(ctx, func, "imports", imports, JS_PROP_C_W_E) < 0)
        goto fail;
    return func;
 fail:
    JS_FreeValue(ctx, func);
    return JS_EXCEPTION;
}

/* Scope resolution: a reference to the variable or argument of `fd`. */
static void ts_cjs_mark(JSFunctionDef *fd, JSAtom name, int idx)
{
    if (!fd->ts_cjs_uses || fd->ts_no_mark)
        return;
    if (name == JS_ATOM_this) {
        *fd->ts_cjs_uses |= TS_CJS_USES_MODULE;
    } else if (idx & ARGUMENT_VAR_OFFSET) {
        /* exports, require, module, __filename, __dirname */
        idx -= ARGUMENT_VAR_OFFSET;
        if (idx == 0 || idx == 2)
            *fd->ts_cjs_uses |= TS_CJS_USES_MODULE;
        else if (idx < 5)
            *fd->ts_cjs_uses |= TS_CJS_USES_REQUIRE;
    }
}

/* `name` stands for the `this` that JSX passes along. It does not tell the
   format of the file, as a `this` in the source does. */
static bool ts_is_jsx_self(JSFunctionDef *fd, JSAtom name)
{
    JSAtom self = ts_root(fd)->ts_self;
    return self != JS_ATOM_NULL && self == name;
}

/* The names that an ES module reads from import.meta. */
static __exception int ts_esm_names_init(JSContext *ctx, JSFunctionDef *fd)
{
    static const char *const names[TS_ESM_NAME_COUNT][2] = {
        { "require", "require" }, { "__filename", "path" }, { "__dirname", "dir" },
    };
    int i, j;

    for (i = 0; i < TS_ESM_NAME_COUNT; i++) {
        for (j = 0; j < 2; j++) {
            fd->ts_esm_names[i][j] = JS_NewAtom(ctx, names[i][j]);
            if (fd->ts_esm_names[i][j] == JS_ATOM_NULL)
                return -1;
        }
    }
    return 0;
}

/* Scope resolution: `name` is a global variable for `s`. */
static bool ts_esm_resolve(JSContext *ctx, JSFunctionDef *s, JSAtom name,
                           int op, DynBuf *bc)
{
    int i;

    if (op != OP_scope_get_var && op != OP_scope_get_var_undef &&
        op != OP_scope_get_ref)
        return false;
    while (s->parent)
        s = s->parent;
    if (s->ts_esm_names[0][0] == JS_ATOM_NULL)
        return false;
    for (i = 0; i < TS_ESM_NAME_COUNT; i++) {
        if (s->ts_esm_names[i][0] != name)
            continue;
        if (op == OP_scope_get_ref)
            dbuf_putc(bc, OP_undefined);
        dbuf_putc(bc, OP_special_object);
        dbuf_putc(bc, OP_SPECIAL_OBJECT_IMPORT_META);
        dbuf_putc(bc, OP_get_field);
        dbuf_put_u32(bc, JS_DupAtom(ctx, s->ts_esm_names[i][1]));
        return true;
    }
    return false;
}
