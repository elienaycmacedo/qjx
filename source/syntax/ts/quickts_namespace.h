/*
 * quickts: namespaces that declare values, declaration merging and
 * `import x = A.B`.
 *
 *     namespace N { export let n = 1; const k = 2; export function f() {} }
 *
 * becomes
 *
 *     var N = {};
 *     (function () { let k; this.n = 1; k = 2; function f() {} this.f = f; })
 *         .call(N);
 *
 * An exported variable has no binding of its own: `n` inside the body is
 * `N.n`, for reads, writes and calls, in this block and in every other block
 * of the same namespace. The parser only records the exported names; the
 * scope resolver turns a reference that reaches the body function without
 * finding a local declaration into a property access (ts_ns_resolve). The
 * object itself lives in a hidden variable of the body function.
 *
 * Functions, classes, enums and nested namespaces are declared locally and
 * copied to the object, as tsc does.
 *
 * Included from core/compiler/literals.c, a part of tuxpo.c.
 */

static __exception int js_define_var(JSParseState *s, JSAtom name, int tok);
static __exception int js_parse_var(JSParseState *s, int parse_flags, int tok,
                                    bool export_flag);
static __exception int js_parse_source_element(JSParseState *s);
static __exception int js_parse_class(JSParseState *s, bool is_class_expr,
                                      JSParseExportEnum export_flag);
static JSFunctionDef *js_new_function_def(JSContext *ctx, JSFunctionDef *parent,
                                          bool is_eval, bool is_func_expr,
                                          const char *filename,
                                          int line_num, int col_num);
static void emit_return(JSParseState *s, bool hasval);
static inline void capture_var(JSFunctionDef *s, JSVarDef *vd);
static int get_closure_var(JSContext *ctx, JSFunctionDef *s,
                           JSFunctionDef *fd, JSClosureTypeEnum closure_type,
                           int var_idx, JSAtom var_name,
                           bool is_const, bool is_lexical,
                           JSVarKindEnum var_kind);
static int ts_try_enum(JSParseState *s, bool export_flag);
static __exception int ts_parse_class_decorators(JSParseState *s);
static void ts_emit_get_var(JSParseState *s, JSAtom name);
static void ts_emit_put_var_init(JSParseState *s, JSAtom name);
static JSExportEntry *find_export_entry(JSContext *ctx, const JSModuleDef *m,
                                        JSAtom export_name);
static void js_free_function_def(JSContext *ctx, JSFunctionDef *fd);
static void free_bytecode_atoms(JSRuntime *rt, const uint8_t *bc_buf,
                                int bc_len, bool use_short_opcodes);

static JSGlobalVar *find_global_var(JSFunctionDef *fd, JSAtom name);
static int find_var(JSContext *ctx, JSFunctionDef *fd, JSAtom name);

/* What a symbol records. A name can have one of each. */
typedef enum {
    TS_SYM_CLASS,       /* a class declaration, it can be merged into */
    TS_SYM_ENUM,        /* names: the members */
    TS_SYM_NAMESPACE,   /* names: the exported values, of all the blocks */
    TS_SYM_EXPORT_CONST, /* owner: the namespace; an `export const` */
    TS_SYM_EXPORT_VAR,  /* `export var` in this block of a namespace */
    TS_SYM_EXPORT_LET,  /* `export let` or `export const`, idem */
    TS_SYM_TYPE_NS,     /* a namespace that declares only types: erased */
    TS_SYM_TYPE,        /* an interface or a type alias */
    TS_SYM_DECLARED,    /* `declare var x`: a value for tsc, though none exists */
} TSSymbolKind;

struct TSEnumConst {
    JSAtom key;
    JSValue value;      /* a number or a string */
};

/* The symbols and the aliases of a file hang from its top level function. */
struct TSSymbol {
    struct TSSymbol *next;
    void *owner;        /* the function, or the namespace that exports it */
    int scope_level;    /* in the function, -1 for an exported name */
    JSAtom name;
    TSSymbolKind kind;
    JSAtom *names;
    int count;
    int size;
    TSEnumConst *consts;    /* an enum: the members with a known value */
    int const_count;
    int const_size;
};

/* `import x = A.B`: dropped when `x` is only used as a type */
struct TSAlias {
    struct TSAlias *next;
    JSFunctionDef *fd;
    JSAtom name;
    int scope_level;
    int start, end;     /* its code, in fd->byte_code */
    bool used;
    bool dropped;       /* a declaration of the same name came later */
    bool require;       /* `import x = require("m")`, which makes a module of the file for tsc */
};

