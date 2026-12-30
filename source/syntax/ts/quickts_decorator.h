/*
 * quickts: decorators and `accessor` fields, the part that is in the parser.
 *
 *     @a class C { @b m() {} @c x = 1; @d accessor y = 2; }
 *
 * These are JavaScript, not TypeScript, so they work without
 * JS_EVAL_FLAG_TYPESCRIPT too. Like Bun and esbuild without
 * "experimentalDecorators", this is the version of the TC39 proposal; the
 * older one of TypeScript is not here, and the decorators of parameters, that
 * only it has, are skipped.
 *
 * js_parse_class() calls the functions below. They evaluate the decorators
 * where they are written, and leave them in a hidden variable of the class
 * together with what else is needed: see quickts_decorator_rt.h for what it
 * holds and what it does. A class without decorators or accessors emits the
 * same code as ever.
 *
 *  - an accessor is a private field and a getter and a setter made here
 *    (ts_deco_function);
 *  - a decorated private method is a private field too, because the function
 *    that replaces it does not carry the brand that is checked otherwise;
 *  - a decorated private getter or setter calls the current one;
 *  - what addInitializer() registered runs at the start of the function that
 *    initializes the fields, or after its field.
 *
 * Included from core/compiler/literals.c, a part of tuxpo.c.
 */

/* What js_parse_class() keeps while it parses the body of one class */
typedef struct {
    JSAtom state;           /* the hidden variable, or JS_ATOM_NULL */
    int count;              /* the records so far */
    int member;             /* the one of the current member, or -1 */
    bool class_decorated;
    bool methods[2];        /* a method is decorated: instance, static */
    struct {
        JSAtom name;
        int index;
        bool is_static;
    } *priv;                /* the private methods that are fields */
    int priv_count, priv_size;
} TSDecorators;

typedef enum {
    TS_FN_FIELD_GET,        /* () => this.#name */
    TS_FN_FIELD_SET,        /* (v) => this.#name = v */
    TS_FN_CALL_GET,         /* () => record[FN].call(this) */
    TS_FN_CALL_SET,         /* (v) => record[FN or FN2].call(this, v) */
    TS_FN_ACCESS_HAS,       /* (o) => #name in o */
    TS_FN_ACCESS_GET,       /* (o) => o.#name */
    TS_FN_ACCESS_SET,       /* (o, v) => o.#name = v */
} TSDecoFunction;

static void ts_deco_free(JSContext *ctx, TSDecorators *d)
{
    int i;

    for (i = 0; i < d->priv_count; i++)
        JS_FreeAtom(ctx, d->priv[i].name);
    js_free(ctx, d->priv);
    JS_FreeAtom(ctx, d->state);
}

static void ts_emit_i32(JSParseState *s, int val)
{
    emit_op(s, OP_push_i32);
    emit_u32(s, val);
}

static void ts_emit_private(JSParseState *s, int op, JSAtom name)
{
    emit_op(s, op);
    emit_atom(s, name);
    emit_u16(s, s->cur_func->scope_level);
}

/* value -> result. `self` passes `this`. */
static void ts_deco_call(JSParseState *s, TSDecorators *d, int op, int index, bool self)
{
    ts_emit_get_var(s, d->state);
    emit_op(s, OP_swap);
    ts_emit_i32(s, index);
    ts_emit_i32(s, op);
    if (self)
        ts_emit_get_var(s, JS_ATOM_this);
    emit_op(s, OP_call);
    emit_u16(s, self ? 4 : 3);
}

/* value -> */
static void ts_deco_set(JSParseState *s, TSDecorators *d, int index, int slot)
{
    ts_deco_call(s, d, TS_DECO_OP(TS_DECO_SET, slot), index, false);
    emit_op(s, OP_drop);
}

/* -> value */
static void ts_deco_get(JSParseState *s, TSDecorators *d, int index, int slot)
{
    emit_op(s, OP_undefined);
    ts_deco_call(s, d, TS_DECO_OP(TS_DECO_GET, slot), index, false);
}

/* Declare the hidden variable, once per class */
static __exception int ts_deco_declare(JSParseState *s, TSDecorators *d)
{
    if (d->state != JS_ATOM_NULL)
        return 0;
    d->state = JS_NewAtom(s->ctx, "<decorators>");
    if (d->state == JS_ATOM_NULL ||
        define_var(s, s->cur_func, d->state, JS_VAR_DEF_CONST) < 0)
        return -1;
    emit_op(s, OP_special_object);
    emit_u8(s, OP_SPECIAL_OBJECT_DECORATORS);
    ts_emit_put_var_init(s, d->state);
    return 0;
}

