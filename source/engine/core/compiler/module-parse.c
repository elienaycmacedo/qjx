/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
#ifndef QJS_DISABLE_PARSER

/* Parse 'with { key: "value", ... }' clause for import attributes.
   *pattributes is set to JS_UNDEFINED if no 'with' clause or to an object
   containing the attributes as key/value pairs. */
static __exception int js_parse_with_clause(JSParseState *s, JSValue *pattributes)
{
    JSContext *ctx = s->ctx;
    JSAtom key;
    int ret;

    *pattributes = JS_UNDEFINED;
    if (s->token.val != TOK_WITH)
        return 0; /* no 'with' clause */

    if (next_token(s))
        return -1;
    if (js_parse_expect(s, '{'))
        return -1;
    while (s->token.val != '}') {
        if (s->token.val == TOK_STRING) {
            key = JS_ValueToAtom(ctx, s->token.u.str.str);
            if (key == JS_ATOM_NULL)
                return -1;
        } else {
            if (!token_is_ident(s->token.val)) {
                js_parse_error_expected(s, "identifier");
                return -1;
            }
            key = JS_DupAtom(ctx, s->token.u.ident.atom);
        }
        if (next_token(s)) {
            JS_FreeAtom(ctx, key);
            return -1;
        }
        if (js_parse_expect(s, ':')) {
            JS_FreeAtom(ctx, key);
            return -1;
        }
        if (s->token.val != TOK_STRING) {
            js_parse_error_expected(s, "string");
            JS_FreeAtom(ctx, key);
            return -1;
        }
        if (JS_IsUndefined(*pattributes)) {
            JSValue attributes = JS_NewObjectProto(ctx, JS_NULL);
            if (JS_IsException(attributes)) {
                JS_FreeAtom(ctx, key);
                return -1;
            }
            *pattributes = attributes;
        }
        /* check for duplicate keys */
        ret = JS_HasProperty(ctx, *pattributes, key);
        if (ret != 0) {
            if (ret < 0) {
                JS_FreeAtom(ctx, key);
                return -1;
            } else {
                js_parse_error(s, "duplicate with key");
                JS_FreeAtom(ctx, key);
                return -1;
            }
        }
        ret = JS_DefinePropertyValue(ctx, *pattributes, key,
                                     js_dup(s->token.u.str.str), JS_PROP_C_W_E);
        if (ret < 0) {
            JS_FreeAtom(ctx, key);
            return -1;
        }
        JS_FreeAtom(ctx, key);
        if (next_token(s))
            return -1;
        if (s->token.val != '}') {
            if (js_parse_expect(s, ','))
                return -1;
        }
    }
    /* check attributes validity if checker function provided; in TypeScript
       only for the imports that stay (ts_elide_imports) */
    if (!JS_IsUndefined(*pattributes) && !s->ts &&
        ctx->rt->module_check_attrs &&
        ctx->rt->module_check_attrs(ctx, ctx->rt->module_loader_opaque, *pattributes) < 0) {
        return -1;
    }
    return js_parse_expect(s, '}');
}

/* return the module index in m->req_module_entries[] or < 0 if error */
static __exception int js_parse_from_clause(JSParseState *s, JSModuleDef *m,
                                            JSImportPhaseEnum phase)
{
    JSAtom module_name;
    JSValue attributes;
    int idx;

    if (!token_is_pseudo_keyword(s, JS_ATOM_from)) {
        js_parse_error_expected(s, "\"from\"");
        return -1;
    }
    if (next_token(s))
        return -1;
    if (s->token.val != TOK_STRING) {
        js_parse_error_expected(s, "string");
        return -1;
    }
    module_name = JS_ValueToAtom(s->ctx, s->token.u.str.str);
    if (module_name == JS_ATOM_NULL)
        return -1;
    if (next_token(s)) {
        JS_FreeAtom(s->ctx, module_name);
        return -1;
    }

    if (js_parse_with_clause(s, &attributes)) {
        JS_FreeValue(s->ctx, attributes);
        JS_FreeAtom(s->ctx, module_name);
        return -1;
    }
    idx = add_req_module_entry(s->ctx, m, module_name, attributes, phase);
    JS_FreeValue(s->ctx, attributes);
    JS_FreeAtom(s->ctx, module_name);
    return idx;
}

