/*
 * quickts: the decorators of TypeScript before TC39's, with
 * "experimentalDecorators" (JS_EVAL_FLAG_TS_LEGACY_DECORATORS), as tsc
 * emits them:
 *
 *     @a class C { @b m(@c x) {} @d p; }
 *
 * is, after the class and its static fields,
 *
 *     __decorate([b, __param(0, c)], C.prototype, "m", null);
 *     __decorate([d], C.prototype, "p", void 0);
 *     C = __decorate([a], C);
 *
 * the members of instances first, then the static ones, then the class with
 * the decorators of the parameters of its constructor. The decorators are
 * skipped where they are written and parsed again there, at the end of the
 * class: they run in the scope that holds the class, after it.
 * js_ts_legacy_decorate() in quickts_decorator_rt.h is __decorate.
 *
 * Included from core/compiler/literals.c, a part of wirch.c.
 */

typedef struct {
    JSParsePos pos;         /* the first `@` */
    int member;             /* in members */
    int param;              /* -1, or the index of the parameter */
} TSLegacyRun;

typedef struct {
    JSAtom key;             /* JS_ATOM_NULL: computed, in key_var */
    JSAtom key_var;
    bool key_is_number;
    double number_key;
    uint8_t kind;           /* TS_LEGACY_FIELD, _METHOD or _CLASS */
    bool is_static;
    /* for emitDecoratorMetadata: what follows the name, and what it is */
    JSParsePos sig;
    uint8_t sub;            /* TS_SUB_FIELD, _METHOD, _GETTER or _SETTER */
    bool is_async;
} TSLegacyMember;

enum { TS_SUB_FIELD, TS_SUB_METHOD, TS_SUB_GETTER, TS_SUB_SETTER };

typedef struct TSLegacy {
    JSFunctionDef *fd;      /* where the class is */
    TSLegacyMember *members;    /* 0 is the class */
    int count, size;
    TSLegacyRun *runs;
    int run_count, run_size;
    int current;            /* the member being parsed, or -1 */
    bool pending;           /* a run waits for the member that follows */
    JSAtom class_var;       /* the class, while the decorators run */
    int last;               /* the member that ts_legacy_member() added, or -1 */
    bool has_ctor;          /* a constructor with a body, whose parameters are at: */
    JSParsePos ctor_sig;
} TSLegacy;

static void ts_legacy_free(JSContext *ctx, TSLegacy *lg)
{
    int i;
    for (i = 0; i < lg->count; i++) {
        JS_FreeAtom(ctx, lg->members[i].key);
        JS_FreeAtom(ctx, lg->members[i].key_var);
    }
    js_free(ctx, lg->members);
    js_free(ctx, lg->runs);
    JS_FreeAtom(ctx, lg->class_var);
}

static int ts_legacy_add_member(JSParseState *s, TSLegacy *lg, uint8_t kind, bool is_static)
{
    TSLegacyMember *m;
    if (js_resize_array(s->ctx, (void **)&lg->members, sizeof(*m), &lg->size, lg->count + 1))
        return -1;
    m = &lg->members[lg->count];
    memset(m, 0, sizeof(*m));
    m->key = JS_ATOM_NULL;
    m->key_var = JS_ATOM_NULL;
    m->kind = kind;
    m->is_static = is_static;
    return lg->count++;
}

static int ts_legacy_add_run(JSParseState *s, TSLegacy *lg, const JSParsePos *pos, int member, int param)
{
    TSLegacyRun *r;
    if (js_resize_array(s->ctx, (void **)&lg->runs, sizeof(*r), &lg->run_size, lg->run_count + 1))
        return -1;
    r = &lg->runs[lg->run_count++];
    r->pos = *pos;
    r->member = member;
    r->param = param;
    return 0;
}

/* A run of decorators whose member never came: a signature that tsc does not decorate */
static void ts_legacy_drop_pending(TSLegacy *lg)
{
    while (lg->run_count > 0 && lg->runs[lg->run_count - 1].member < 0)
        lg->run_count--;
    lg->pending = false;
}

/* The decorators at the current `@`, skipped: they are parsed again at the end */
static __exception int ts_legacy_skip(JSParseState *s, TSLegacy *lg, int member, int param)
{
    const uint8_t *start = s->token.ptr;
    if (lg) {
        JSParsePos pos;
        js_parse_get_pos(s, &pos);
        if (ts_legacy_add_run(s, lg, &pos, member, param))
            return -1;
    }
    if (ts_skip_param_decorators(s))
        return -1;
    return ts_erased(s, start, "");
}