/* A list of decorators, `@` being the current token: leaves an array */
static __exception int ts_parse_decorators(JSParseState *s)
{
    int count = 0;

    while (s->token.val == '@') {
        if (next_token(s))
            return -1;
        /* only `a.b.c(...)`, for `@a [b]() {}` is a computed name */
        s->ts_decorator_expr = true;
        if (js_parse_left_hand_side_expr(s))
            return -1;
        if (s->token.val == TOK_QUESTION_MARK_DOT)
            return js_parse_error(s, "optional chaining is not allowed in a decorator");
        if (++count > 65535)
            return js_parse_error(s, "too many decorators");
    }
    emit_op(s, OP_array_from);
    emit_u16(s, count);
    return 0;
}

/* The decorators of a class. js_parse_class() takes the array. */
static __exception int ts_parse_class_decorators(JSParseState *s)
{
    if (s->ts_class_decorated || s->ts_legacy_class)
        return js_parse_error(s, "decorators go before or after 'export', not both");
    if (s->ts_legacy_decorators) {
        /* parsed again after the class, see quickts_legacy.h */
        const uint8_t *start = s->token.ptr;
        js_parse_get_pos(s, &s->ts_legacy_pos);
        if (ts_skip_param_decorators(s) || ts_erased(s, start, ""))
            return -1;
    } else if (ts_parse_decorators(s)) {
        return -1;
    }
    if (ts_try_abstract_class(s) < 0)
        return -1;
    if (s->token.val != TOK_CLASS && s->token.val != TOK_EXPORT)
        return js_parse_error(s, "a class is expected after a decorator");
    if (s->ts_legacy_decorators)
        s->ts_legacy_class = true;
    else
        s->ts_class_decorated = true;
    return 0;
}

/* `@a @b(1) member`, or an accessor that needs a record */
static __exception int ts_deco_begin_member(JSParseState *s, TSDecorators *d)
{
    if (ts_deco_declare(s, d))
        return -1;
    if (s->token.val == '@') {
        if (ts_parse_decorators(s))
            return -1;
    } else {
        emit_op(s, OP_array_from);
        emit_u16(s, 0);
    }
    d->member = d->count++;
    ts_deco_call(s, d, TS_DECO_ADD, d->member, false);
    emit_op(s, OP_drop);
    return 0;
}

/* The name of the member is known; when it is computed (JS_ATOM_NULL) it is
   on the stack, and stays there. */
static __exception int ts_deco_set_key(JSParseState *s, TSDecorators *d, JSAtom name,
                                       TSDecoKind kind, bool is_static, bool is_private)
{
    if (name == JS_ATOM_NULL) {
        emit_op(s, OP_to_propkey);
        emit_op(s, OP_dup);
    } else if (s->ts_key_is_number) {
        if (emit_push_const(s, js_number(s->ts_number_key), 0))
            return -1;
    } else {
        JSValue str = JS_AtomToString(s->ctx, name);
        int ret;
        if (JS_IsException(str))
            return -1;
        ret = emit_push_const(s, str, 1);
        JS_FreeValue(s->ctx, str);
        if (ret)
            return -1;
    }
    ts_deco_set(s, d, d->member, TS_REC_KEY);
    ts_emit_i32(s, kind | (is_static ? TS_DECO_STATIC : 0) |
                (is_private ? TS_DECO_PRIVATE : 0));
    ts_deco_set(s, d, d->member, TS_REC_FLAGS);
    return 0;
}