static bool has_unmatched_surrogate(const uint16_t *s, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (is_lo_surrogate(s[i]))
            return true;
        if (!is_hi_surrogate(s[i]))
            continue;
        if (++i == n)
            return true;
        if (!is_lo_surrogate(s[i]))
            return true;
    }
    return false;
}

static JSAtom js_parse_module_export_name(JSParseState *s)   /* string literal as ModuleExportName */
{
    JSString *p = JS_VALUE_GET_STRING(s->token.u.str.str);
    if (p->is_wide_char && has_unmatched_surrogate(str16(p), p->len)) {
        js_parse_error(s, "illegal export name");
        return JS_ATOM_NULL;
    }
    return JS_ValueToAtom(s->ctx, s->token.u.str.str);
}

static __exception int js_parse_export(JSParseState *s)
{
    JSContext *ctx = s->ctx;
    JSModuleDef *m = s->cur_func->module;
    JSAtom local_name, export_name;
    int first_export, idx, i, tok;
    JSExportEntry *me;

    if (next_token(s))
        return -1;

    if (s->ts) {
        int r = ts_try_type_decl(s, true);
        if (r < 0)
            return -1;
        if (r > 0)
            return 0;
        r = ts_try_enum(s, true);
        if (r < 0)
            return -1;
        if (r > 0)
            return 0;
        if (ts_try_abstract_class(s) < 0)
            return -1;
        r = ts_try_type_only_clause(s, true);
        if (r < 0)
            return -1;
        if (r > 0)
            return 0;
        if (s->token.val == TOK_IMPORT) {
            if (next_token(s))
                return -1;
            return ts_parse_import_equals(s, true);
        }
    }

    if (s->token.val == '@') {
        if (s->ts_class_decorated || s->ts_legacy_class)
            return js_parse_error(s, "decorators go before or after 'export', not both");
        if (ts_parse_class_decorators(s))
            return -1;
    }
    tok = s->token.val;
    if (tok == TOK_CLASS) {
        return js_parse_class(s, false, JS_PARSE_EXPORT_NAMED);
    } else if (tok == TOK_FUNCTION ||
               (token_is_pseudo_keyword(s, JS_ATOM_async) &&
                peek_token(s, true) == TOK_FUNCTION)) {
        return js_parse_function_decl2(s, JS_PARSE_FUNC_STATEMENT,
                                       JS_FUNC_NORMAL, JS_ATOM_NULL,
                                       s->token.ptr,
                                       s->token.line_num,
                                       s->token.col_num,
                                       JS_PARSE_EXPORT_NAMED, NULL);
    }

    if (next_token(s))
        return -1;

    switch(tok) {
    case '{':
        first_export = m->export_entries_count;
        bool has_string_binding = false;
        bool type_only = false; /* only `type X` specifiers */
        while (s->token.val != '}') {
            if (s->ts) {
                int r = ts_try_type_specifier(s, true, &has_string_binding);
                if (r < 0)
                    return -1;
                if (r > 0) {
                    type_only = true;
                    if (s->token.val == ',') {
                        if (next_token(s))
                            return -1;
                    } else if (s->token.val != '}') {
                        return js_parse_error_expected(s, "\"}\"");
                    }
                    continue;
                }
            }
            if (token_is_ident(s->token.val)) {
                local_name = JS_DupAtom(ctx, s->token.u.ident.atom);
            } else if (s->token.val == TOK_STRING) {
                local_name = js_parse_module_export_name(s);
                if (local_name == JS_ATOM_NULL)
                    return -1;
                has_string_binding = true;
            } else {
                return js_parse_error_expected(s, "identifier");
            }
            export_name = JS_ATOM_NULL;
            if (next_token(s))
                goto fail;
            if (token_is_pseudo_keyword(s, JS_ATOM_as)) {
                if (next_token(s))
                    goto fail;
                if (token_is_ident(s->token.val)) {
                    export_name = JS_DupAtom(ctx, s->token.u.ident.atom);
                } else if (s->token.val == TOK_STRING) {
                    export_name = js_parse_module_export_name(s);
                    if (export_name == JS_ATOM_NULL) {
                        return -1;
                    }
                } else {
                    js_parse_error_expected(s, "identifier");
                    goto fail;
                }
                if (next_token(s)) {
                fail:
                    JS_FreeAtom(ctx, local_name);
                fail1:
                    JS_FreeAtom(ctx, export_name);
                    return -1;
                }
            } else {
                export_name = JS_DupAtom(ctx, local_name);
            }
            me = add_export_entry(s, m, local_name, export_name,
                                  JS_EXPORT_TYPE_LOCAL);
            JS_FreeAtom(ctx, local_name);
            JS_FreeAtom(ctx, export_name);
            if (!me)
                return -1;
            if (s->token.val != ',')
                break;
            if (next_token(s))
                return -1;
        }
        if (js_parse_expect(s, '}'))
            return -1;
        if (token_is_pseudo_keyword(s, JS_ATOM_from)) {
            idx = js_parse_from_clause(s, m, JS_IMPORT_PHASE_EVALUATION);
            if (idx < 0)
                return -1;
            for(i = first_export; i < m->export_entries_count; i++) {
                me = &m->export_entries[i];
                me->export_type = JS_EXPORT_TYPE_INDIRECT;
                me->u.req_module_idx = idx;
            }
            if (!type_only || first_export < m->export_entries_count)
                m->req_module_entries[idx].ts_needed = true;
        } else if (has_string_binding) {
            // Without 'from' clause, string literals cannot be used as local binding names
            return js_parse_error(s, "string export name only allowed with 'from' clause");
        }
        break;
    case '*':
        if (token_is_pseudo_keyword(s, JS_ATOM_as)) {
            /* export ns from */
            if (next_token(s))
                return -1;
            if (token_is_ident(s->token.val)) {
                export_name = JS_DupAtom(ctx, s->token.u.ident.atom);
            } else if (s->token.val == TOK_STRING) {
                export_name = js_parse_module_export_name(s);
                if (export_name == JS_ATOM_NULL) {
                    return -1;
                }
            } else {
                return js_parse_error_expected(s, "identifier");
            }
            if (next_token(s))
                goto fail1;
            idx = js_parse_from_clause(s, m, JS_IMPORT_PHASE_EVALUATION);
            if (idx < 0)
                goto fail1;
            me = add_export_entry(s, m, JS_ATOM_NAMESPACE, export_name,
                                  JS_EXPORT_TYPE_INDIRECT);
            JS_FreeAtom(ctx, export_name);
            if (!me)
                return -1;
            me->u.req_module_idx = idx;
            m->req_module_entries[idx].ts_needed = true;
        } else {
            idx = js_parse_from_clause(s, m, JS_IMPORT_PHASE_EVALUATION);
            if (idx < 0)
                return -1;
            if (add_star_export_entry(ctx, m, idx) < 0)
                return -1;
            m->req_module_entries[idx].ts_needed = true;
        }
        break;
    case TOK_DEFAULT:
        if (s->ts && (s->token.val == TOK_INTERFACE || ts_is_word(s, "interface"))) {
            int r = ts_try_type_decl(s, false);
            if (r != 0)
                return r < 0 ? -1 : 0;
        }
        /* `export default N`, N a namespace erased for declaring only
           types: tsc emits nothing */
        if (s->ts && s->token.val == TOK_IDENT &&
            ts_is_type_name(s, s->token.u.ident.atom)) {
            JSParsePos pos;
            js_parse_get_pos(s, &pos);
            if (next_token(s))
                return -1;
            if (s->token.val == ';' || s->token.val == '}' ||
                s->token.val == TOK_EOF || s->got_lf)
                return js_parse_expect_semi(s);
            if (js_parse_seek_token(s, &pos))
                return -1;
        }
        if (ts_try_abstract_class(s) < 0)
            return -1;
        if (s->token.val == '@' && ts_parse_class_decorators(s))
            return -1;
        if (s->token.val == TOK_CLASS) {
            return js_parse_class(s, false, JS_PARSE_EXPORT_DEFAULT);
        } else if (s->token.val == TOK_FUNCTION ||
                   (token_is_pseudo_keyword(s, JS_ATOM_async) &&
                    peek_token(s, true) == TOK_FUNCTION)) {
            return js_parse_function_decl2(s, JS_PARSE_FUNC_STATEMENT,
                                           JS_FUNC_NORMAL, JS_ATOM_NULL,
                                           s->token.ptr,
                                           s->token.line_num,
                                           s->token.col_num,
                                           JS_PARSE_EXPORT_DEFAULT, NULL);
        } else {
            if (js_parse_assign_expr(s))
                return -1;
        }
        /* set the name of anonymous functions */
        set_object_name(s, JS_ATOM_default);

        /* store the value in the _default_ global variable and export
           it */
        local_name = JS_ATOM__default_;
        if (define_var(s, s->cur_func, local_name, JS_VAR_DEF_LET) < 0)
            return -1;
        emit_op(s, OP_scope_put_var_init);
        emit_atom(s, local_name);
        emit_u16(s, 0);

        if (!add_export_entry(s, m, local_name, JS_ATOM_default,
                              JS_EXPORT_TYPE_LOCAL))
            return -1;
        break;
    case TOK_VAR:
    case TOK_LET:
    case TOK_CONST:
    case TOK_USING:
        return js_parse_var(s, PF_IN_ACCEPTED, tok, /*export_flag*/true);
    default:
        return js_parse_error_unexpected(s);
    }
    return js_parse_expect_semi(s);
}