/* `@a @b member`: the run belongs to the member that follows */
static __exception int ts_legacy_member_decorators(JSParseState *s, TSLegacy *lg)
{
    if (ts_legacy_skip(s, lg, -1, -1))
        return -1;
    lg->pending = true;
    return 0;
}

/* The name of a member is parsed; a computed one is on the stack, and stays
   there. A method or an accessor is current while its parameters are parsed. */
static __exception int ts_legacy_member(JSParseState *s, TSLegacy *lg, JSAtom name, bool is_method,
                                        bool is_static, bool is_private, bool is_ctor)
{
    TSLegacyMember *m;
    char buf[32];
    int i, idx;

    lg->current = -1;
    lg->last = -1;
    if (is_private || is_ctor) {
        /* a decorator is not valid there, for tsc */
        ts_legacy_drop_pending(lg);
        return 0;
    }
    idx = ts_legacy_add_member(s, lg, is_method ? TS_LEGACY_METHOD : TS_LEGACY_FIELD, is_static);
    if (idx < 0)
        return -1;
    m = &lg->members[idx];
    if (name != JS_ATOM_NULL) {
        m->key = JS_DupAtom(s->ctx, name);
        m->key_is_number = s->ts_key_is_number;
        m->number_key = s->ts_number_key;
    } else {
        snprintf(buf, sizeof(buf), "<legacy key %d>", idx);
        m->key_var = JS_NewAtom(s->ctx, buf);
        if (m->key_var == JS_ATOM_NULL || define_var(s, lg->fd, m->key_var, JS_VAR_DEF_CONST) < 0)
            return -1;
        emit_op(s, OP_to_propkey);
        emit_op(s, OP_dup);
        ts_emit_put_var_init(s, m->key_var);
    }
    if (lg->pending) {
        for (i = lg->run_count - 1; i >= 0 && lg->runs[i].member < 0; i--)
            lg->runs[i].member = idx;
        lg->pending = false;
    }
    if (is_method)
        lg->current = idx;
    lg->last = idx;
    return 0;
}

/* `m(@a x)`, in the method or constructor `fd` */
static __exception int ts_legacy_param(JSParseState *s, JSFunctionDef *fd, bool is_ctor)
{
    TSLegacy *lg = s->ts_legacy;
    if (!lg || fd->parent != lg->fd || (!is_ctor && lg->current < 0))
        return ts_legacy_skip(s, NULL, -1, -1);
    return ts_legacy_skip(s, lg, is_ctor ? 0 : lg->current, fd->arg_count);
}

static bool ts_legacy_has_runs(TSLegacy *lg, int member)
{
    int i;
    for (i = 0; i < lg->run_count; i++)
        if (lg->runs[i].member == member)
            return true;
    return false;
}


/* emitDecoratorMetadata, as tsc's typeserializer.go, from the syntax alone:
   design:type, design:paramtypes and design:returntype. A type is a global
   constructor (String for string, Function for a function type...) or, for a
   reference to a name, what that name holds at that moment if it is a
   function, else Object:
       typeof (_a = typeof X !== "undefined" && X) === "function" ? _a : Object
   which is what tsc emits for a name that it cannot resolve. Without its
   checker an enum or an alias of a primitive is Object here too. */

enum {
    TSM_VOID,       /* void 0 */
    TSM_OBJECT,
    TSM_GLOBAL,     /* path[0]: Function, String... */
    TSM_REF,        /* path: a name, maybe qualified */
    /* as written, before a union reduces them */
    TSM_NEVER, TSM_UNKNOWN, TSM_ANY, TSM_NULL, TSM_UNDEFINED,
};

#define TSM_PATH 8
#define TSM_LOOSE 1     /* strictNullChecks: false */
#define TSM_BRANCH 2    /* a branch of a conditional type: a name is Object */

typedef struct {
    uint8_t kind, n;
    JSAtom path[TSM_PATH];
    bool array;         /* T[]: elem is T, for a rest parameter */
    uint8_t ekind, en;
    JSAtom epath[TSM_PATH];
    bool typed;         /* written, for a setter */
} TSMeta;

static void ts_meta_free(JSContext *ctx, TSMeta *t)
{
    int i;
    for (i = 0; i < t->n; i++)
        JS_FreeAtom(ctx, t->path[i]);
    for (i = 0; i < t->en; i++)
        JS_FreeAtom(ctx, t->epath[i]);
    t->n = t->en = 0;
}

static void ts_meta_set(JSContext *ctx, TSMeta *t, int kind, JSAtom global)
{
    ts_meta_free(ctx, t);
    t->kind = kind;
    t->array = false;
    if (kind == TSM_GLOBAL) {
        t->path[0] = global;   /* a constant atom */
        t->n = 1;
    }
}