/* Emit a small function: -> func */
static JSFunctionDef *ts_deco_function(JSParseState *s, TSDecorators *d, TSDecoFunction which,
                                       JSAtom name, int index, int slot)
{
    static const uint8_t arg_counts[] = { 0, 1, 0, 1, 1, 1, 2 };
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd;
    JSAtom arg[2] = { JS_ATOM_NULL, JS_ATOM_NULL };
    int i, idx, arg_count = arg_counts[which];
    bool has_value = true;

    fd = js_new_function_def(ctx, s->cur_func, false, false, s->filename,
                             s->token.line_num, s->token.col_num);
    if (!fd)
        return NULL;
    s->cur_func = fd;
    fd->has_home_object = true;
    fd->need_home_object = true;    /* for the brand check */
    fd->has_prototype = false;
    fd->has_this_binding = true;
    fd->has_simple_parameter_list = true;
    fd->arguments_allowed = true;
    fd->func_kind = JS_FUNC_NORMAL;
    fd->func_type = JS_PARSE_FUNC_METHOD;
    for (i = 0; i < arg_count; i++) {
        arg[i] = JS_NewAtom(ctx, i ? "<b>" : "<a>");
        if (arg[i] == JS_ATOM_NULL || add_arg(ctx, fd, arg[i]) < 0)
            goto fail;
    }
    fd->defined_arg_count = arg_count;
    if (push_scope(s) < 0)
        goto fail;
    fd->body_scope = fd->scope_level;

    switch (which) {
    case TS_FN_FIELD_GET:
        ts_emit_get_var(s, JS_ATOM_this);
        ts_emit_private(s, OP_scope_get_private_field, name);
        break;
    case TS_FN_FIELD_SET:
        ts_emit_get_var(s, JS_ATOM_this);
        ts_emit_get_var(s, arg[0]);
        ts_emit_private(s, OP_scope_put_private_field, name);
        has_value = false;
        break;
    case TS_FN_CALL_GET:
    case TS_FN_CALL_SET:
        ts_emit_get_var(s, JS_ATOM_this);
        ts_deco_get(s, d, index, slot);
        if (which == TS_FN_CALL_SET)
            ts_emit_get_var(s, arg[0]);
        emit_op(s, OP_call_method);
        emit_u16(s, which == TS_FN_CALL_SET);
        if (which == TS_FN_CALL_SET) {
            emit_op(s, OP_drop);
            has_value = false;
        }
        break;
    case TS_FN_ACCESS_HAS:
        ts_emit_get_var(s, arg[0]);
        ts_emit_private(s, OP_scope_in_private_field, name);
        break;
    case TS_FN_ACCESS_GET:
        ts_emit_get_var(s, arg[0]);
        ts_emit_private(s, OP_scope_get_private_field, name);
        break;
    case TS_FN_ACCESS_SET:
        ts_emit_get_var(s, arg[0]);
        ts_emit_get_var(s, arg[1]);
        ts_emit_private(s, OP_scope_put_private_field, name);
        has_value = false;
        break;
    }
    emit_return(s, has_value);
    s->cur_func = fd->parent;
    JS_FreeAtom(ctx, arg[0]);
    JS_FreeAtom(ctx, arg[1]);

    idx = cpool_add(s, JS_NULL);
    if (idx < 0)
        return NULL;
    fd->parent_cpool_idx = idx;
    emit_op(s, OP_fclosure);
    emit_u32(s, idx);
    return fd;

 fail:
    s->cur_func = fd->parent;
    JS_FreeAtom(ctx, arg[0]);
    JS_FreeAtom(ctx, arg[1]);
    return NULL;
}

/* The functions of context.access for a private member */
static __exception int ts_deco_access(JSParseState *s, TSDecorators *d, JSAtom name,
                                      TSDecoKind kind)
{
    int i;

    for (i = 0; i < 3; i++) {
        if ((i == 1 && kind == TS_DECO_SETTER) || (i == 2 && kind < TS_DECO_SETTER))
            continue;
        if (!ts_deco_function(s, d, TS_FN_ACCESS_HAS + i, name, 0, 0))
            return -1;
        ts_deco_set(s, d, d->member, TS_REC_HAS + i);
    }
    return 0;
}

/* obj func -> obj func: keep a decorated private getter or setter, and leave
   one that calls whatever takes its place */
static __exception int ts_deco_private_accessor(JSParseState *s, TSDecorators *d,
                                                JSAtom name, bool is_set, int slot)
{
    JSValue str = JS_AtomToString(s->ctx, name);
    JSAtom fn_name;

    if (!JS_IsException(str))
        str = JS_ConcatString3(s->ctx, is_set ? "set " : "get ", str, "");
    if (JS_IsException(str))
        return -1;
    fn_name = JS_ValueToAtom(s->ctx, str);
    JS_FreeValue(s->ctx, str);
    if (fn_name == JS_ATOM_NULL)
        return -1;
    emit_op(s, OP_set_name);
    emit_atom(s, fn_name);
    JS_FreeAtom(s->ctx, fn_name);
    emit_op(s, OP_set_home_object);
    ts_deco_set(s, d, d->member, slot);
    return ts_deco_function(s, d, is_set ? TS_FN_CALL_SET : TS_FN_CALL_GET,
                            JS_ATOM_NULL, d->member, slot) ? 0 : -1;
}