static int add_closure_var(JSContext *ctx, JSFunctionDef *s,
                           JSClosureTypeEnum closure_type,
                           int var_idx, JSAtom var_name,
                           bool is_const, bool is_lexical,
                           JSVarKindEnum var_kind);

static int add_import(JSParseState *s, JSModuleDef *m,
                      JSAtom local_name, JSAtom import_name)
{
    JSContext *ctx = s->ctx;
    int i, var_idx;
    JSImportEntry *mi;
    JSClosureTypeEnum closure_type;

    if (local_name == JS_ATOM_arguments || local_name == JS_ATOM_eval)
        return js_parse_error(s, "invalid import binding");

    if (local_name != JS_ATOM_default) {
        JSFunctionDef *fd = s->cur_func;
        for (i = 0; i < fd->closure_var_count; i++) {
            if (fd->closure_var[i].var_name == local_name)
                goto redeclared;
        }
        /* 'using' is a scoped variable; the others are global ones */
        for (i = 0; i < fd->var_count; i++) {
            if (fd->vars[i].var_name == local_name && fd->vars[i].is_lexical &&
                fd->vars[i].scope_level == fd->body_scope)
                goto declared;
        }
        if (find_global_var(fd, local_name)) {
        declared:
            /* TypeScript: the local declaration wins and the import, which
               tsc only allows when it is not a value, has no binding (as in
               ts_drop_shadowed_imports for a declaration after it) */
            if (s->ts)
                local_name = JS_ATOM_empty_string;
            else
        redeclared:
                return js_parse_error_prev_atom(s, "\"%s\" has already been declared", local_name);
        }
    }

    if (import_name == JS_ATOM_NAMESPACE)
        closure_type = JS_CLOSURE_MODULE_DECL;
    else
        closure_type = JS_CLOSURE_MODULE_IMPORT;
    var_idx = add_closure_var(ctx, s->cur_func, closure_type,
                              m->import_entries_count,
                              local_name, true, true, JS_VAR_NORMAL);
    if (var_idx < 0)
        return -1;
    if (js_resize_array(ctx, (void **)&m->import_entries,
                        sizeof(JSImportEntry),
                        &m->import_entries_size,
                        m->import_entries_count + 1))
        return -1;
    mi = &m->import_entries[m->import_entries_count++];
    mi->import_name = JS_DupAtom(ctx, import_name);
    mi->var_idx = var_idx;
    mi->ts_used = false;
    mi->ts_dead = false;
    return 0;
}