/* What a type is once written: the reduced kinds only */
static int ts_meta_kind(const TSMeta *t)
{
    switch (t->kind) {
    case TSM_NEVER:
    case TSM_NULL:
    case TSM_UNDEFINED:
        return TSM_VOID;
    case TSM_UNKNOWN:
    case TSM_ANY:
        return TSM_OBJECT;
    default:
        return t->kind;
    }
}

static bool ts_meta_equal(const TSMeta *a, const TSMeta *b)
{
    int i;
    if (ts_meta_kind(a) != ts_meta_kind(b) || a->n != b->n)
        return false;
    for (i = 0; i < a->n; i++)
        if (a->path[i] != b->path[i])
            return false;
    return true;
}

static void ts_meta_move(JSContext *ctx, TSMeta *to, TSMeta *from)
{
    ts_meta_free(ctx, to);
    *to = *from;
    from->n = from->en = 0;
}

static __exception int ts_meta_type(JSParseState *s, TSMeta *t, int flags);

static bool ts_meta_word(JSParseState *s, const char *kw)
{
    return ts_is_word(s, kw) && peek_token(s, false) != '.';
}

/* A name, maybe qualified, and its type arguments */
static __exception int ts_meta_entity(JSParseState *s, TSMeta *t, int flags)
{
    ts_meta_set(s->ctx, t, TSM_REF, JS_ATOM_NULL);
    for (;;) {
        if (t->n < TSM_PATH)
            t->path[t->n++] = JS_DupAtom(s->ctx, s->token.u.ident.atom);
        if (next_token(s))
            return -1;
        if (s->token.val != '.')
            break;
        if (next_token(s))
            return -1;
        if (!token_is_ident(s->token.val))
            break;
    }
    if (s->token.val == '<' && ts_skip_type_args(s))
        return -1;
    if (flags & TSM_BRANCH)
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
    return 0;
}

/* `(...) => T`, the current token being after the parameters */
static __exception int ts_meta_arrow(JSParseState *s, TSMeta *t)
{
    TSMeta r = { 0 };
    int ret = 0;
    if (s->token.val == TOK_ARROW) {
        if (next_token(s))
            return -1;
        ret = ts_meta_type(s, &r, 0);
        ts_meta_free(s->ctx, &r);
    }
    ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_Function);
    return ret;
}

static __exception int ts_meta_primary(JSParseState *s, TSMeta *t, int flags)
{
    JSParsePos pos;
    TSMeta inner = { 0 };
    int ret;

    switch (s->token.val) {
    case '(':
        js_parse_get_pos(s, &pos);
        if (ts_skip_bracketed(s))
            return -1;
        if (s->token.val == TOK_ARROW)
            return ts_meta_arrow(s, t);
        if (js_parse_seek_token(s, &pos) || next_token(s))
            return -1;
        if (ts_meta_type(s, t, flags))
            return -1;
        if (s->token.val == ')')
            return next_token(s);
        return 0;
    case '<':
        if (ts_skip_type_params(s))
            return -1;
        if (s->token.val == '(' && ts_skip_bracketed(s))
            return -1;
        return ts_meta_arrow(s, t);
    case TOK_NEW:
        if (next_token(s))
            return -1;
        if (s->token.val == '<' && ts_skip_type_params(s))
            return -1;
        if (s->token.val == '(' && ts_skip_bracketed(s))
            return -1;
        return ts_meta_arrow(s, t);
    case '{':
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return ts_skip_bracketed(s);
    case '[':
        ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_Array);
        return ts_skip_bracketed(s);
    case TOK_STRING:
        ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_String);
        return next_token(s);
    case TOK_TEMPLATE:
        ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_String);
        return ts_skip_type_unit(s);
    case '-':
        if (next_token(s))
            return -1;
        /* fall through */
    case TOK_NUMBER:
        ts_meta_set(s->ctx, t, TSM_GLOBAL, s->token.val == TOK_NUMBER &&
                    JS_IsBigInt(s->token.u.num.val) ? JS_ATOM_BigInt : JS_ATOM_Number);
        return next_token(s);
    case TOK_TRUE:
    case TOK_FALSE:
        ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_Boolean);
        return next_token(s);
    case TOK_NULL:
        ts_meta_set(s->ctx, t, TSM_NULL, JS_ATOM_NULL);
        return next_token(s);
    case TOK_VOID:
        ts_meta_set(s->ctx, t, TSM_VOID, JS_ATOM_NULL);
        return next_token(s);
    case TOK_THIS:
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return next_token(s);
    case TOK_TYPEOF:
    case TOK_IMPORT:
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return ts_skip_type_unit(s);
    }
    if (!token_is_ident(s->token.val)) {
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return ts_skip_type_unit(s);
    }
    if (ts_meta_word(s, "readonly")) {
        if (next_token(s))
            return -1;
        return ts_meta_primary(s, t, flags);
    }
    if (ts_meta_word(s, "keyof") || ts_meta_word(s, "unique") || ts_meta_word(s, "infer")) {
        if (next_token(s))
            return -1;
        ret = ts_meta_primary(s, &inner, flags);
        ts_meta_free(s->ctx, &inner);
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return ret;
    }
    if (ts_meta_word(s, "abstract") && peek_token(s, false) == TOK_NEW) {
        if (next_token(s))
            return -1;
        return ts_meta_primary(s, t, flags);
    }
    {
        static const struct { const char *word; uint8_t kind; JSAtom global; } words[] = {
            { "string", TSM_GLOBAL, JS_ATOM_String },
            { "number", TSM_GLOBAL, JS_ATOM_Number },
            { "boolean", TSM_GLOBAL, JS_ATOM_Boolean },
            { "bigint", TSM_GLOBAL, JS_ATOM_BigInt },
            { "symbol", TSM_GLOBAL, JS_ATOM_Symbol },
            { "object", TSM_OBJECT, JS_ATOM_NULL },
            { "any", TSM_ANY, JS_ATOM_NULL },
            { "unknown", TSM_UNKNOWN, JS_ATOM_NULL },
            { "never", TSM_NEVER, JS_ATOM_NULL },
            { "undefined", TSM_UNDEFINED, JS_ATOM_NULL },
        };
        size_t i;
        for (i = 0; i < countof(words); i++) {
            if (ts_meta_word(s, words[i].word) && peek_token(s, false) != '<') {
                ts_meta_set(s->ctx, t, words[i].kind, words[i].global);
                return next_token(s);
            }
        }
    }
    return ts_meta_entity(s, t, flags);
}