static JSFunctionDef *ts_root(JSFunctionDef *fd)
{
    while (fd->parent)
        fd = fd->parent;
    return fd;
}

static void ts_free_symbols(JSContext *ctx, JSFunctionDef *fd)
{
    TSSymbol *sym;
    TSAlias *al;
    int i;

    JS_FreeAtom(ctx, fd->ts_self);
    fd->ts_self = JS_ATOM_NULL;
    while ((sym = fd->ts_symbols) != NULL) {
        fd->ts_symbols = sym->next;
        for (i = 0; i < sym->count; i++)
            JS_FreeAtom(ctx, sym->names[i]);
        js_free(ctx, sym->names);
        for (i = 0; i < sym->const_count; i++) {
            JS_FreeAtom(ctx, sym->consts[i].key);
            JS_FreeValue(ctx, sym->consts[i].value);
        }
        js_free(ctx, sym->consts);
        JS_FreeAtom(ctx, sym->name);
        js_free(ctx, sym);
    }
    while ((al = fd->ts_aliases) != NULL) {
        fd->ts_aliases = al->next;
        JS_FreeAtom(ctx, al->name);
        js_free(ctx, al);
    }
}

static TSSymbol *ts_find_symbol(JSParseState *s, void *owner, int scope_level,
                                JSAtom name, TSSymbolKind kind)
{
    TSSymbol *sym;

    for (sym = ts_root(s->cur_func)->ts_symbols; sym; sym = sym->next) {
        if (sym->owner == owner && sym->scope_level == scope_level &&
            sym->name == name && sym->kind == kind)
            return sym;
    }
    return NULL;
}

static TSSymbol *ts_get_symbol(JSParseState *s, void *owner, int scope_level,
                               JSAtom name, TSSymbolKind kind)
{
    JSFunctionDef *root = ts_root(s->cur_func);
    TSSymbol *sym = ts_find_symbol(s, owner, scope_level, name, kind);

    if (sym)
        return sym;
    sym = js_mallocz(s->ctx, sizeof(*sym));
    if (!sym)
        return NULL;
    sym->owner = owner;
    sym->scope_level = scope_level;
    sym->name = JS_DupAtom(s->ctx, name);
    sym->kind = kind;
    sym->next = root->ts_symbols;
    root->ts_symbols = sym;
    return sym;
}

static bool ts_symbol_has(const TSSymbol *sym, JSAtom name)
{
    int i;

    for (i = 0; i < sym->count; i++) {
        if (sym->names[i] == name)
            return true;
    }
    return false;
}

static __exception int ts_symbol_add(JSContext *ctx, TSSymbol *sym, JSAtom name)
{
    if (ts_symbol_has(sym, name))
        return 0;
    if (js_resize_array(ctx, (void **)&sym->names, sizeof(sym->names[0]),
                        &sym->size, sym->count + 1))
        return -1;
    sym->names[sym->count++] = JS_DupAtom(ctx, name);
    return 0;
}

/* A namespace that declares only types was erased: an alias of it, or of a
   name inside it, is a type too (see ts_parse_import_equals). */
static __exception int ts_note_type_ns(JSParseState *s, JSAtom name)
{
    JSFunctionDef *fd = s->cur_func;

    return ts_get_symbol(s, fd, fd->scope_level, name, TS_SYM_TYPE_NS) ? 0 : -1;
}

/* An interface or a type alias: `export default Foo` and `export = Foo` are
   erased for it */
static __exception int ts_note_type_name(JSParseState *s, JSAtom name)
{
    JSFunctionDef *fd = s->cur_func;

    return ts_get_symbol(s, fd, fd->scope_level, name, TS_SYM_TYPE) ? 0 : -1;
}

static __exception int ts_note_declared_value(JSParseState *s, JSAtom name)
{
    JSFunctionDef *fd = s->cur_func;

    return ts_get_symbol(s, fd, fd->scope_level, name, TS_SYM_DECLARED) ? 0 : -1;
}

static bool ts_is_type_sym(JSParseState *s, JSAtom name, bool any_type);

/* Whether `name`, where the parser is, is a namespace that was erased for
   declaring only types, and no value of the same name hides it. */
static bool ts_is_type_ns(JSParseState *s, JSAtom name)
{
    return ts_is_type_sym(s, name, false);
}

/* Idem, or an interface or a type alias, and no value of that name is declared */
static bool ts_is_type_name(JSParseState *s, JSAtom name)
{
    TSSymbol *sym;

    for (sym = ts_root(s->cur_func)->ts_symbols; sym; sym = sym->next)
        if (sym->kind == TS_SYM_DECLARED && sym->name == name)
            return false;
    return ts_is_type_sym(s, name, true);
}