/* obj func -> obj: a decorated private method */
static __exception int ts_deco_private_method(JSParseState *s, TSDecorators *d,
                                              JSAtom name, bool is_static)
{
    JSContext *ctx = s->ctx;

    if (add_private_class_field(s, s->cur_func, name, JS_VAR_PRIVATE_METHOD_FIELD, is_static) < 0)
        return -1;
    emit_op(s, OP_set_home_object);
    emit_op(s, OP_set_name);
    emit_atom(s, name);
    ts_deco_set(s, d, d->member, TS_REC_FN);
    emit_op(s, OP_private_symbol);
    emit_atom(s, name);
    ts_emit_put_var_init(s, name);
    if (js_resize_array(ctx, (void **)&d->priv, sizeof(d->priv[0]), &d->priv_size,
                        d->priv_count + 1))
        return -1;
    d->priv[d->priv_count].name = JS_DupAtom(ctx, name);
    d->priv[d->priv_count].index = d->member;
    d->priv[d->priv_count++].is_static = is_static;
    return ts_deco_access(s, d, name, TS_DECO_METHOD);
}

/* true if the current token is the `accessor` of `accessor x = 1`. */
static bool ts_is_accessor(JSParseState *s)
{
    int c;

    if (!ts_is_word(s, "accessor"))
        return false;
    c = peek_token(s, true);
    return !(c == '\n' || c == ';' || c == '}' || c == '=' || c == '(' ||
             c == ',' || c == ':' || c == '?' || c == '!' || c == '<' || c == TOK_EOF);
}

/* The getter and the setter of `accessor name`, whose value is in the private
   field `storage`. obj [key] -> obj, the key when name is JS_ATOM_NULL. */
static __exception int ts_deco_accessor(JSParseState *s, TSDecorators *d, JSAtom name,
                                        JSAtom storage, bool is_static, bool is_private,
                                        bool decorated)
{
    JSContext *ctx = s->ctx;
    int i;

    for (i = 0; i < 2; i++) {
        if (name == JS_ATOM_NULL && i == 1)
            ts_deco_get(s, d, d->member, TS_REC_KEY);
        if (!ts_deco_function(s, d, i ? TS_FN_FIELD_SET : TS_FN_FIELD_GET, storage, 0, 0))
            return -1;
        if (is_private) {
            JSAtom var = i ? get_private_setter_name(ctx, name) : JS_DupAtom(ctx, name);
            if (var == JS_ATOM_NULL)
                return -1;
            if ((decorated && ts_deco_private_accessor(s, d, name, i, TS_REC_FN + i)) ||
                add_private_class_field(s, s->cur_func, var, i ? JS_VAR_PRIVATE_SETTER :
                                        JS_VAR_PRIVATE_GETTER_SETTER, is_static) < 0) {
                JS_FreeAtom(ctx, var);
                return -1;
            }
            emit_op(s, OP_set_home_object);
            ts_emit_put_var_init(s, var);
            JS_FreeAtom(ctx, var);
        } else {
            if (name == JS_ATOM_NULL) {
                emit_op(s, OP_define_method_computed);
            } else {
                emit_op(s, OP_define_method);
                emit_atom(s, name);
            }
            emit_u8(s, OP_DEFINE_METHOD_GETTER + i);
        }
    }
    if (is_private && decorated)
        return ts_deco_access(s, d, name, TS_DECO_ACCESSOR);
    return 0;
}

/* Take back what ts_emit_param_fields() emitted in the constructor, and in its
   arrow functions that call super(): the methods were not known then. */
static void ts_drop_param_fields(JSContext *ctx, JSFunctionDef *ctor, JSFunctionDef *fd)
{
    uint8_t *p, *end;
    struct list_head *el;
    int i;

    if (fd->byte_code.error)
        return;
    p = fd->byte_code.buf;
    end = p + fd->byte_code.size;
    for (; p < end; p += opcode_info[*p].size) {
        if (*p != OP_scope_get_var || end - p < 14 ||
            get_u32(p + 1) != JS_ATOM_this || p[7] != OP_undefined ||
            p[8] != OP_define_field || p[13] != OP_drop)
            continue;
        for (i = 0; i < ctor->ts_pprop_count; i++) {
            if (get_u32(p + 9) == ctor->ts_pprops[i].name) {
                JS_FreeAtom(ctx, ctor->ts_pprops[i].name);
                memset(p, OP_nop, 14);
                break;
            }
        }
    }
    list_for_each(el, &fd->child_list) {
        JSFunctionDef *fd1 = list_entry(el, JSFunctionDef, link);
        if (fd1->func_type == JS_PARSE_FUNC_ARROW)
            ts_drop_param_fields(ctx, ctor, fd1);
    }
}