/* T[], T[K] */
static __exception int ts_meta_postfix(JSParseState *s, TSMeta *t, int flags)
{
    if (ts_meta_primary(s, t, flags))
        return -1;
    while (s->token.val == '[' && !s->got_lf) {
        if (next_token(s))
            return -1;
        if (s->token.val == ']') {
            TSMeta elem = *t;
            t->n = t->en = 0;
            ts_meta_set(s->ctx, t, TSM_GLOBAL, JS_ATOM_Array);
            t->array = true;
            t->ekind = ts_meta_kind(&elem);
            t->en = elem.n;
            memcpy(t->epath, elem.path, sizeof(elem.path));
            elem.n = 0;
            ts_meta_free(s->ctx, &elem);
        } else {
            TSMeta index = { 0 };
            int ret = ts_meta_type(s, &index, flags);
            ts_meta_free(s->ctx, &index);
            if (ret)
                return -1;
            ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
            if (s->token.val != ']')
                return 0;
        }
        if (next_token(s))
            return -1;
    }
    return 0;
}

/* A | B or A & B, reduced as tsc's serializeUnionOrIntersectionConstituents */
static __exception int ts_meta_list(JSParseState *s, TSMeta *t, int flags, int op)
{
    TSMeta part = { 0 }, acc = { 0 };
    int count = 0, done = -1, ret = -1;
    bool leading = s->token.val == op;

    if (leading && next_token(s))
        return -1;
    for (;;) {
        if (op == '|' ? ts_meta_list(s, &part, flags, '&') : ts_meta_postfix(s, &part, flags))
            goto fail;
        count++;
        if (count == 1 && s->token.val != op && !leading) {
            /* not a list: the type as written */
            ts_meta_move(s->ctx, t, &part);
            return 0;
        }
        if (done < 0) {
            int k = part.kind;
            if (k == TSM_NEVER) {
                if (op == '&')
                    done = TSM_VOID;
            } else if (k == TSM_UNKNOWN) {
                if (op == '|')
                    done = TSM_OBJECT;
            } else if (k == TSM_ANY) {
                done = TSM_OBJECT;
            } else if ((flags & TSM_LOOSE) && (k == TSM_NULL || k == TSM_UNDEFINED)) {
                /* elided */
            } else if (ts_meta_kind(&part) == TSM_OBJECT) {
                done = TSM_OBJECT;
            } else if (acc.kind || acc.n || count > 1) {
                if (acc.n || acc.kind) {
                    if (!ts_meta_equal(&acc, &part))
                        done = TSM_OBJECT;
                } else {
                    ts_meta_move(s->ctx, &acc, &part);
                    acc.kind = ts_meta_kind(&acc);
                }
            }
            if (done < 0 && !acc.kind && !acc.n && part.n + part.kind &&
                k != TSM_NEVER && k != TSM_UNKNOWN && !((flags & TSM_LOOSE) && (k == TSM_NULL || k == TSM_UNDEFINED))) {
                ts_meta_move(s->ctx, &acc, &part);
                acc.kind = ts_meta_kind(&acc);
            }
        }
        ts_meta_free(s->ctx, &part);
        memset(&part, 0, sizeof(part));
        if (s->token.val != op)
            break;
        if (next_token(s))
            goto fail;
    }
    if (done >= 0) {
        ts_meta_set(s->ctx, t, done, JS_ATOM_NULL);
    } else if (acc.n || acc.kind) {
        ts_meta_move(s->ctx, t, &acc);
    } else {
        ts_meta_set(s->ctx, t, TSM_VOID, JS_ATOM_NULL);
    }
    ret = 0;
fail:
    ts_meta_free(s->ctx, &part);
    ts_meta_free(s->ctx, &acc);
    return ret;
}