static bool ts_is_type_sym(JSParseState *s, JSAtom name, bool any_type)
{
    JSFunctionDef *cur = s->cur_func, *fd;
    TSSymbol *sym;

    for (sym = ts_root(cur)->ts_symbols; sym; sym = sym->next) {
        if (!(sym->kind == TS_SYM_TYPE_NS || (any_type && sym->kind == TS_SYM_TYPE)) || sym->name != name)
            continue;
        for (fd = cur; fd && fd != sym->owner; fd = fd->parent) {
            if (find_var(s->ctx, fd, name) >= 0)
                break;          /* a value of that name, nearer */
        }
        if (fd != sym->owner)
            continue;
        if (fd == cur && sym->scope_level != fd->scope_level &&
            !is_child_scope(s->ctx, fd, sym->scope_level, fd->scope_level))
            continue;
        return true;
    }
    return false;
}

/* Whether `name` is already declared in the current scope of the parser, by
   a variable, a function, a class or a parameter. */
static bool ts_declared_here(JSParseState *s, JSAtom name)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    int idx = find_lexical_decl(ctx, fd, name, fd->scope_first, true);

    if (idx >= GLOBAL_VAR_OFFSET)
        return true;
    if (idx >= 0 && fd->vars[idx].scope_level == fd->scope_level)
        return true;
    if (fd->scope_level == fd->body_scope) {
        if (find_var(ctx, fd, name) >= 0)
            return true;
        if (fd->is_global_var && find_global_var(fd, name))
            return true;
    }
    return false;
}

/* A declaration of `name` in the current scope comes after `import name =
   A.B`. tsc only allows that when the alias is a type, so the alias goes: its
   variable loses its name and its code is erased (ts_elide_aliases). */
static void ts_drop_alias(JSParseState *s, JSAtom name)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    TSAlias *al;
    int i;

    for (al = ts_root(fd)->ts_aliases; al; al = al->next) {
        if (al->fd != fd || al->name != name || al->dropped ||
            al->scope_level != fd->scope_level)
            continue;
        for (i = 0; i < fd->var_count; i++) {
            JSVarDef *vd = &fd->vars[i];
            if (vd->var_name == name && vd->scope_level == al->scope_level) {
                JS_FreeAtom(ctx, vd->var_name);
                vd->var_name = JS_ATOM_empty_string;
                break;
            }
        }
        /* at the top level of a module or a script, a global variable */
        for (i = 0; i < fd->global_var_count; i++) {
            JSGlobalVar *hf = &fd->global_vars[i];
            if (hf->var_name == name && hf->scope_level == al->scope_level) {
                JS_FreeAtom(ctx, hf->var_name);
                hf->var_name = JS_ATOM_empty_string;
                break;
            }
        }
        al->dropped = true;
    }
}

/* `name` is declared in the body of a namespace, without `export` */
static __exception int ts_ns_check_local_export(JSParseState *s, JSFunctionDef *fd,
                                                JSAtom name, bool lexical)
{
    if (ts_find_symbol(s, fd, 0, name, TS_SYM_EXPORT_LET) ||
        (lexical && ts_find_symbol(s, fd, 0, name, TS_SYM_EXPORT_VAR)))
        return js_parse_error_prev_atom(s, "\"%s\" has already been declared", name);
    return 0;
}

static __exception int ts_ns_check_local(JSParseState *s, JSFunctionDef *fd,
                                         JSAtom name, bool lexical)
{
    if (s->ts_ns_decl == fd || fd->scope_level != fd->body_scope)
        return 0;
    return ts_ns_check_local_export(s, fd, name, lexical);
}

/* `export let name`, or var or const, in the body of a namespace */
static __exception int ts_ns_define(JSParseState *s, JSFunctionDef *fd, JSAtom name)
{
    bool lexical = s->ts_ns_tok != TOK_VAR;
    int i;

    if (ts_ns_check_local_export(s, fd, name, lexical))
        return -1;
    for (i = 0; i < fd->var_count; i++) {
        const JSVarDef *vd = &fd->vars[i];
        if (vd->var_name == name &&
            (vd->scope_level == fd->body_scope || (lexical && vd->scope_level == 0)))
            return js_parse_error_prev_atom(s, "\"%s\" has already been declared", name);
    }
    if (!ts_get_symbol(s, fd, 0, name, lexical ? TS_SYM_EXPORT_LET : TS_SYM_EXPORT_VAR))
        return -1;
    if (s->ts_ns_tok == TOK_CONST &&
        !ts_get_symbol(s, fd->ts_ns, 0, name, TS_SYM_EXPORT_CONST))
        return -1;
    return ts_symbol_add(s->ctx, fd->ts_ns, name);
}