static __exception int js_parse_import(JSParseState *s)
{
    JSContext *ctx = s->ctx;
    JSModuleDef *m = s->cur_func->module;
    JSAtom local_name, import_name, module_name;
    int first_import, i, idx;
    bool has_names = false, has_string = false, source_phase = false;
    JSImportPhaseEnum phase = JS_IMPORT_PHASE_EVALUATION;

    if (next_token(s))
        return -1;

    if (s->ts) {
        int r = ts_try_type_only_clause(s, false);
        if (r < 0)
            return -1;
        if (r > 0) {
            s->esm_this = true;
            return 0;
        }
        if (s->token.val == TOK_IDENT && peek_token(s, false) == '=')
            return ts_parse_import_equals(s, false);
    }
    if (s->cjs) {
        if (s->cjs == TS_CJS_BODY)
            return ts_cjs_not_commonjs(s);
        s->esm_this = true;
        return ts_cjs_skip_import(s);
    }

    first_import = m->import_entries_count;
    if (s->token.val == TOK_STRING) {
        JSValue attributes;

        module_name = JS_ValueToAtom(ctx, s->token.u.str.str);
        if (module_name == JS_ATOM_NULL)
            return -1;
        if (next_token(s)) {
            JS_FreeAtom(ctx, module_name);
            return -1;
        }
        if (js_parse_with_clause(s, &attributes)) {
            JS_FreeValue(ctx, attributes);
            JS_FreeAtom(ctx, module_name);
            return -1;
        }
        idx = add_req_module_entry(ctx, m, module_name, attributes,
                                   JS_IMPORT_PHASE_EVALUATION);
        JS_FreeValue(ctx, attributes);
        JS_FreeAtom(ctx, module_name);
        if (idx < 0)
            return -1;
    } else {
        /* 'import defer * as ns from' */
        if (ts_is_word(s, "defer") && peek_token(s, false) == '*') {
            phase = JS_IMPORT_PHASE_DEFER;
            if (next_token(s))
                return -1;
        } else if (ts_is_word(s, "source")) {
            /* 'import source x from', but not 'import source from' */
            JSParsePos pos;
            js_parse_get_pos(s, &pos);
            if (next_token(s))
                return -1;
            if (s->token.val == TOK_IDENT) {
                source_phase = true;
                if (ts_is_word(s, "from")) {
                    JSParsePos from_pos;
                    js_parse_get_pos(s, &from_pos);
                    if (next_token(s))
                        return -1;
                    source_phase = ts_is_word(s, "from");
                    if (js_parse_seek_token(s, &from_pos))
                        return -1;
                }
            }
            if (source_phase)
                phase = JS_IMPORT_PHASE_SOURCE;
            else if (js_parse_seek_token(s, &pos))
                return -1;
        }
        if (s->token.val == TOK_IDENT) {
            if (s->token.u.ident.is_reserved) {
                return js_parse_error_reserved_identifier(s);
            }
            /* "default" import */
            has_names = true;
            local_name = JS_DupAtom(ctx, s->token.u.ident.atom);
            /* the module source is bound the way a namespace is */
            import_name = source_phase ? JS_ATOM_NAMESPACE : JS_ATOM_default;
            if (next_token(s))
                goto fail;
            if (add_import(s, m, local_name, import_name))
                goto fail;
            JS_FreeAtom(ctx, local_name);

            if (s->token.val != ',' || source_phase)
                goto end_import_clause;
            if (next_token(s))
                return -1;
        }

        if (s->token.val == '*') {
            /* name space import */
            has_names = true;
            if (next_token(s))
                return -1;
            if (!token_is_pseudo_keyword(s, JS_ATOM_as))
                return js_parse_error_expected(s, "\"as\"");
            if (next_token(s))
                return -1;
            if (!token_is_ident(s->token.val)) {
                js_parse_error_expected(s, "identifier");
                return -1;
            }
            local_name = JS_DupAtom(ctx, s->token.u.ident.atom);
            import_name = JS_ATOM_NAMESPACE;
            if (next_token(s))
                goto fail;
            if (add_import(s, m, local_name, import_name))
                goto fail;
            JS_FreeAtom(ctx, local_name);
        } else if (s->token.val == '{') {
            /* `import {} from "m"`: tsc erases it, as an import with nothing
               used, and does not load the module */
            if (s->ts)
                has_names = true;
            if (next_token(s))
                return -1;

            while (s->token.val != '}') {
                has_names = true;
                if (s->ts) {
                    int r = ts_try_type_specifier(s, false, &has_string);
                    if (r < 0)
                        return -1;
                    if (r > 0) {
                        if (s->token.val == ',') {
                            if (next_token(s))
                                return -1;
                        } else if (s->token.val != '}') {
                            return js_parse_error_expected(s, "\"}\"");
                        }
                        continue;
                    }
                }
                if (token_is_ident(s->token.val)) {
                    import_name = JS_DupAtom(ctx, s->token.u.ident.atom);
                } else if (s->token.val == TOK_STRING) {
                    import_name = js_parse_module_export_name(s);
                    if (import_name == JS_ATOM_NULL)
                        return -1;
                } else {
                    return js_parse_error_expected(s, "identifier");
                }
                local_name = JS_ATOM_NULL;
                if (next_token(s))
                    goto fail;
                if (token_is_pseudo_keyword(s, JS_ATOM_as)) {
                    if (next_token(s))
                        goto fail;
                    if (!token_is_ident(s->token.val)) {
                        js_parse_error_expected(s, "identifier");
                        goto fail;
                    }
                    local_name = JS_DupAtom(ctx, s->token.u.ident.atom);
                    if (next_token(s)) {
                    fail:
                        JS_FreeAtom(ctx, local_name);
                        JS_FreeAtom(ctx, import_name);
                        return -1;
                    }
                } else {
                    local_name = JS_DupAtom(ctx, import_name);
                }
                if (add_import(s, m, local_name, import_name))
                    goto fail;
                JS_FreeAtom(ctx, local_name);
                JS_FreeAtom(ctx, import_name);
                if (s->token.val != ',')
                    break;
                if (next_token(s))
                    return -1;
            }
            if (js_parse_expect(s, '}'))
                return -1;
        }
    end_import_clause:
        idx = js_parse_from_clause(s, m, phase);
        if (idx < 0)
            return -1;
    }
    for(i = first_import; i < m->import_entries_count; i++)
        m->import_entries[i].req_module_idx = idx;
    if (!has_names)
        m->req_module_entries[idx].ts_needed = true;

    return js_parse_expect_semi(s);
}