/* A type, with `A extends B ? C : D`, which is C | D */
static __exception int ts_meta_type(JSParseState *s, TSMeta *t, int flags)
{
    TSMeta yes = { 0 }, no = { 0 }, ext = { 0 };
    int ret = -1;

    if (ts_meta_list(s, t, flags, '|'))
        return -1;
    if (s->token.val != TOK_EXTENDS)
        return 0;
    if (next_token(s) || ts_meta_list(s, &ext, flags, '|'))
        goto fail;
    if (s->token.val != '?' || next_token(s) || ts_meta_type(s, &yes, flags | TSM_BRANCH))
        goto fail;
    if (s->token.val != ':' || next_token(s) || ts_meta_type(s, &no, flags | TSM_BRANCH))
        goto fail;
    /* as a union of the two branches */
    if (yes.kind == TSM_ANY || no.kind == TSM_ANY || yes.kind == TSM_UNKNOWN || no.kind == TSM_UNKNOWN) {
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
    } else if (yes.kind == TSM_NEVER) {
        ts_meta_move(s->ctx, t, &no);
        t->kind = ts_meta_kind(t);
    } else if (no.kind == TSM_NEVER || ts_meta_equal(&yes, &no)) {
        ts_meta_move(s->ctx, t, &yes);
        t->kind = ts_meta_kind(t);
    } else {
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
    }
    ret = 0;
fail:
    ts_meta_free(s->ctx, &yes);
    ts_meta_free(s->ctx, &no);
    ts_meta_free(s->ctx, &ext);
    return ret;
}

/* `: T` or nothing, which is Object */
static __exception int ts_meta_annotation(JSParseState *s, TSMeta *t, int flags)
{
    if (s->token.val != ':') {
        ts_meta_set(s->ctx, t, TSM_OBJECT, JS_ATOM_NULL);
        return 0;
    }
    if (next_token(s))
        return -1;
    return ts_meta_type(s, t, flags);
}

/* The value of a type: -> value */
static void ts_meta_emit(JSParseState *s, const TSMeta *t, bool elem)
{
    int kind = elem ? t->ekind : ts_meta_kind(t), n = elem ? t->en : t->n, i, l_object, l_done;
    const JSAtom *path = elem ? t->epath : t->path;

    switch (kind) {
    case TSM_VOID:
        emit_op(s, OP_undefined);
        return;
    case TSM_GLOBAL:
        ts_emit_get_var(s, path[0]);
        return;
    case TSM_REF:
        if (n > 0)
            break;
        /* fall through */
    default:
        ts_emit_get_var(s, JS_ATOM_Object);
        return;
    }
    if (n == 1) {
        /* an enum of this file, as tsc: Number, or String when its members
           are strings, Object when they are both */
        TSSymbol *sym;
        for (sym = ts_root(s->cur_func)->ts_symbols; sym; sym = sym->next) {
            if (sym->kind == TS_SYM_ENUM && sym->name == path[0]) {
                int strings = 0;
                for (i = 0; i < sym->const_count; i++)
                    strings += JS_IsString(sym->consts[i].value);
                ts_emit_get_var(s, !strings ? JS_ATOM_Number : strings == sym->const_count &&
                                strings == sym->count ? JS_ATOM_String : JS_ATOM_Object);
                return;
            }
        }
    }
    l_object = new_label(s);
    l_done = new_label(s);
    emit_op(s, OP_scope_get_var_undef);
    emit_atom(s, path[0]);
    emit_u16(s, s->cur_func->scope_level);
    for (i = 1; i < n; i++) {
        emit_op(s, OP_dup);
        emit_op(s, OP_is_undefined);
        emit_goto(s, OP_if_true, l_object);
        emit_op(s, OP_get_field);
        emit_atom(s, path[i]);
    }
    emit_op(s, OP_dup);
    emit_op(s, OP_typeof);
    emit_op(s, OP_push_atom_value);
    emit_atom(s, JS_ATOM_function);
    emit_op(s, OP_strict_eq);
    emit_goto(s, OP_if_true, l_done);
    emit_label(s, l_object);
    emit_op(s, OP_drop);
    ts_emit_get_var(s, JS_ATOM_Object);
    emit_label(s, l_done);
}