/* TRUE at the level where a namespace can be declared: the file itself or
   the body of another namespace. */
static bool ts_at_namespace_level(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;
    return fd->scope_level == fd->body_scope && (!fd->parent || fd->ts_ns);
}

/* TRUE if `f()` may turn out to be `N.f()`, a call with a receiver. */
static bool ts_in_namespace(const JSFunctionDef *fd)
{
    for (; fd; fd = fd->parent) {
        if (fd->ts_ns)
            return true;
    }
    return false;
}

static bool ts_at_hoist_level(JSParseState *s);
static __exception int ts_add_move(JSParseState *s, int start);

/* Record a class declaration, for a later `namespace` of the same name. */
static __exception int ts_note_class(JSParseState *s, JSAtom name)
{
    JSFunctionDef *fd = s->cur_func;

    if (!s->ts || !ts_at_namespace_level(s))
        return 0;
    return ts_get_symbol(s, fd, fd->scope_level, name, TS_SYM_CLASS) ? 0 : -1;
}

/* push the object of the namespace whose body is being parsed */
static void ts_emit_ns_object(JSParseState *s)
{
    emit_op(s, OP_get_loc);
    emit_u16(s, s->cur_func->ts_ns_var_idx);
}

/* `N.name = name` for a local declaration of the body */
static __exception int ts_emit_ns_export(JSParseState *s, JSAtom name)
{
    if (ts_symbol_add(s->ctx, s->cur_func->ts_ns, name))
        return -1;
    ts_emit_ns_object(s);
    ts_emit_get_var(s, name);
    emit_op(s, OP_put_field);
    emit_atom(s, name);
    return 0;
}

/* Declare the binding of an enum or a namespace and give it an object,
   unless an earlier declaration it merges with already did. Returns the
   symbol that collects its names. */
static TSSymbol *ts_open_decl(JSParseState *s, JSAtom name, TSSymbolKind kind,
                              bool export_flag)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    TSSymbol *ns = ts_at_namespace_level(s) ? fd->ts_ns : NULL;
    TSSymbol *sym;
    int level = fd->scope_level, idx;
    bool exists;

    exists = ts_find_symbol(s, fd, level, name, TS_SYM_ENUM) ||
             ts_find_symbol(s, fd, level, name, TS_SYM_NAMESPACE);
    if (!exists && kind == TS_SYM_NAMESPACE) {
        JSGlobalVar *hf = fd->is_global_var ? find_global_var(fd, name) : NULL;
        exists = ts_find_symbol(s, fd, level, name, TS_SYM_CLASS) ||
                 (hf && hf->cpool_idx >= 0);
        if (!exists && !fd->is_global_var) {
            idx = find_var(ctx, fd, name);
            exists = idx >= 0 && !(idx & ARGUMENT_VAR_OFFSET) &&
                     fd->vars[idx].func_pool_idx >= 0;
        }
    }
    sym = ts_get_symbol(s, fd, level, name, kind);
    if (!sym)
        return NULL;

    if (!exists) {
        bool is_var = (kind == TS_SYM_NAMESPACE && !fd->ts_ns);

        if (js_define_var(s, name, is_var ? TOK_VAR : TOK_LET))
            return NULL;
        if (!is_var && ts_at_hoist_level(s)) {
            int start = fd->byte_code.size;
            emit_op(s, OP_undefined);
            emit_op(s, OP_scope_put_var_init);
            emit_atom(s, name);
            emit_u16(s, fd->scope_level);
            if (ts_add_move(s, start))
                return NULL;
        }
        if (ns && export_flag) {
            /* an earlier block of the namespace may have created it */
            int label;
            ts_emit_ns_object(s);
            emit_op(s, OP_get_field);
            emit_atom(s, name);
            emit_op(s, OP_dup);
            emit_op(s, OP_is_undefined_or_null);
            label = emit_goto(s, OP_if_false, -1);
            emit_op(s, OP_drop);
            emit_op(s, OP_object);
            emit_label(s, label);
        } else {
            emit_op(s, OP_object);
        }
        emit_op(s, is_var ? OP_scope_put_var : OP_scope_put_var_init);
        emit_atom(s, name);
        emit_u16(s, fd->scope_level);
    }
    if (export_flag && ns) {
        if (ts_emit_ns_export(s, name))
            return NULL;
        /* the names are shared with the other blocks of the namespace */
        sym = ts_get_symbol(s, ns, -1, name, kind);
    } else if (export_flag && fd->module) {
        if (!find_export_entry(ctx, fd->module, name) &&
            !add_export_entry(s, fd->module, name, name, JS_EXPORT_TYPE_LOCAL))
            return NULL;
    }
    return sym;
}