static __exception int js_parse_source_element(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;
    int tok;

    if (s->token.val == '@') {
        if (ts_parse_class_decorators(s))
            return -1;
        if (s->token.val == TOK_EXPORT && ts_cjs_root(s))
            return ts_cjs_not_commonjs(s);
        if (s->token.val == TOK_EXPORT && fd->module) {
            s->esm = true;
            if (js_parse_export(s))
                return -1;
            if (s->ts_class_decorated || s->ts_legacy_class)
                return js_parse_error(s, "a class is expected after a decorator");
            return 0;
        }
        if (s->token.val != TOK_CLASS)
            return js_parse_error(s, "a class is expected after a decorator");
        return js_parse_class(s, false, JS_PARSE_EXPORT_NONE);
    }
    if (s->token.val == TOK_FUNCTION ||
        (token_is_pseudo_keyword(s, JS_ATOM_async) &&
         peek_token(s, true) == TOK_FUNCTION)) {
        if (js_parse_function_decl(s, JS_PARSE_FUNC_STATEMENT,
                                   JS_FUNC_NORMAL, JS_ATOM_NULL,
                                   s->token.ptr,
                                   s->token.line_num,
                                   s->token.col_num))
            return -1;
    } else if (s->token.val == TOK_EXPORT && s->ts && !fd->parent &&
               (s->cjs || fd->module) && peek_token(s, false) == '=') {
        if (ts_parse_export_equals(s))
            return -1;
    } else if (s->token.val == TOK_EXPORT && ts_cjs_root(s)) {
        return ts_cjs_not_commonjs(s);
    } else if (s->token.val == TOK_EXPORT && fd->module) {
        s->esm = true;
        if (js_parse_export(s))
            return -1;
    } else if (s->ts && !fd->module && s->token.val == TOK_IMPORT &&
               ts_import_equals_ahead(s)) {
        /* `import x = A.B` in a TypeScript script */
        if (next_token(s) || ts_parse_import_equals(s, false))
            return -1;
    } else if (s->token.val == TOK_IMPORT && (fd->module || ts_cjs_root(s)) &&
               ((tok = peek_token(s, false)) != '(' && tok != '.'))  {
        /* the peek_token is needed to avoid confusion with ImportCall
           (dynamic import) or import.meta */
        if (js_parse_import(s))
            return -1;
    } else {
        if (js_parse_statement_or_decl(s, DECL_MASK_ALL))
            return -1;
    }
    return 0;
}