/* The parameters at `(`, as design:paramtypes: -> array. The token after the
   `)` is current at the end. */
static __exception int ts_meta_params(JSParseState *s, int flags)
{
    TSMeta t = { 0 };
    int count = 0, index = 0;

    if (s->token.val != '(' || next_token(s))
        return -1;
    while (s->token.val != ')' && s->token.val != TOK_EOF) {
        bool rest = false, skip = false;
        while (s->token.val == '@') {
            if (ts_skip_param_decorators(s))
                return -1;
        }
        if (index == 0 && s->token.val == TOK_THIS)
            skip = true;
        if (ts_param_modifiers(s) < 0)
            return -1;
        if (s->token.val == TOK_ELLIPSIS) {
            rest = true;
            if (next_token(s))
                return -1;
        }
        if (s->token.val == '{' || s->token.val == '[') {
            if (ts_skip_bracketed(s))
                return -1;
        } else if (next_token(s)) {
            return -1;
        }
        if (s->token.val == '?' && next_token(s))
            return -1;
        if (ts_meta_annotation(s, &t, flags))
            return -1;
        if (!skip) {
            if (rest && t.array && s->token.val != '=')
                ts_meta_emit(s, &t, true);
            else if (rest)
                ts_meta_emit(s, &t, t.array);
            else
                ts_meta_emit(s, &t, false);
            count++;
        }
        ts_meta_free(s->ctx, &t);
        if (s->token.val == '=') {
            /* the default value, skipped */
            if (next_token(s))
                return -1;
            while (s->token.val != ',' && s->token.val != ')' && s->token.val != TOK_EOF) {
                if (s->token.val == '(' || s->token.val == '[' || s->token.val == '{') {
                    if (ts_skip_bracketed(s))
                        return -1;
                } else if (next_token(s)) {
                    return -1;
                }
            }
        }
        index++;
        if (s->token.val == ',' && next_token(s))
            return -1;
    }
    if (next_token(s))
        return -1;
    emit_op(s, OP_array_from);
    emit_u16(s, count);
    return 0;
}

/* After the name of a method: `?`, `<...>`, then the parameters */
static __exception int ts_meta_to_params(JSParseState *s)
{
    if ((s->token.val == '?' || s->token.val == '!') && next_token(s))
        return -1;
    if (s->token.val == '<' && ts_skip_type_params(s))
        return -1;
    return 0;
}


/* The type of the value parameter of a setter, when it has one: 1 */
static int ts_meta_setter_type(JSParseState *s, TSLegacyMember *m, TSMeta *t, int flags)
{
    if (js_parse_seek_token(s, &m->sig) || ts_meta_to_params(s))
        return -1;
    if (s->token.val != '(' || next_token(s))
        return -1;
    if (s->token.val == TOK_THIS) {
        /* `this: T, value` */
        while (s->token.val != ',' && s->token.val != ')' && s->token.val != TOK_EOF) {
            if (s->token.val == '(' || s->token.val == '[' || s->token.val == '{') {
                if (ts_skip_bracketed(s))
                    return -1;
            } else if (next_token(s)) {
                return -1;
            }
        }
        if (s->token.val == ',' && next_token(s))
            return -1;
    }
    while (s->token.val == '@') {
        if (ts_skip_param_decorators(s))
            return -1;
    }
    if (ts_param_modifiers(s) < 0)
        return -1;
    if (s->token.val == '{' || s->token.val == '[') {
        if (ts_skip_bracketed(s))
            return -1;
    } else if (s->token.val != ')' && next_token(s)) {
        return -1;
    }
    if (s->token.val == '?' && next_token(s))
        return -1;
    if (s->token.val != ':')
        return 0;
    if (ts_meta_annotation(s, t, flags))
        return -1;
    t->typed = true;
    return 1;
}

static void ts_meta_key(JSParseState *s, const char *key)
{
    JSAtom a = JS_NewAtom(s->ctx, key);
    emit_op(s, OP_push_atom_value);
    emit_atom(s, a);
    JS_FreeAtom(s->ctx, a);
}