static __exception int ts_parse_import_equals(JSParseState *s, bool export_flag);

/* The name a function or class declaration will bind; the current token is
   `async`, `function` or `class` and stays there. */
static JSAtom ts_peek_decl_name(JSParseState *s)
{
    JSParsePos pos;
    JSAtom name = JS_ATOM_NULL;

    js_parse_get_pos(s, &pos);
    if (s->token.val == TOK_IDENT && next_token(s))     /* `async` */
        return JS_ATOM_NULL;
    if (next_token(s))
        return JS_ATOM_NULL;
    if (s->token.val == '*' && next_token(s))
        return JS_ATOM_NULL;
    if (s->token.val == TOK_IDENT)
        name = JS_DupAtom(s->ctx, s->token.u.ident.atom);
    else
        js_parse_error(s, "declaration name expected");
    if (js_parse_seek_token(s, &pos)) {
        JS_FreeAtom(s->ctx, name);
        return JS_ATOM_NULL;
    }
    return name;
}

/* `export ...` in the body of a namespace; the current token is `export` */
static __exception int ts_parse_namespace_export(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;
    JSAtom name;
    int r, tok;

    if (next_token(s))
        return -1;
    r = ts_try_type_decl(s, true);
    if (r == 0)
        r = ts_try_enum(s, true);
    if (r == 0)
        r = ts_try_type_only_clause(s, true);
    if (r != 0)
        return r < 0 ? -1 : 0;
    if (ts_try_abstract_class(s) < 0)
        return -1;

    if (s->token.val == '@' && ts_parse_class_decorators(s))
        return -1;
    tok = s->token.val;
    if (token_is_pseudo_keyword(s, JS_ATOM_let))    /* in sloppy mode */
        tok = TOK_LET;
    switch (tok) {
    case TOK_IMPORT:
        if (next_token(s))
            return -1;
        return ts_parse_import_equals(s, true);
    case TOK_VAR:
    case TOK_LET:
    case TOK_CONST:
        if (next_token(s))
            return -1;
        /* js_define_var() records the names instead of declaring them */
        s->ts_ns_decl = fd;
        s->ts_ns_tok = tok;
        r = js_parse_var(s, PF_IN_ACCEPTED, tok == TOK_VAR ? TOK_LET : tok, false);
        s->ts_ns_decl = NULL;
        if (r)
            return -1;
        return js_parse_expect_semi(s);
    default:
        if (tok != TOK_CLASS && tok != TOK_FUNCTION &&
            !(token_is_pseudo_keyword(s, JS_ATOM_async) &&
              peek_token(s, true) == TOK_FUNCTION))
            return js_parse_error(s, "invalid export in a namespace");
        name = ts_peek_decl_name(s);
        if (name == JS_ATOM_NULL)
            return -1;
        if (tok == TOK_CLASS)
            r = js_parse_class(s, false, JS_PARSE_EXPORT_NONE);
        else
            r = js_parse_source_element(s);
        if (!r)
            r = ts_emit_ns_export(s, name);
        JS_FreeAtom(s->ctx, name);
        return r;
    }
}

/* The current token is the name in `namespace a.b.c { ... }`; the inner
   names are exported from the outer ones. */