/* `filename` may be pure ASCII or UTF-8 encoded */
static JSFunctionDef *js_new_function_def(JSContext *ctx,
                                          JSFunctionDef *parent,
                                          bool is_eval,
                                          bool is_func_expr,
                                          const char *filename,
                                          int line_num,
                                          int col_num)
{
    JSFunctionDef *fd;

    fd = js_mallocz(ctx, sizeof(*fd));
    if (!fd)
        return NULL;

    fd->ctx = ctx;
    init_list_head(&fd->child_list);

    /* insert in parent list */
    fd->parent = parent;
    fd->parent_cpool_idx = -1;
    if (parent) {
        list_add_tail(&fd->link, &parent->child_list);
        fd->is_strict_mode = parent->is_strict_mode;
        fd->parent_scope_level = parent->scope_level;
    }

    fd->is_eval = is_eval;
    fd->is_func_expr = is_func_expr;
    js_dbuf_init(ctx, &fd->byte_code);
    fd->last_opcode_pos = -1;
    fd->func_name = JS_ATOM_NULL;
    fd->var_object_idx = -1;
    fd->arg_var_object_idx = -1;
    fd->arguments_var_idx = -1;
    fd->arguments_arg_idx = -1;
    fd->func_var_idx = -1;
    fd->eval_ret_idx = -1;
    fd->this_var_idx = -1;
    fd->new_target_var_idx = -1;
    fd->this_active_func_var_idx = -1;
    fd->home_object_var_idx = -1;

    /* XXX: should distinguish arg, var and var object and body scopes */
    fd->scopes = fd->def_scope_array;
    fd->scope_size = countof(fd->def_scope_array);
    fd->scope_count = 1;
    fd->scopes[0].first = -1;
    fd->scopes[0].parent = -1;
    fd->scopes[0].has_using = 0;
    fd->scopes[0].is_await_using = 0;
    fd->scopes[0].using_label_catch = -1;
    fd->scopes[0].using_label_end = -1;
    fd->scope_level = 0;  /* 0: var/arg scope */
    fd->scope_first = -1;
    fd->body_scope = -1;

    fd->filename = JS_NewAtom(ctx, filename);
    fd->line_num = line_num;
    fd->start_line_num = line_num;
    fd->start_col_num = col_num;
    fd->col_num = col_num;

    js_dbuf_init(ctx, &fd->pc2line);
    //fd->pc2line_last_line_num = line_num;
    //fd->pc2line_last_pc = 0;

    return fd;
}