/* The end of the body: what goes at the start of the functions that initialize
   the fields */
static __exception int ts_deco_end_body(JSParseState *s, TSDecorators *d,
                                        ClassFieldsDef *fields, JSFunctionDef *ctor)
{
    int i, k, old_size, ret;

    if (d->state == JS_ATOM_NULL)
        return 0;
    for (i = 0; i < 2; i++) {
        ClassFieldsDef *cf = &fields[i];
        if (!d->methods[i])
            continue;
        if (!cf->fields_init_fd && emit_class_init_start(s, cf))
            return -1;
        s->cur_func = cf->fields_init_fd;
        old_size = s->cur_func->byte_code.size;
        for (k = 0; k < d->priv_count; k++) {
            if (d->priv[k].is_static != i)
                continue;
            ts_emit_get_var(s, JS_ATOM_this);
            ts_emit_get_var(s, d->priv[k].name);
            ts_deco_get(s, d, d->priv[k].index, TS_REC_FN);
            emit_op(s, OP_define_private_field);
            emit_op(s, OP_drop);
        }
        emit_op(s, OP_undefined);
        ts_deco_call(s, d, TS_DECO_EXTRA_METHODS, i, true);
        emit_op(s, OP_drop);
        if (i == 0 && ctor->ts_pprop_count) {
            /* the parameter properties come after them, as in TypeScript */
            ts_drop_param_fields(s->ctx, ctor, ctor);
            for (k = 0; k < ctor->ts_pprop_count; k++) {
                ts_emit_get_var(s, JS_ATOM_this);
                emit_op(s, OP_undefined);
                emit_op(s, OP_define_field);
                emit_atom(s, ctor->ts_pprops[k].name);
                emit_op(s, OP_drop);
            }
        }
        ret = ts_move_code_to_end(s, cf->start_pos, old_size);
        s->cur_func = s->cur_func->parent;
        if (ret)
            return -1;
    }
    return 0;
}

/* The class exists, its static fields do not. class -> class, or
   class -> new_class class when it is decorated. */
static __exception int ts_deco_apply_all(JSParseState *s, TSDecorators *d, JSAtom class_name)
{
    if (d->state == JS_ATOM_NULL)
        return 0;
    emit_op(s, OP_dup);
    ts_deco_call(s, d, TS_DECO_APPLY, 0, false);
    emit_op(s, OP_drop);
    if (!d->class_decorated)
        return 0;
    emit_op(s, OP_dup);
    ts_emit_get_var(s, d->state);
    emit_op(s, OP_swap);
    ts_emit_i32(s, 0);
    ts_emit_i32(s, TS_DECO_APPLY_CLASS);
    if (class_name != JS_ATOM_NULL) {
        emit_op(s, OP_push_atom_value);
        emit_atom(s, class_name);
    } else {
        emit_op(s, OP_undefined);
    }
    emit_op(s, OP_call);
    emit_u16(s, 4);
    if (class_name != JS_ATOM_NULL) {
        emit_op(s, OP_dup);
        ts_emit_put_var_init(s, class_name);
    }
    emit_op(s, OP_swap);
    return 0;
}

/* new_class class -> new_class: the static fields are there too */
static void ts_deco_end_class(JSParseState *s, TSDecorators *d)
{
    if (!d->class_decorated)
        return;
    emit_op(s, OP_drop);
    emit_op(s, OP_dup);
    ts_deco_call(s, d, TS_DECO_EXTRA_CLASS, 0, false);
    emit_op(s, OP_drop);
}

/* `m(@a x)`: only TypeScript's older decorators apply there. The current token
   is the `@`; nothing is evaluated. */
static __exception int ts_skip_param_decorators(JSParseState *s)
{
    while (s->token.val == '@') {
        if (next_token(s))
            return -1;
        if (s->token.val == '(') {
            if (ts_skip_bracketed(s))
                return -1;
            continue;
        }
        for (;;) {
            if (!token_is_ident(s->token.val))
                return js_parse_error(s, "invalid decorator");
            if (next_token(s))
                return -1;
            if (s->token.val != '.')
                break;
            if (next_token(s))
                return -1;
        }
        while (s->token.val == '(') {
            if (ts_skip_bracketed(s))
                return -1;
        }
    }
    return 0;
}