static __exception int ts_parse_namespace(JSParseState *s, bool export_flag)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd;
    TSSymbol *sym;
    JSAtom name, hidden;
    int idx;
    BlockEnv using_be;
    bool has_using = false;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        (void)JS_ThrowStackOverflow(ctx);
        return -1;
    }
    if (s->token.val != TOK_IDENT || s->token.u.ident.is_reserved)
        return js_parse_error(s, "namespace name expected");
    name = JS_DupAtom(ctx, s->token.u.ident.atom);
    if (next_token(s))
        goto fail;
    sym = ts_open_decl(s, name, TS_SYM_NAMESPACE, export_flag);
    if (!sym)
        goto fail;

    fd = js_new_function_def(ctx, s->cur_func, false, true, s->filename,
                             s->token.line_num, s->token.col_num);
    if (!fd)
        goto fail;
    s->cur_func = fd;
    fd->has_simple_parameter_list = true;
    fd->has_this_binding = true;
    fd->func_kind = JS_FUNC_NORMAL;
    /* like a static block: no `return`, `await` or `arguments` */
    fd->func_type = JS_PARSE_FUNC_CLASS_STATIC_INIT;
    fd->in_function_body = true;
    fd->ts_ns = sym;

    hidden = JS_NewAtom(ctx, "<namespace>");
    if (hidden == JS_ATOM_NULL)
        goto fail_body;
    idx = add_var(ctx, fd, hidden);
    JS_FreeAtom(ctx, hidden);
    if (idx < 0)
        goto fail_body;
    fd->ts_ns_var_idx = idx;
    emit_op(s, OP_scope_get_var);
    emit_atom(s, JS_ATOM_this);
    emit_u16(s, 0);
    emit_op(s, OP_put_loc);
    emit_u16(s, idx);
    if (push_scope(s) < 0)
        goto fail_body;
    fd->body_scope = fd->scope_level;

    if (s->token.val == '.') {
        if (next_token(s) || ts_parse_namespace(s, true))
            goto fail_body;
    } else {
        if (js_parse_expect(s, '{'))
            goto fail_body;
        while (s->token.val != '}') {
            int r;
            if (s->token.val == '@' && ts_parse_class_decorators(s))
                goto fail_body;
            if (s->token.val == TOK_EXPORT) {
                r = ts_parse_namespace_export(s);
            } else if (s->token.val == TOK_IMPORT &&
                       peek_token(s, false) != '(' && peek_token(s, false) != '.') {
                r = next_token(s) || ts_parse_import_equals(s, false);
            } else if (s->token.val == TOK_CLASS) {
                r = js_parse_class(s, false, JS_PARSE_EXPORT_NONE);
            } else {
                r = js_parse_source_element(s);
            }
            if (r)
                goto fail_body;
            if (!has_using && fd->scopes[fd->body_scope].has_using) {
                has_using = true;
                push_break_entry(fd, &using_be, JS_ATOM_NULL, -1, -1, 1);
                using_be.has_using = true;
                using_be.using_scope_level = fd->body_scope;
            }
        }
        if (next_token(s))
            goto fail_body;
    }
    if (has_using) {
        pop_break_entry(fd);
        if (js_is_live_code(s)) {
            emit_op(s, OP_drop);                /* the catch offset */
            emit_op(s, OP_using_dispose_init);
            emit_op(s, OP_dispose_scope);
            emit_u16(s, fd->body_scope);
            emit_op(s, OP_using_dispose_end);
            emit_return(s, false);
        }
        emit_label(s, fd->scopes[fd->body_scope].using_label_catch);
        emit_op(s, OP_dispose_scope);
        emit_u16(s, fd->body_scope);
        emit_op(s, OP_throw);
        emit_label(s, fd->scopes[fd->body_scope].using_label_end);
    } else if (js_is_live_code(s)) {
        emit_return(s, false);
    }

    s->cur_func = fd->parent;
    reparse_ident_token(s);
    idx = cpool_add(s, JS_NULL);
    if (idx < 0)
        goto fail;
    fd->parent_cpool_idx = idx;
    ts_emit_get_var(s, name);
    emit_op(s, OP_fclosure);
    emit_u32(s, idx);
    emit_op(s, OP_call_method);
    emit_u16(s, 0);
    emit_op(s, OP_drop);
    JS_FreeAtom(ctx, name);
    return 0;

 fail_body:
    s->cur_func = fd->parent;
    js_free_function_def(ctx, fd);
 fail:
    JS_FreeAtom(ctx, name);
    return -1;
}

/* Whether `import` is followed by `x =`, the current token being `import`.
   The position does not change. */
static bool ts_import_equals_ahead(JSParseState *s)
{
    JSParsePos pos;
    bool r = false;

    js_parse_get_pos(s, &pos);
    if (next_token(s) == 0 && s->token.val == TOK_IDENT &&
        !s->token.u.ident.is_reserved)
        r = peek_token(s, false) == '=';
    if (js_parse_seek_token(s, &pos))
        return false;
    return r;
}