#endif // QJS_DISABLE_PARSER

static void free_bytecode_atoms(JSRuntime *rt,
                                const uint8_t *bc_buf, int bc_len,
                                bool use_short_opcodes)
{
    int pos, len, op;
    JSAtom atom;
    const JSOpCode *oi;

    pos = 0;
    while (pos < bc_len) {
        op = bc_buf[pos];
        if (use_short_opcodes)
            oi = &short_opcode_info(op);
        else
            oi = &opcode_info[op];

        len = oi->size;
        switch(oi->fmt) {
        case OP_FMT_atom:
        case OP_FMT_atom_u8:
        case OP_FMT_atom_u16:
        case OP_FMT_atom_label_u8:
        case OP_FMT_atom_label_u16:
            if ((pos + 1 + 4) > bc_len)
                break; /* may happen if there is not enough memory when emiting bytecode */
            atom = get_u32(bc_buf + pos + 1);
            JS_FreeAtomRT(rt, atom);
            break;
        default:
            break;
        }
        pos += len;
    }
}

#ifndef QJS_DISABLE_PARSER

static void js_free_function_def(JSContext *ctx, JSFunctionDef *fd)
{
    int i;
    struct list_head *el, *el1;

    /* free the child functions */
    list_for_each_safe(el, el1, &fd->child_list) {
        JSFunctionDef *fd1;
        fd1 = list_entry(el, JSFunctionDef, link);
        js_free_function_def(ctx, fd1);
    }

    free_bytecode_atoms(ctx->rt, fd->byte_code.buf, fd->byte_code.size,
                        fd->use_short_opcodes);
    dbuf_free(&fd->byte_code);
    js_free_source_text(ctx->rt, fd->text);
    js_free(ctx, fd->jump_slots);
    js_free(ctx, fd->label_slots);
    for(i = 0; i < fd->ts_pprop_count; i++)
        JS_FreeAtom(ctx, fd->ts_pprops[i].name);
    js_free(ctx, fd->ts_pprops);
    ts_free_symbols(ctx, fd);
    js_free(ctx, fd->ts_moves);
    for(i = 0; i < TS_ESM_NAME_COUNT; i++) {
        JS_FreeAtom(ctx, fd->ts_esm_names[i][0]);
        JS_FreeAtom(ctx, fd->ts_esm_names[i][1]);
    }
    js_free(ctx, fd->source_loc_slots);

    for(i = 0; i < fd->cpool_count; i++) {
        JS_FreeValue(ctx, fd->cpool[i]);
    }
    js_free(ctx, fd->cpool);

    JS_FreeAtom(ctx, fd->func_name);

    for(i = 0; i < fd->var_count; i++) {
        JS_FreeAtom(ctx, fd->vars[i].var_name);
    }
    js_free(ctx, fd->vars);
    js_free(ctx, fd->vars_htab); // XXX can probably be freed earlier?
    for(i = 0; i < fd->arg_count; i++) {
        JS_FreeAtom(ctx, fd->args[i].var_name);
    }
    js_free(ctx, fd->args);

    for(i = 0; i < fd->global_var_count; i++) {
        JS_FreeAtom(ctx, fd->global_vars[i].var_name);
    }
    js_free(ctx, fd->global_vars);

    for(i = 0; i < fd->closure_var_count; i++) {
        JSClosureVar *cv = &fd->closure_var[i];
        JS_FreeAtom(ctx, cv->var_name);
    }
    js_free(ctx, fd->closure_var);

    if (fd->scopes != fd->def_scope_array)
        js_free(ctx, fd->scopes);

    JS_FreeAtom(ctx, fd->filename);
    dbuf_free(&fd->pc2line);

    js_free(ctx, fd->source);

    if (fd->parent) {
        /* remove in parent list */
        list_del(&fd->link);
    }
    js_free(ctx, fd);
}

#endif // QJS_DISABLE_PARSER