/* The other accessor of the same name, or -1 */
static int ts_meta_pair(TSLegacy *lg, int member, int sub)
{
    TSLegacyMember *m = &lg->members[member];
    int i;
    for (i = 1; i < lg->count; i++) {
        TSLegacyMember *o = &lg->members[i];
        if (o->sub == sub && o->is_static == m->is_static && o->key == m->key && m->key != JS_ATOM_NULL &&
            o->key_is_number == m->key_is_number && (!m->key_is_number || o->number_key == m->number_key))
            return i;
    }
    return -1;
}

/* -> [key, value, key, value...] */
static __exception int ts_legacy_emit_metadata(JSParseState *s, TSLegacy *lg, int member)
{
    TSLegacyMember *m = &lg->members[member];
    int flags = s->ts_loose_nulls ? TSM_LOOSE : 0, count = 0, setter, getter;

    TSMeta t = { 0 };

    if (member == 0) {
        if (lg->has_ctor) {
            ts_meta_key(s, "design:paramtypes");
            if (js_parse_seek_token(s, &lg->ctor_sig) || ts_meta_params(s, flags))
                return -1;
            count += 2;
        }
    } else if (m->sub == TS_SUB_FIELD) {
        ts_meta_key(s, "design:type");
        if (js_parse_seek_token(s, &m->sig))
            return -1;
        if ((s->token.val == '?' || s->token.val == '!') && next_token(s))
            return -1;
        if (ts_meta_annotation(s, &t, flags))
            return -1;
        ts_meta_emit(s, &t, false);
        ts_meta_free(s->ctx, &t);
        count += 2;
    } else if (m->sub == TS_SUB_METHOD) {
        ts_meta_key(s, "design:type");
        ts_emit_get_var(s, JS_ATOM_Function);
        ts_meta_key(s, "design:paramtypes");
        if (js_parse_seek_token(s, &m->sig) || ts_meta_to_params(s) || ts_meta_params(s, flags))
            return -1;
        ts_meta_key(s, "design:returntype");
        if (s->token.val == ':') {
            JSParsePos pos;
            bool predicate = false, asserts = false;
            if (next_token(s))
                return -1;
            /* `x is T`, `asserts x` */
            js_parse_get_pos(s, &pos);
            if (ts_is_word(s, "asserts") && peek_token(s, false) != '.' && peek_token(s, false) != '<' &&
                peek_token(s, false) != '[' && peek_token(s, false) != '|' && peek_token(s, false) != '&') {
                asserts = true;
            } else if (token_is_ident(s->token.val) || s->token.val == TOK_THIS) {
                if (next_token(s))
                    return -1;
                predicate = ts_is_word(s, "is");
                if (js_parse_seek_token(s, &pos))
                    return -1;
            }
            if (asserts) {
                emit_op(s, OP_undefined);
            } else if (predicate) {
                ts_emit_get_var(s, JS_ATOM_Boolean);
            } else {
                if (ts_meta_type(s, &t, flags))
                    return -1;
                ts_meta_emit(s, &t, false);
                ts_meta_free(s->ctx, &t);
            }
        } else if (m->is_async) {
            ts_emit_get_var(s, JS_ATOM_Promise);
        } else {
            emit_op(s, OP_undefined);
        }
        count += 6;
    } else {
        /* an accessor: the type of the setter's parameter, or of the getter */
        setter = m->sub == TS_SUB_SETTER ? member : ts_meta_pair(lg, member, TS_SUB_SETTER);
        getter = m->sub == TS_SUB_GETTER ? member : ts_meta_pair(lg, member, TS_SUB_GETTER);
        ts_meta_key(s, "design:type");
        t.kind = TSM_OBJECT;
        if (setter >= 0 && ts_meta_setter_type(s, &lg->members[setter], &t, flags) < 0)
            return -1;
        if (t.kind == TSM_OBJECT && !t.n && !t.typed && getter >= 0) {
            if (js_parse_seek_token(s, &lg->members[getter].sig) || ts_meta_to_params(s))
                return -1;
            if (s->token.val == '(' && ts_skip_bracketed(s))
                return -1;
            if (s->token.val == ':' && ts_meta_annotation(s, &t, flags))
                return -1;
        }
        ts_meta_emit(s, &t, false);
        ts_meta_free(s->ctx, &t);
        ts_meta_key(s, "design:paramtypes");
        if (setter >= 0) {
            if (js_parse_seek_token(s, &lg->members[setter].sig) || ts_meta_to_params(s) || ts_meta_params(s, flags))
                return -1;
        } else {
            emit_op(s, OP_array_from);
            emit_u16(s, 0);
        }
        count += 4;
    }
    emit_op(s, OP_array_from);
    emit_u16(s, count);
    return 0;
}