/* `import x = A.B.C;`, the current token being `x` */
static __exception int ts_parse_import_equals(JSParseState *s, bool export_flag)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func, *root = ts_root(fd);
    bool ns_export = export_flag && fd->ts_ns;
    JSAtom name;
    TSAlias *al;
    bool require;
    int start;

    /* `export import type x = require("x")` */
    if (export_flag && ts_is_word(s, "type") && peek_token(s, false) != '=') {
        if (next_token(s))
            return -1;
        if (s->token.val != TOK_IDENT)
            return js_parse_error(s, "identifier expected");
        if (next_token(s) || js_parse_expect(s, '=') || ts_skip_type(s))
            return -1;
        if (s->token.val == '(' && ts_skip_bracketed(s))
            return -1;
        return js_parse_expect_semi(s);
    }
    if (s->token.val != TOK_IDENT || s->token.u.ident.is_reserved)
        return js_parse_error(s, "identifier expected");
    /* `import exports = N.c` at the top of a file: a name of its own, not the
       one of CommonJS, so the file is not read as CommonJS */
    if (s->cjs && !fd->parent && !fd->ts_ns &&
        (ts_is_word(s, "exports") || ts_is_word(s, "require") || ts_is_word(s, "module") ||
         ts_is_word(s, "__filename") || ts_is_word(s, "__dirname"))) {
        s->esm = true;
        return js_parse_error(s, "import and export need an ES module");
    }
    name = JS_DupAtom(ctx, s->token.u.ident.atom);
    if (next_token(s) || js_parse_expect(s, '='))
        goto fail;
    require = ts_is_word(s, "require") && peek_token(s, false) == '(';
    /* An alias of a namespace that declares only types is a type, and so is
       one whose name is already taken: tsc allows that only for a type. tsc
       emits nothing for either. */
    if (!require && s->token.val == TOK_IDENT &&
        (ts_is_type_ns(s, s->token.u.ident.atom) ||
         (!ns_export && !export_flag && ts_declared_here(s, name)) ||
         (ns_export && ts_symbol_has(fd->ts_ns, name)))) {
        for (;;) {
            if (next_token(s))
                goto fail;
            if (s->token.val != '.')
                break;
            if (next_token(s))
                goto fail;
            if (!token_is_ident(s->token.val)) {
                js_parse_error(s, "identifier expected");
                goto fail;
            }
        }
        if (!ns_export && ts_note_type_ns(s, name))
            goto fail;
        JS_FreeAtom(ctx, name);
        return js_parse_expect_semi(s);
    }
    if (ns_export) {
        if (ts_symbol_add(ctx, fd->ts_ns, name))
            goto fail;
    } else if (js_define_var(s, name, TOK_CONST)) {
        goto fail;
    }
    start = fd->byte_code.size;
    if (s->token.val != TOK_IDENT) {
        js_parse_error(s, "identifier expected");
        goto fail;
    }
    ts_emit_get_var(s, s->token.u.ident.atom);
    if (next_token(s))
        goto fail;
    if (require) {
        if (next_token(s))
            goto fail;
        if (s->token.val != TOK_STRING) {
            js_parse_error(s, "string expected");
            goto fail;
        }
        if (js_parse_assign_expr(s) || js_parse_expect(s, ')'))
            goto fail;
        emit_op(s, OP_call);
        emit_u16(s, 1);
    }
    while (!require && s->token.val == '.') {
        if (next_token(s))
            goto fail;
        if (!token_is_ident(s->token.val)) {
            js_parse_error(s, "identifier expected");
            goto fail;
        }
        emit_op(s, OP_get_field);
        emit_atom(s, s->token.u.ident.atom);
        if (next_token(s))
            goto fail;
    }
    ts_emit_put_var_init(s, name);
    if (export_flag && !ns_export) {
        if (!fd->module) {
            js_parse_error(s, "export outside of a module");
            goto fail;
        }
        if (!add_export_entry(s, fd->module, name, name, JS_EXPORT_TYPE_LOCAL))
            goto fail;
    }
    if (!export_flag) {
        al = js_mallocz(ctx, sizeof(*al));
        if (!al)
            goto fail;
        al->fd = fd;
        al->name = JS_DupAtom(ctx, name);
        al->scope_level = fd->scope_level;
        al->require = require;
        al->start = start;
        al->end = fd->byte_code.size;
        al->next = root->ts_aliases;
        root->ts_aliases = al;
    }
    JS_FreeAtom(ctx, name);
    return js_parse_expect_semi(s);

 fail:
    JS_FreeAtom(ctx, name);
    return -1;
}

/* Mark the aliases that `fd` and its children refer to by name, other than
   from the code of an alias that is itself unused. */
static bool ts_mark_aliases(JSFunctionDef *fd, TSAlias *list)
{
    const uint8_t *buf = fd->byte_code.buf;
    int pos = 0, size = fd->byte_code.size;
    struct list_head *el;
    bool changed = false;
    TSAlias *al;
    JSAtom atom;

    while (pos < size) {
        int op = buf[pos];
        if (op == OP_scope_get_var || op == OP_scope_get_var_undef ||
            op == OP_scope_get_ref || op == OP_scope_make_ref) {
            for (al = list; al; al = al->next) {
                if (al->fd == fd && !al->used && pos >= al->start && pos < al->end)
                    break;
            }
            if (!al) {
                atom = get_u32(buf + pos + 1);
                for (al = list; al; al = al->next) {
                    if (!al->used && al->name == atom)
                        al->used = changed = true;
                }
            }
        }
        pos += opcode_info[op].size;
    }
    list_for_each(el, &fd->child_list)
        changed |= ts_mark_aliases(list_entry(el, JSFunctionDef, link), list);
    return changed;
}

/* Erase the `import x = A.B` that are not used as a value: A.B may well be
   a type, and then there is nothing to read at run time. Matching by name is
   enough; a shadowed name only keeps the alias. */
static void ts_elide_aliases(JSContext *ctx, JSFunctionDef *fd)
{
    TSAlias *al, *list = fd->ts_aliases;
    int i;

    if (!list)
        return;
    for (al = list; al; al = al->next) {
        /* at the top of a script, the alias is a global variable that other
           scripts may read: tsc keeps it */
        if (!fd->module && al->fd == fd && al->scope_level == fd->body_scope && !al->require)
            al->used = true;
        for (i = 0; fd->module && i < fd->module->export_entries_count; i++) {
            JSExportEntry *me = &fd->module->export_entries[i];
            if (me->export_type == JS_EXPORT_TYPE_LOCAL && me->local_name == al->name)
                al->used = true;
        }
    }
    while (ts_mark_aliases(fd, list))
        continue;
    for (al = list; al; al = al->next) {
        uint8_t *buf = al->fd->byte_code.buf;
        if (al->used && !al->dropped)
            continue;
        free_bytecode_atoms(ctx->rt, buf + al->start, al->end - al->start, false);
        memset(buf + al->start, OP_nop, al->end - al->start);
    }
}

/* Scope resolution: `name` was not found among the variables of `fd`. If
   `fd` is the body of a namespace that exports it, emit the access to the
   property and return true. `s` is the function that has the reference. */
static bool ts_ns_resolve(JSContext *ctx, JSFunctionDef *s, JSFunctionDef *fd,
                          JSAtom name, int op, DynBuf *bc, uint8_t *bc_buf,
                          LabelSlot *ls)
{
    int idx, pos;

    if (!fd->ts_ns || !ts_symbol_has(fd->ts_ns, name))
        return false;
    if (op == OP_scope_delete_var) {
        dbuf_putc(bc, OP_push_false);
        return true;
    }
    if (op == OP_scope_put_var || op == OP_scope_make_ref) {
        const TSSymbol *sym = ts_root(fd)->ts_symbols;
        while (sym && !(sym->owner == fd->ts_ns && sym->name == name &&
                        sym->kind == TS_SYM_EXPORT_CONST))
            sym = sym->next;
        if (sym && !s->has_compile_error) {
            JS_ThrowSyntaxErrorAtom(ctx, "Cannot assign to \"%s\" because it is a constant", name);
            s->has_compile_error = true;
        }
    }
    idx = fd->ts_ns_var_idx;
    if (s == fd) {
        dbuf_putc(bc, OP_get_loc);
    } else {
        capture_var(fd, &fd->vars[idx]);
        idx = get_closure_var(ctx, s, fd, JS_CLOSURE_LOCAL, idx,
                              fd->vars[idx].var_name, false, false,
                              JS_VAR_NORMAL);
        if (idx < 0)        /* the error is pending in s */
            return true;
        dbuf_putc(bc, OP_get_var_ref);
    }
    dbuf_put_u16(bc, idx);
    switch (op) {
    case OP_scope_get_var:
    case OP_scope_get_var_undef:
        dbuf_putc(bc, OP_get_field);
        break;
    case OP_scope_get_ref:      /* `f()` is `N.f()` */
        dbuf_putc(bc, OP_get_field2);
        break;
    case OP_scope_put_var:
    case OP_scope_put_var_init:
        dbuf_putc(bc, OP_swap);
        dbuf_putc(bc, OP_put_field);
        break;
    case OP_scope_make_ref:
        /* The reference is the object and the name. In strict mode
           OP_put_ref_value refuses to create a property, but `export let x;`
           does not create it either: write it as an element. */
        pos = ls->pos;
        if (bc_buf[pos] != OP_put_ref_value)
            pos++;
        if (bc_buf[pos] == OP_put_ref_value)
            bc_buf[pos] = OP_put_array_el;
        dbuf_putc(bc, OP_push_atom_value);
        break;
    default:
        abort();
    }
    dbuf_put_u32(bc, JS_DupAtom(ctx, name));
    return true;
}