/* -> decorate(decorators, parameters, metadata, target, key, kind) */
static __exception int ts_legacy_emit_member(JSParseState *s, TSLegacy *lg, int member)
{
    TSLegacyMember *m = &lg->members[member];
    int i, k, count = 0, *params = NULL, n_params = 0, size = 0;

    emit_op(s, OP_special_object);
    emit_u8(s, OP_SPECIAL_OBJECT_TS_DECORATE);
    for (i = 0; i < lg->run_count; i++) {
        TSLegacyRun *r = &lg->runs[i];
        if (r->member != member)
            continue;
        if (js_parse_seek_token(s, &r->pos))
            goto fail;
        while (s->token.val == '@') {
            if (next_token(s))
                goto fail;
            s->ts_decorator_expr = true;
            if (js_parse_left_hand_side_expr(s))
                goto fail;
            if (js_resize_array(s->ctx, (void **)&params, sizeof(*params), &size, n_params + 1))
                goto fail;
            params[n_params++] = r->param;
            if (++count > 65535) {
                js_parse_error(s, "too many decorators");
                goto fail;
            }
        }
    }
    emit_op(s, OP_array_from);
    emit_u16(s, count);
    for (k = 0; k < n_params; k++)
        ts_emit_i32(s, params[k]);
    emit_op(s, OP_array_from);
    emit_u16(s, n_params);
    js_free(s->ctx, params);
    params = NULL;
    if (s->ts_decorator_metadata) {
        if (ts_legacy_emit_metadata(s, lg, member))
            goto fail;
    } else {
        emit_op(s, OP_array_from);
        emit_u16(s, 0);
    }
    ts_emit_get_var(s, lg->class_var);
    if (m->kind == TS_LEGACY_CLASS) {
        emit_op(s, OP_undefined);
    } else {
        if (!m->is_static) {
            emit_op(s, OP_get_field);
            emit_atom(s, JS_ATOM_prototype);
        }
        if (m->key == JS_ATOM_NULL) {
            ts_emit_get_var(s, m->key_var);
        } else if (m->key_is_number) {
            if (emit_push_const(s, js_number(m->number_key), 0))
                goto fail;
        } else {
            JSValue str = JS_AtomToString(s->ctx, m->key);
            int ret;
            if (JS_IsException(str))
                goto fail;
            ret = emit_push_const(s, str, 1);
            JS_FreeValue(s->ctx, str);
            if (ret)
                goto fail;
        }
    }
    ts_emit_i32(s, m->kind);
    emit_op(s, OP_call);
    emit_u16(s, 6);
    return 0;
fail:
    js_free(s->ctx, params);
    return -1;
}

/* class -> class, or the class that the decorators of the class gave */
static __exception int ts_legacy_emit(JSParseState *s, TSLegacy *lg)
{
    JSParsePos here;
    TSErased *saved = NULL;
    int saved_count = s->ts_erased_count, i, pass, ret = -1;

    if (lg->run_count == 0)
        return 0;
    lg->class_var = JS_NewAtom(s->ctx, "<legacy class>");
    if (lg->class_var == JS_ATOM_NULL || define_var(s, lg->fd, lg->class_var, JS_VAR_DEF_CONST) < 0)
        return -1;
    emit_op(s, OP_dup);
    ts_emit_put_var_init(s, lg->class_var);
    /* seeking back takes the erased pieces after the decorators: they are put back */
    if (saved_count) {
        saved = js_malloc(s->ctx, sizeof(*saved) * saved_count);
        if (!saved)
            return -1;
        memcpy(saved, s->ts_erased, sizeof(*saved) * saved_count);
    }
    js_parse_get_pos(s, &here);
    for (pass = 0; pass < 2; pass++) {
        for (i = 1; i < lg->count; i++) {
            if (lg->members[i].is_static != pass || !ts_legacy_has_runs(lg, i))
                continue;
            if (ts_legacy_emit_member(s, lg, i))
                goto done;
            emit_op(s, OP_drop);
        }
    }
    if (ts_legacy_has_runs(lg, 0)) {
        if (ts_legacy_emit_member(s, lg, 0))
            goto done;
        emit_op(s, OP_nip);
    }
    if (js_parse_seek_token(s, &here))
        goto done;
    ret = 0;
done:
    if (saved) {
        if (ret == 0 && s->ts_erased_size >= saved_count) {
            memcpy(s->ts_erased, saved, sizeof(*saved) * saved_count);
            s->ts_erased_count = saved_count;
        }
        js_free(s->ctx, saved);
    } else if (ret == 0) {
        s->ts_erased_count = 0;
    }
    return ret;
}
