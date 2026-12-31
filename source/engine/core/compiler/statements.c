/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
/* test if the current token is a label. Use simplistic look-ahead scanner */
static bool is_label(JSParseState *s)
{
    return (s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved &&
            peek_token(s, false) == ':');
}

/* test if the current token is a let keyword. Use simplistic look-ahead scanner */
static int is_let(JSParseState *s, int decl_mask)
{
    int res = false;

    if (token_is_pseudo_keyword(s, JS_ATOM_let)) {
        JSParsePos pos;
        js_parse_get_pos(s, &pos);
        for (;;) {
            if (next_token(s)) {
                res = -1;
                break;
            }
            if (s->token.val == '[') {
                /* let [ is a syntax restriction:
                   it never introduces an ExpressionStatement */
                res = true;
                break;
            }
            if (s->token.val == '{' ||
                (s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved) ||
                s->token.val == TOK_LET ||
                s->token.val == TOK_YIELD ||
                s->token.val == TOK_AWAIT) {
                /* Check for possible ASI if not scanning for Declaration */
                /* XXX: should also check that `{` introduces a BindingPattern,
                   but Firefox does not and rejects eval("let=1;let\n{if(1)2;}") */
                if (s->last_line_num == s->token.line_num || (decl_mask & DECL_MASK_OTHER)) {
                    res = true;
                    break;
                }
                break;
            }
            break;
        }
        if (js_parse_seek_token(s, &pos)) {
            res = -1;
        }
    }
    return res;
}

// 1 if `using` starts a using declaration, 0 if it's an identifier,
// -1 on error. `using of` is an identifier in a for-of head.
static int is_using(JSParseState *s, bool is_for_of)
{
    int res = false;
    if (token_is_pseudo_keyword(s, JS_ATOM_using)) {
        JSParsePos pos;
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        /* No line terminator allowed between `using` and the binding */
        if (s->last_line_num == s->token.line_num) {
            if (s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved) {
                if (!(is_for_of && s->token.u.ident.atom == JS_ATOM_of)) {
                    res = true;
                }
            }
        }
        if (js_parse_seek_token(s, &pos))
            res = -1;
    }
    return res;
}

/* XXX: handle IteratorClose when exiting the loop before the
   enumeration is done */
/* Annex B.3.2: a function declared in a block is also a 'var' of the function
   if replacing it with a 'var' would not be an error. It can only be known
   once the function is parsed. */
static bool js_annexb_allowed(JSContext *ctx, JSFunctionDef *fd, int var_idx)
{
    JSVarDef *vd = &fd->vars[var_idx], *vd1;
    JSAtom name = vd->var_name;
    int i;

    for (i = 0; i < fd->var_count; i++) {
        vd1 = &fd->vars[i];
        if (vd1->var_name != name)
            continue;
        if (vd1->scope_level == 0) {
            if (i < fd->param_var_count)
                return false;
        } else if (vd1->is_lexical && vd1->scope_level != vd->scope_level &&
                   is_child_scope(ctx, fd, vd->scope_level, vd1->scope_level)) {
            return false;
        }
    }
    if (find_arg(ctx, fd, name) >= 0)
        return false;
    if (fd->is_global_var) {
        for (i = 0; i < fd->global_var_count; i++) {
            if (fd->global_vars[i].var_name == name && fd->global_vars[i].is_lexical)
                return false;
        }
        for (i = 0; i < fd->closure_var_count; i++) {
            JSClosureVar *cv = &fd->closure_var[i];
            if (cv->var_name == JS_ATOM__var_ || cv->var_name == JS_ATOM__arg_var_)
                break;
            if (cv->var_name == name)
                return !cv->is_lexical && cv->var_kind != JS_VAR_CATCH;
        }
    }
    return true;
}

static int js_annexb_functions(JSContext *ctx, JSFunctionDef *fd)
{
    int i, count = fd->var_count;

    for (i = 0; i < count; i++) {
        JSAtom name = fd->vars[i].var_name;
        if (!fd->vars[i].annexb)
            continue;
        if (!js_annexb_allowed(ctx, fd, i)) {
            fd->vars[i].annexb = 1;
            continue;
        }
        fd->vars[i].annexb = 2;
        if (fd->is_global_var) {
            JSGlobalVar *hf = add_global_var(ctx, fd, name);
            if (!hf)
                return -1;
            hf->scope_level = 0;
        } else if (name == JS_ATOM_arguments && fd->has_arguments_binding) {
            if (add_arguments_var(ctx, fd) < 0)
                return -1;
        } else if (find_var(ctx, fd, name) < 0) {
            if (add_var(ctx, fd, name) < 0)
                return -1;
        }
    }
    return 0;
}

static __exception int js_parse_for_in_of(JSParseState *s, int label_name,
                                          bool is_async,
                                          int source_line_num,
                                          int source_col_num)
{
    int word_line_num, word_col_num, pattern_pos = -1;
    bool is_array_pattern = false;
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    JSAtom var_name;
    bool has_initializer, is_for_of, has_destructuring;
    int tok, tok1, opcode, scope, block_scope_level;
    int label_next, label_expr, label_cont, label_body, label_break;
    int pos_next, pos_expr;
    int closing_idx = -1, label_error = -1;
    BlockEnv break_entry;

    has_initializer = false;
    has_destructuring = false;
    is_for_of = false;
    block_scope_level = fd->scope_level;
    label_cont = new_label(s);
    label_body = new_label(s);
    label_break = new_label(s);
    label_next = new_label(s);

    /* create scope for the lexical variables declared in the enumeration
       expressions. XXX: Not completely correct because of weird capturing
       semantics in `for (i of o) a.push(function(){return i})` */
    push_scope(s);

    /* local for_in scope starts here so individual elements
       can be closed in statement. */
    push_break_entry(s->cur_func, &break_entry,
                     label_name, label_break, label_cont, 1);
    break_entry.scope_level = block_scope_level;

    label_expr = emit_goto(s, OP_goto, -1);

    pos_next = s->cur_func->byte_code.size;
    emit_label(s, label_next);

    tok = s->token.val;
    switch (is_let(s, DECL_MASK_OTHER)) {
    case true:
        tok = TOK_LET;
        break;
    case false:
        break;
    default:
        return -1;
    }
    bool is_await_using = false;
    const uint8_t *left_start;
    if (tok == TOK_AWAIT) {
        int u;
        // 'await' is also a token in the plain functions of a module and
        // in class static blocks, where there is nothing to await in
        if (!(s->cur_func->func_kind & JS_FUNC_ASYNC))
            return js_parse_error(s, "unexpected 'await' keyword");
        if (next_token(s))
            return -1;
        u = is_using(s, false);
        if (u < 0)
            return -1;
        if (!u)
            return js_parse_error(s, "'using' expected");
        tok = TOK_USING;
        is_await_using = true;
        s->cur_func->has_await = true;
    } else if (token_is_pseudo_keyword(s, JS_ATOM_using)) {
        int u = is_using(s, true);
        if (u < 0)
            return -1;
        if (u)
            tok = TOK_USING;
    }
    left_start = s->token.ptr;
    if (tok == TOK_VAR || tok == TOK_LET || tok == TOK_CONST || tok == TOK_USING) {
        if (next_token(s))
            return -1;
        left_start = s->token.ptr;

        if (!(s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved)) {
            if (s->token.val == '[' || s->token.val == '{') {
                is_array_pattern = s->token.val == '[';
                if (js_parse_destructuring_element(s, tok, false, true, -1, false, false) < 0)
                    return -1;
                pattern_pos = s->pattern_loc_pos;
                has_destructuring = true;
            } else {
                return js_parse_error(s, "variable name expected");
            }
            var_name = JS_ATOM_NULL;
        } else {
            bool init;
            var_name = JS_DupAtom(ctx, s->token.u.ident.atom);
            if (var_name == JS_ATOM_let &&
                (tok == TOK_LET || tok == TOK_CONST || tok == TOK_USING)) {
                JS_FreeAtom(s->ctx, var_name);
                return js_parse_error(s, "Cannot use \"let\" as an identifier here");
            }
            if (next_token(s) || ts_annotation(s)) {
                JS_FreeAtom(s->ctx, var_name);
                return -1;
            }
            if (js_define_var(s, var_name, tok)) {
                JS_FreeAtom(s->ctx, var_name);
                return -1;
            }
            if (tok == TOK_USING) {
                int mi = add_scope_var(ctx, fd, JS_ATOM__using_dispose_,
                                       JS_VAR_USING_METHOD);
                if (mi < 0) {
                    JS_FreeAtom(s->ctx, var_name);
                    return -1;
                }
                fd->vars[mi].is_lexical = 1;
                fd->vars[mi].is_const = 1;
                emit_op(s, OP_using_check);
                emit_u8(s, is_await_using);
                emit_op(s, OP_put_loc);
                emit_u16(s, mi);
            }
            init = (tok == TOK_CONST || tok == TOK_LET || tok == TOK_USING);
            emit_op(s, init ? OP_scope_put_var_init : OP_scope_put_var);
            emit_atom(s, var_name);
            emit_u16(s, fd->scope_level);
            if (tok == TOK_USING) {
                if (!fd->scopes[fd->scope_level].has_using) {
                    fd->scopes[fd->scope_level].has_using = 1;
                    fd->scopes[fd->scope_level].using_label_catch = new_label(s);
                    fd->scopes[fd->scope_level].using_label_end = new_label(s);
                }
                if (is_await_using)
                    fd->scopes[fd->scope_level].is_await_using = 1;
            }
        }
    } else if (!is_async && token_is_pseudo_keyword(s, JS_ATOM_async) && peek_token(s, false) == TOK_OF) {
        return js_parse_error(s, "'for of' expression cannot start with 'async'");
    } else {
        int skip_bits;
        if ((s->token.val == '[' || s->token.val == '{')
        &&  ((tok1 = js_parse_skip_parens_token(s, &skip_bits, false)) == TOK_IN || tok1 == TOK_OF)) {
            if (js_parse_destructuring_element(s, 0, false, true, skip_bits & SKIP_HAS_ELLIPSIS, true, false) < 0)
                return -1;
        } else {
            int lvalue_label;
            if (js_parse_left_hand_side_expr(s))
                return -1;
            if (get_lvalue(s, &opcode, &scope, &var_name, &lvalue_label,
                           NULL, false, TOK_FOR))
                return -1;
            put_lvalue(s, opcode, scope, var_name, lvalue_label,
                       PUT_LVALUE_NOKEEP_BOTTOM, false);
        }
        var_name = JS_ATOM_NULL;
    }
    emit_goto(s, OP_goto, label_body);

    pos_expr = s->cur_func->byte_code.size;
    emit_label(s, label_expr);
    if (s->token.val == '=') {
        /* XXX: potential scoping issue if inside `with` statement */
        has_initializer = true;
        /* parse and evaluate initializer prior to evaluating the
           object (only used with "for in" with a non lexical variable
           in non strict mode */
        if (next_token(s) || js_parse_assign_expr2(s, 0)) {
            JS_FreeAtom(ctx, var_name);
            return -1;
        }
        if (var_name != JS_ATOM_NULL) {
            set_object_name(s, var_name);
            emit_op(s, OP_scope_put_var);
            emit_atom(s, var_name);
            emit_u16(s, fd->scope_level);
        }
    }
    JS_FreeAtom(ctx, var_name);

    if (token_is_pseudo_keyword(s, JS_ATOM_of)) {
        is_for_of = true;
        if (has_initializer)
            goto initializer_error;
    } else if (s->token.val == TOK_IN) {
        if (is_async)
            return js_parse_error(s, "'for await' loop should be used with 'of'");
        if (tok == TOK_USING)
            return js_parse_error(s, "using declaration not allowed in for-in");
        if (has_initializer &&
            (tok != TOK_VAR || fd->is_strict_mode || has_destructuring)) {
        initializer_error:
            return js_parse_error(s, "a declaration in the head of a for-%s loop can't have an initializer",
                                  is_for_of ? "of" : "in");
        }
    } else {
        return js_parse_error(s, "expected 'of' or 'in' in for control expression");
    }
    get_last_word(s, &word_line_num, &word_col_num);
    if (pattern_pos >= 0) {
        if (is_array_pattern)
            set_source_loc(s, pattern_pos, source_line_num, source_col_num);
        else
            set_source_loc(s, pattern_pos, word_line_num, word_col_num);
    }
    if (next_token(s))
        return -1;
    if (is_for_of) {
        if (js_parse_assign_expr(s))
            return -1;
        expr_note(s, JS_NOTE_ITER, word_line_num, word_col_num, left_start, NULL, s->last_ptr);
    } else {
        if (js_parse_expr(s))
            return -1;
    }
    /* close the scope after having evaluated the expression so that
       the TDZ values are in the closures */
    close_scopes(s, s->cur_func->scope_level, block_scope_level);
    if (is_for_of) {
        /* set has_iterator after the iterable expression is parsed so
           that a yield in the expression does not try to close a
           not-yet-created iterator */
        break_entry.has_iterator = true;
        break_entry.is_async_iterator = is_async;
        break_entry.drop_count += 2;
        if (is_async) {
            emit_source_loc_at(s, word_line_num, word_col_num);
            emit_op(s, OP_for_await_of_start);
            /* an exception of the body must wait for return(): the catch
               offset is replaced by a real handler. The hidden variable is
               false while next() runs, its errors do not close the iterator */
            closing_idx = add_var(ctx, fd, JS_ATOM__ret_);
            if (closing_idx < 0)
                return -1;
            emit_op(s, OP_drop);
            label_error = emit_goto(s, OP_catch, -1);
        } else {
            emit_source_loc_at(s, word_line_num, word_col_num);
            emit_op(s, OP_for_of_start);
        }
        /* on stack: enum_rec */
    } else {
        emit_op(s, OP_for_in_start);
        /* on stack: enum_obj */
    }
    emit_goto(s, OP_goto, label_cont);

    if (js_parse_expect(s, ')'))
        return -1;

    {
        /* move the `next` code here */
        DynBuf *bc = &s->cur_func->byte_code;
        int chunk_size = pos_expr - pos_next;
        int offset = bc->size - pos_next;
        int i;
        if (dbuf_claim(bc, chunk_size))
            return -1;
        dbuf_put(bc, bc->buf + pos_next, chunk_size);
        memset(bc->buf + pos_next, OP_nop, chunk_size);
        /* `next` part ends with a goto */
        s->cur_func->last_opcode_pos = bc->size - 5;
        /* relocate labels */
        for (i = label_cont; i < s->cur_func->label_count; i++) {
            LabelSlot *ls = &s->cur_func->label_slots[i];
            if (ls->pos >= pos_next && ls->pos < pos_expr)
                ls->pos += offset;
        }
    }

    emit_label(s, label_body);
    {
        bool scope_has_using = fd->scopes[fd->scope_level].has_using;
        int using_scope_level = fd->scope_level;
        BlockEnv using_be;
        int had_using_be = 0;

        if (scope_has_using) {
            emit_goto(s, OP_catch, fd->scopes[using_scope_level].using_label_catch);
            push_break_entry(fd, &using_be, JS_ATOM_NULL, -1, -1, 1);
            using_be.has_using = true;
            using_be.using_scope_level = using_scope_level;
            had_using_be = 1;
        }

        if (js_parse_statement(s))
            return -1;

        if (had_using_be) {
            pop_break_entry(fd);
        }

        if (scope_has_using && js_is_live_code(s)) {
            emit_op(s, OP_drop);
            emit_op(s, OP_using_dispose_init);
            emit_op(s, OP_dispose_scope);
            emit_u16(s, using_scope_level);
            emit_op(s, OP_using_dispose_end);
            emit_goto(s, OP_goto,
                      fd->scopes[using_scope_level].using_label_end);
        }

        if (scope_has_using) {
            emit_label(s, fd->scopes[using_scope_level].using_label_catch);
            emit_op(s, OP_dispose_scope);
            emit_u16(s, using_scope_level);
            emit_op(s, OP_throw);

            emit_label(s, fd->scopes[using_scope_level].using_label_end);
        }
    }

    close_scopes(s, s->cur_func->scope_level, block_scope_level);

    emit_label(s, label_cont);
    if (is_for_of) {
        if (is_async) {
            /* call the next method */
            /* stack: iter_obj next catch_offset */
            emit_op(s, OP_push_false);
            emit_op(s, OP_put_loc);
            emit_u16(s, closing_idx);
            emit_op(s, OP_dup3);
            emit_op(s, OP_drop);
            emit_op(s, OP_call_method);
            emit_u16(s, 0);
            /* get the result of the promise */
            emit_op(s, OP_await);
            /* unwrap the value and done values */
            emit_op(s, OP_iterator_get_value_done);
            emit_op(s, OP_push_true);
            emit_op(s, OP_put_loc);
            emit_u16(s, closing_idx);
        } else {
            emit_op(s, OP_for_of_next);
            emit_u8(s, 0);
        }
    } else {
        emit_op(s, OP_for_in_next);
    }
    /* on stack: enum_rec / enum_obj value bool */
    emit_goto(s, OP_if_false, label_next);
    /* drop the undefined value from for_xx_next */
    emit_op(s, OP_drop);

    emit_label(s, label_break);
    if (is_for_of) {
        /* close and drop enum_rec */
        emit_source_loc_at(s, source_line_num, source_col_num);
        emit_iterator_close(s, is_async, false);
        if (is_async) {
            int label_end = emit_goto(s, OP_goto, -1);
            emit_label(s, label_error);
            emit_async_iterator_throw(s, closing_idx);
            emit_label(s, label_end);
        }
    } else {
        emit_op(s, OP_drop);
    }
    pop_break_entry(s->cur_func);
    pop_scope(s);
    return 0;
}

static void set_eval_ret_undefined(JSParseState *s)
{
    if (s->cur_func->eval_ret_idx >= 0) {
        emit_op(s, OP_undefined);
        emit_op(s, OP_put_loc);
        emit_u16(s, s->cur_func->eval_ret_idx);
    }
}

/* a function has its own block (Annex B.3.3) */
static __exception int js_parse_if_branch(JSParseState *s, int decl_mask)
{
    bool is_func = s->token.val == TOK_FUNCTION;

    if (is_func)
        push_scope(s);
    if (js_parse_statement_or_decl(s, decl_mask))
        return -1;
    if (is_func)
        pop_scope(s);
    return 0;
}

static __exception int js_parse_statement_or_decl(JSParseState *s,
                                                  int decl_mask)
{
    JSContext *ctx = s->ctx;
    JSAtom label_name;
    int tok;

    /* specific label handling */
    label_name = JS_ATOM_NULL;
    if (s->ts) {
        int r = ts_try_type_decl(s, false);
        if (r < 0)
            goto fail;
        if (r > 0)
            return 0;
        r = ts_try_enum(s, false);
        if (r < 0)
            goto fail;
        if (r > 0)
            return 0;
        if (ts_try_abstract_class(s) < 0)
            goto fail;
    }

    if (is_label(s)) {
        BlockEnv *be;

        label_name = JS_DupAtom(ctx, s->token.u.ident.atom);

        for (be = s->cur_func->top_break; be; be = be->prev) {
            if (be->label_name == label_name) {
                js_parse_error_atom_here(s, "Duplicate label \"%s\"", label_name);
                goto fail;
            }
        }

        if (next_token(s))
            goto fail;
        if (js_parse_expect(s, ':'))
            goto fail;
        if (s->token.val != TOK_FOR
        &&  s->token.val != TOK_DO
        &&  s->token.val != TOK_WHILE) {
            /* labelled regular statement */
            JSFunctionDef *fd = s->cur_func;
            int label_break, mask;
            BlockEnv break_entry;

            label_break = new_label(s);
            push_break_entry(fd, &break_entry, label_name, label_break, -1, 0);
            fd->top_break->is_regular_stmt = 1;
            fd->top_break->is_label_chain = is_label(s);
            if (!fd->is_strict_mode &&
                (decl_mask & DECL_MASK_FUNC_WITH_LABEL)) {
                mask = DECL_MASK_FUNC | DECL_MASK_FUNC_WITH_LABEL;
            } else {
                mask = 0;
            }
            if (js_parse_statement_or_decl(s, mask))
                goto fail;
            emit_label(s, label_break);
            pop_break_entry(fd);
            goto done;
        }
    }

    switch(tok = s->token.val) {
    case '{':
        if (js_parse_block(s))
            goto fail;
        break;
    case TOK_RETURN:
        if (s->cur_func->is_eval) {
            js_parse_error(s, "return not in a function");
            goto fail;
        }
        if (s->cur_func->func_type == JS_PARSE_FUNC_CLASS_STATIC_INIT) {
            js_parse_error(s, "return in a static initializer block");
            goto fail;
        }
        if (next_token(s))
            goto fail;
        if (s->token.val != ';' && s->token.val != '}' && !s->got_lf) {
            if (js_parse_expr(s))
                goto fail;
            emit_return(s, true);
        } else {
            emit_return(s, false);
        }
        if (js_parse_expect_semi(s))
            goto fail;
        break;
    case TOK_THROW:
        if (next_token(s))
            goto fail;
        if (s->got_lf) {
            js_parse_error_prev(s, "Unexpected newline after \"throw\"");
            goto fail;
        }
        emit_source_loc(s);
        if (js_parse_expr(s))
            goto fail;
        emit_op(s, OP_throw);
        if (js_parse_expect_semi(s))
            goto fail;
        break;
    case TOK_AWAIT:
        /* Check for 'await using' declaration */
        if (s->cur_func->func_kind & JS_FUNC_ASYNC) {
            JSParsePos pos;
            int u;
            js_parse_get_pos(s, &pos);
            if (next_token(s)) /* skip 'await' */
                goto fail;
            u = is_using(s, false);
            if (u < 0)
                goto fail;
            if (u) {
                if (!(decl_mask & DECL_MASK_OTHER)) {
                    js_parse_error(s, "Cannot use a declaration in a single-statement context");
                    goto fail;
                }
                s->cur_func->has_await = true;
                if (next_token(s)) /* skip 'using' */
                    goto fail;
                if (js_parse_var(s, PF_IN_ACCEPTED | PF_AWAIT_USING, TOK_USING, /*export_flag*/false))
                    goto fail;
                if (js_parse_expect_semi(s))
                    goto fail;
                break;
            }
            /* Not 'await using': restore to parse as expression */
            if (js_parse_seek_token(s, &pos))
                goto fail;
        }
        goto hasexpr;
    case TOK_LET:
    case TOK_CONST:
    haslet:
        if (!(decl_mask & DECL_MASK_OTHER)) {
            js_parse_error(s, "Cannot use a declaration in a single-statement context");
            goto fail;
        }
        /* fall thru */
    case TOK_VAR:
        if (next_token(s))
            goto fail;
        if (js_parse_var(s, PF_IN_ACCEPTED, tok, /*export_flag*/false))
            goto fail;
        if (js_parse_expect_semi(s))
            goto fail;
        break;
    case TOK_IF:
        {
            int label1, label2, mask;
            if (next_token(s))
                goto fail;
            /* create a new scope for `let f;if(1) function f(){}` */
            push_scope(s);
            set_eval_ret_undefined(s);
            if (js_parse_expr_paren(s))
                goto fail;
            label1 = emit_goto(s, OP_if_false, -1);
            if (s->cur_func->is_strict_mode)
                mask = 0;
            else
                mask = DECL_MASK_FUNC; /* Annex B.3.4 */

            if (js_parse_if_branch(s, mask))
                goto fail;

            if (s->token.val == TOK_ELSE) {
                label2 = emit_goto(s, OP_goto, -1);
                if (next_token(s))
                    goto fail;

                emit_label(s, label1);
                if (js_parse_if_branch(s, mask))
                    goto fail;

                label1 = label2;
            }
            emit_label(s, label1);
            pop_scope(s);
        }
        break;
    case TOK_WHILE:
        {
            int label_cont, label_break;
            BlockEnv break_entry;

            label_cont = new_label(s);
            label_break = new_label(s);

            push_break_entry(s->cur_func, &break_entry,
                             label_name, label_break, label_cont, 0);

            if (next_token(s))
                goto fail;

            set_eval_ret_undefined(s);

            emit_label(s, label_cont);
            if (js_parse_expr_paren(s))
                goto fail;
            emit_goto(s, OP_if_false, label_break);

            if (js_parse_statement(s))
                goto fail;
            emit_goto(s, OP_goto, label_cont);

            emit_label(s, label_break);

            pop_break_entry(s->cur_func);
        }
        break;
    case TOK_DO:
        {
            int label_cont, label_break, label1;
            BlockEnv break_entry;

            label_cont = new_label(s);
            label_break = new_label(s);
            label1 = new_label(s);

            push_break_entry(s->cur_func, &break_entry,
                             label_name, label_break, label_cont, 0);

            if (next_token(s))
                goto fail;

            emit_label(s, label1);

            set_eval_ret_undefined(s);

            if (js_parse_statement(s))
                goto fail;

            emit_label(s, label_cont);
            if (js_parse_expect(s, TOK_WHILE))
                goto fail;
            if (js_parse_expr_paren(s))
                goto fail;
            /* Insert semicolon if missing */
            if (s->token.val == ';') {
                if (next_token(s))
                    goto fail;
            }
            emit_goto(s, OP_if_true, label1);

            emit_label(s, label_break);

            pop_break_entry(s->cur_func);
        }
        break;
    case TOK_FOR:
        {
            int label_cont, label_break, label_body, label_test;
            int pos_cont, pos_body, block_scope_level;
            int for_scope_level;
            BlockEnv break_entry;
            int tok, bits;
            int source_line_num, source_col_num;
            bool is_async;

            source_line_num = s->token.line_num;
            source_col_num = s->token.col_num;
            if (next_token(s))
                goto fail;

            set_eval_ret_undefined(s);
            bits = 0;
            is_async = false;
            if (s->token.val == '(') {
                js_parse_skip_parens_token(s, &bits, false);
            } else if (ts_cjs_root(s) && token_is_pseudo_keyword(s, JS_ATOM_await)) {
                ts_cjs_not_commonjs(s);
                goto fail;
            } else if (s->token.val == TOK_AWAIT) {
                if (!(s->cur_func->func_kind & JS_FUNC_ASYNC)) {
                    js_parse_error(s, "for await is only valid in asynchronous functions");
                    goto fail;
                }
                is_async = true;
                if (next_token(s))
                    goto fail;
                s->cur_func->has_await = true;
            }
            if (js_parse_expect(s, '('))
                goto fail;

            if (!(bits & SKIP_HAS_SEMI)) {
                /* parse for/in or for/of */
                if (js_parse_for_in_of(s, label_name, is_async,
                                       source_line_num, source_col_num))
                    goto fail;
                break;
            }
            block_scope_level = s->cur_func->scope_level;

            /* create scope for the lexical variables declared in the initial,
               test and increment expressions */
            push_scope(s);
            for_scope_level = s->cur_func->scope_level;
            /* initial expression */
            tok = s->token.val;
            if (tok != ';') {
                switch (is_let(s, DECL_MASK_OTHER)) {
                case true:
                    tok = TOK_LET;
                    break;
                case false:
                    break;
                default:
                    goto fail;
                }
                if (tok != TOK_VAR && tok != TOK_LET && tok != TOK_CONST &&
                    token_is_pseudo_keyword(s, JS_ATOM_using)) {
                    int u = is_using(s, false);
                    if (u < 0)
                        goto fail;
                    if (u)
                        tok = TOK_USING;
                }
                if (tok == TOK_AWAIT &&
                    (s->cur_func->func_kind & JS_FUNC_ASYNC)) {
                    /* Check for `await using` declaration head */
                    JSParsePos pos;
                    int u;
                    js_parse_get_pos(s, &pos);
                    if (next_token(s)) /* skip 'await' */
                        goto fail;
                    u = is_using(s, false);
                    if (u < 0)
                        goto fail;
                    if (u) {
                        s->cur_func->has_await = true;
                        tok = TOK_USING;
                        if (next_token(s)) /* skip 'using' */
                            goto fail;
                        if (js_parse_var(s, PF_IN_ACCEPTED | PF_AWAIT_USING,
                                         TOK_USING, false))
                            goto fail;
                        goto for_init_done;
                    }
                    if (js_parse_seek_token(s, &pos))
                        goto fail;
                }
                if (tok == TOK_VAR
                || tok == TOK_LET
                || tok == TOK_CONST
                || tok == TOK_USING) {
                    int pf = 0;
                    if (tok == TOK_USING && is_async)
                        pf |= PF_AWAIT_USING;
                    if (next_token(s))
                        goto fail;
                    if (js_parse_var(s, pf, tok, /*export_flag*/false))
                        goto fail;
                } else {
                    if (js_parse_expr2(s, false))
                        goto fail;
                    emit_op(s, OP_drop);
                }

            for_init_done:
                /* close the closures before the first iteration */
                close_scopes(s, s->cur_func->scope_level, block_scope_level);
            }
            if (js_parse_expect(s, ';'))
                goto fail;

            label_test = new_label(s);
            label_cont = new_label(s);
            label_body = new_label(s);
            label_break = new_label(s);

            push_break_entry(s->cur_func, &break_entry,
                             label_name, label_break, label_cont, 0);
            /* 'continue' also closes the closures of the iteration */
            break_entry.scope_level = block_scope_level;
            if (s->cur_func->scopes[for_scope_level].has_using) {
                break_entry.has_using = true;
                break_entry.using_scope_level = for_scope_level;
                break_entry.drop_count = 1; /* catch_offset from OP_catch */
            }

            /* test expression */
            if (s->token.val == ';') {
                /* no test expression */
                label_test = label_body;
            } else {
                emit_label(s, label_test);
                if (js_parse_expr(s))
                    goto fail;
                emit_goto(s, OP_if_false, label_break);
            }
            if (js_parse_expect(s, ';'))
                goto fail;

            if (s->token.val == ')') {
                /* no end expression */
                break_entry.label_cont = label_cont = label_test;
                pos_cont = 0; /* avoid warning */
            } else {
                /* skip the end expression */
                emit_goto(s, OP_goto, label_body);

                pos_cont = s->cur_func->byte_code.size;
                emit_label(s, label_cont);
                if (js_parse_expr(s))
                    goto fail;
                emit_op(s, OP_drop);
                if (label_test != label_body)
                    emit_goto(s, OP_goto, label_test);
            }
            if (js_parse_expect(s, ')'))
                goto fail;

            pos_body = s->cur_func->byte_code.size;
            emit_label(s, label_body);
            if (js_parse_statement(s))
                goto fail;

            /* close the closures before the next iteration */
            close_scopes(s, s->cur_func->scope_level, block_scope_level);

            if (label_test != label_body && label_cont != label_test) {
                /* move the increment code here */
                DynBuf *bc = &s->cur_func->byte_code;
                int chunk_size = pos_body - pos_cont;
                int offset = bc->size - pos_cont;
                int i;
                if (dbuf_claim(bc, chunk_size))
                    return -1;
                dbuf_put(bc, bc->buf + pos_cont, chunk_size);
                memset(bc->buf + pos_cont, OP_nop, chunk_size);
                /* increment part ends with a goto */
                s->cur_func->last_opcode_pos = bc->size - 5;
                /* relocate labels */
                for (i = label_cont; i < s->cur_func->label_count; i++) {
                    LabelSlot *ls = &s->cur_func->label_slots[i];
                    if (ls->pos >= pos_cont && ls->pos < pos_body)
                        ls->pos += offset;
                }
            } else {
                emit_goto(s, OP_goto, label_cont);
            }

            emit_label(s, label_break);

            pop_break_entry(s->cur_func);

            if (s->cur_func->scopes[for_scope_level].has_using) {
                int label_catch = s->cur_func->scopes[for_scope_level].using_label_catch;
                int label_end = s->cur_func->scopes[for_scope_level].using_label_end;

                /* Normal exit: drop catch_offset, dispose */
                emit_op(s, OP_drop);
                emit_op(s, OP_using_dispose_init);
                emit_op(s, OP_dispose_scope);
                emit_u16(s, for_scope_level);
                emit_op(s, OP_using_dispose_end);
                emit_goto(s, OP_goto, label_end);

                /* Catch handler: exception on stack */
                emit_label(s, label_catch);
                emit_op(s, OP_dispose_scope);
                emit_u16(s, for_scope_level);
                emit_op(s, OP_throw);

                emit_label(s, label_end);
            }
            pop_scope(s);
        }
        break;
    case TOK_BREAK:
    case TOK_CONTINUE:
        {
            int is_cont = s->token.val - TOK_BREAK;
            int label;

            if (next_token(s))
                goto fail;
            if (!s->got_lf && s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved)
                label = s->token.u.ident.atom;
            else
                label = JS_ATOM_NULL;
            if (emit_break(s, label, is_cont))
                goto fail;
            if (label != JS_ATOM_NULL) {
                if (next_token(s))
                    goto fail;
            }
            if (js_parse_expect_semi(s))
                goto fail;
        }
        break;
    case TOK_SWITCH:
        {
            int label_case, label_break, label1;
            int default_label_pos;
            BlockEnv break_entry;

            if (next_token(s))
                goto fail;

            set_eval_ret_undefined(s);
            if (js_parse_expr_paren(s))
                goto fail;

            push_scope(s);
            label_break = new_label(s);
            push_break_entry(s->cur_func, &break_entry,
                             label_name, label_break, -1, 1);

            if (js_parse_expect(s, '{'))
                goto fail;

            default_label_pos = -1;
            label_case = -1;
            while (s->token.val != '}') {
                if (s->token.val == TOK_CASE) {
                    label1 = -1;
                    if (label_case >= 0) {
                        /* skip the case if needed */
                        label1 = emit_goto(s, OP_goto, -1);
                    }
                    emit_label(s, label_case);
                    label_case = -1;
                    for (;;) {
                        /* parse a sequence of case clauses */
                        if (next_token(s))
                            goto fail;
                        emit_op(s, OP_dup);
                        if (js_parse_expr(s))
                            goto fail;
                        if (js_parse_expect(s, ':'))
                            goto fail;
                        emit_op(s, OP_strict_eq);
                        if (s->token.val == TOK_CASE) {
                            label1 = emit_goto(s, OP_if_true, label1);
                        } else {
                            label_case = emit_goto(s, OP_if_false, -1);
                            emit_label(s, label1);
                            break;
                        }
                    }
                } else if (s->token.val == TOK_DEFAULT) {
                    if (next_token(s))
                        goto fail;
                    if (js_parse_expect(s, ':'))
                        goto fail;
                    if (default_label_pos >= 0) {
                        js_parse_error(s, "Multiple default clauses are not allowed");
                        goto fail;
                    }
                    if (label_case < 0) {
                        /* falling thru direct from switch expression */
                        label_case = emit_goto(s, OP_goto, -1);
                    }
                    /* Emit a dummy label opcode. Label will be patched after
                       the end of the switch body. Do not use emit_label(s, 0)
                       because it would clobber label 0 address, preventing
                       proper optimizer operation.
                     */
                    emit_op(s, OP_label);
                    emit_u32(s, 0);
                    default_label_pos = s->cur_func->byte_code.size - 4;
                } else {
                    if (label_case < 0) {
                        /* falling thru direct from switch expression */
                        js_parse_error_expected(s, "\"case\"");
                        goto fail;
                    }
                    // early error
                    if (token_is_pseudo_keyword(s, JS_ATOM_using)) {
                        int u = is_using(s, false);
                        if (u < 0)
                            goto fail;
                        if (u) {
                            js_parse_error(s, "using declaration is not allowed in this context");
                            goto fail;
                        }
                    }
                    if (s->token.val == TOK_AWAIT &&
                        (s->cur_func->func_kind & JS_FUNC_ASYNC)) {
                        JSParsePos pos;
                        int u;
                        js_parse_get_pos(s, &pos);
                        if (next_token(s))
                            goto fail;
                        u = is_using(s, false);
                        if (u < 0)
                            goto fail;
                        if (js_parse_seek_token(s, &pos))
                            goto fail;
                        if (u) {
                            js_parse_error(s, "await using declaration is not allowed in this context");
                            goto fail;
                        }
                    }
                    if (js_parse_statement_or_decl(s, DECL_MASK_ALL))
                        goto fail;
                }
            }
            if (js_parse_expect(s, '}'))
                goto fail;
            if (default_label_pos >= 0) {
                /* Ugly patch for the `default` label, shameful and risky */
                put_u32(s->cur_func->byte_code.buf + default_label_pos,
                        label_case);
                s->cur_func->label_slots[label_case].pos = default_label_pos + 4;
            } else {
                emit_label(s, label_case);
            }
            emit_label(s, label_break);
            emit_op(s, OP_drop); /* drop the switch expression */

            pop_break_entry(s->cur_func);
            pop_scope(s);
        }
        break;
    case TOK_TRY:
        {
            int label_catch, label_catch2, label_finally, label_end;
            JSAtom name;
            BlockEnv block_env;

            set_eval_ret_undefined(s);
            if (next_token(s))
                goto fail;
            label_catch = new_label(s);
            label_catch2 = new_label(s);
            label_finally = new_label(s);
            label_end = new_label(s);

            emit_goto(s, OP_catch, label_catch);

            push_break_entry(s->cur_func, &block_env,
                             JS_ATOM_NULL, -1, -1, 1);
            block_env.label_finally = label_finally;

            if (js_parse_block(s))
                goto fail;

            pop_break_entry(s->cur_func);

            if (js_is_live_code(s)) {
                /* drop the catch offset */
                emit_op(s, OP_drop);
                /* must push dummy value to keep same stack size */
                emit_op(s, OP_undefined);
                emit_goto(s, OP_gosub, label_finally);
                emit_op(s, OP_drop);

                emit_goto(s, OP_goto, label_end);
            }

            if (s->token.val == TOK_CATCH) {
                if (next_token(s))
                    goto fail;

                push_scope(s);  /* catch variable */
                emit_label(s, label_catch);
                set_eval_ret_undefined(s);

                if (s->token.val == '{') {
                    /* support optional-catch-binding feature */
                    emit_op(s, OP_drop);    /* pop the exception object */
                } else {
                    if (js_parse_expect(s, '('))
                        goto fail;
                    if (!(s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved)) {
                        if (s->token.val == '[' || s->token.val == '{') {
                            /* XXX: TOK_LET is not completely correct */
                            if (js_parse_destructuring_element(s, TOK_LET, false, true, -1, true, false) < 0)
                                goto fail;
                        } else {
                            js_parse_error_expected(s, "identifier");
                            goto fail;
                        }
                    } else {
                        name = JS_DupAtom(ctx, s->token.u.ident.atom);
                        if (next_token(s)
                        ||  js_define_var(s, name, TOK_CATCH) < 0) {
                            JS_FreeAtom(ctx, name);
                            goto fail;
                        }
                        /* store the exception value in the catch variable */
                        emit_op(s, OP_scope_put_var);
                        emit_u32(s, name);
                        emit_u16(s, s->cur_func->scope_level);
                        if (ts_annotation(s))
                            goto fail;
                    }
                    if (js_parse_expect(s, ')'))
                        goto fail;
                }
                /* XXX: should keep the address to nop it out if there is no finally block */
                emit_goto(s, OP_catch, label_catch2);

                push_scope(s);  /* catch block */
                push_break_entry(s->cur_func, &block_env, JS_ATOM_NULL,
                                 -1, -1, 1);
                block_env.label_finally = label_finally;
                block_env.is_catch = true;

                if (js_parse_block(s))
                    goto fail;

                pop_break_entry(s->cur_func);
                pop_scope(s);  /* catch block */
                pop_scope(s);  /* catch variable */

                if (js_is_live_code(s)) {
                    /* drop the catch2 offset */
                    emit_op(s, OP_drop);
                    /* XXX: should keep the address to nop it out if there is no finally block */
                    /* must push dummy value to keep same stack size */
                    emit_op(s, OP_undefined);
                    emit_goto(s, OP_gosub, label_finally);
                    emit_op(s, OP_drop);
                    emit_goto(s, OP_goto, label_end);
                }
                /* catch exceptions thrown in the catch block to execute the
                 * finally clause and rethrow the exception */
                emit_label(s, label_catch2);
                /* catch value is at TOS, no need to push undefined */
                emit_goto(s, OP_gosub, label_finally);
                emit_op(s, OP_throw);

            } else if (s->token.val == TOK_FINALLY) {
                /* finally without catch : execute the finally clause
                 * and rethrow the exception */
                emit_label(s, label_catch);
                /* catch value is at TOS, no need to push undefined */
                emit_goto(s, OP_gosub, label_finally);
                emit_op(s, OP_throw);
            } else {
                js_parse_error_expected(s, "\"finally\"");
                goto fail;
            }
            emit_label(s, label_finally);
            if (s->token.val == TOK_FINALLY) {
                int saved_eval_ret_idx = 0; /* avoid warning */

                if (next_token(s))
                    goto fail;
                /* on the stack: ret_value gosub_ret_value */
                push_break_entry(s->cur_func, &block_env, JS_ATOM_NULL,
                                 -1, -1, 2);

                if (s->cur_func->eval_ret_idx >= 0) {
                    /* 'finally' updates eval_ret only if not a normal
                       termination */
                    saved_eval_ret_idx =
                        add_var(s->ctx, s->cur_func, JS_ATOM__ret_);
                    if (saved_eval_ret_idx < 0)
                        goto fail;
                    emit_op(s, OP_get_loc);
                    emit_u16(s, s->cur_func->eval_ret_idx);
                    emit_op(s, OP_put_loc);
                    emit_u16(s, saved_eval_ret_idx);
                    set_eval_ret_undefined(s);
                }

                if (js_parse_block(s))
                    goto fail;

                if (s->cur_func->eval_ret_idx >= 0) {
                    emit_op(s, OP_get_loc);
                    emit_u16(s, saved_eval_ret_idx);
                    emit_op(s, OP_put_loc);
                    emit_u16(s, s->cur_func->eval_ret_idx);
                }
                pop_break_entry(s->cur_func);
            }
            emit_op(s, OP_ret);
            emit_label(s, label_end);
        }
        break;
    case ';':
        /* empty statement */
        if (next_token(s))
            goto fail;
        break;
    case TOK_WITH:
        if (s->cur_func->is_strict_mode) {
            js_parse_error(s, "With statements cannot be used in strict mode");
            goto fail;
        } else {
            int with_idx;

            if (next_token(s))
                goto fail;
            const uint8_t *with_start = s->token.ptr + 1;

            if (js_parse_expr_paren(s))
                goto fail;
            emit_source_loc_at(s, s->last_line_num, s->last_col_num);
            expr_note(s, JS_NOTE_WITH, s->last_line_num, s->last_col_num, with_start, NULL,
                      s->last_ptr - 1);

            push_scope(s);
            with_idx = define_var(s, s->cur_func, JS_ATOM__with_,
                                  JS_VAR_DEF_WITH);
            if (with_idx < 0)
                goto fail;
            emit_op(s, OP_to_object);
            emit_op(s, OP_put_loc);
            emit_u16(s, with_idx);

            set_eval_ret_undefined(s);
            if (js_parse_statement(s))
                goto fail;

            /* Popping scope drops lexical context for the with object variable */
            pop_scope(s);
        }
        break;
    case TOK_FUNCTION:
        /* ES6 Annex B.3.2 and B.3.3 semantics */
        if (!(decl_mask & DECL_MASK_FUNC))
            goto func_decl_error;
        if (!(decl_mask & DECL_MASK_OTHER) && peek_token(s, false) == '*')
            goto func_decl_error;
        goto parse_func_var;
    case TOK_IDENT:
        if (s->token.u.ident.is_reserved) {
            js_parse_error_reserved_identifier(s);
            goto fail;
        }
        /* Determine if `let` introduces a Declaration or an ExpressionStatement */
        switch (is_let(s, decl_mask)) {
        case true:
            tok = TOK_LET;
            goto haslet;
        case false:
            break;
        default:
            goto fail;
        }
        if (token_is_pseudo_keyword(s, JS_ATOM_using)) {
            int u = is_using(s, false);
            if (u < 0)
                goto fail;
            if (u) {
                JSFunctionDef *fd = s->cur_func;
                if (!(decl_mask & DECL_MASK_OTHER)) {
                    js_parse_error(s, "Cannot use a declaration in a single-statement context");
                    goto fail;
                }
                if (fd->is_eval &&
                    (fd->eval_type == JS_EVAL_TYPE_GLOBAL ||
                     fd->eval_type == JS_EVAL_TYPE_DIRECT ||
                     fd->eval_type == JS_EVAL_TYPE_INDIRECT) &&
                    fd->scope_level == fd->body_scope) {
                    js_parse_error(s, "using declaration is not allowed at the top level of a script");
                    goto fail;
                }
                if (next_token(s))
                    goto fail;
                if (js_parse_var(s, PF_IN_ACCEPTED, TOK_USING, /*export_flag*/false))
                    goto fail;
                if (js_parse_expect_semi(s))
                    goto fail;
                break;
            }
        }
        if (token_is_pseudo_keyword(s, JS_ATOM_async) &&
            peek_token(s, true) == TOK_FUNCTION) {
            if (!(decl_mask & DECL_MASK_OTHER)) {
            func_decl_error:
                js_parse_error(s, "function declarations can't appear in single-statement context");
                goto fail;
            }
        parse_func_var:
            /* a labelled function of the top level is not in a block */
            if (js_parse_function_decl(s, s->cur_func->scope_level == s->cur_func->body_scope ?
                                       JS_PARSE_FUNC_STATEMENT : JS_PARSE_FUNC_VAR,
                                       JS_FUNC_NORMAL, JS_ATOM_NULL,
                                       s->token.ptr,
                                       s->token.line_num,
                                       s->token.col_num))
                goto fail;
            break;
        }
        goto hasexpr;

    case '@':
    case TOK_CLASS:
        if (!(decl_mask & DECL_MASK_OTHER)) {
            js_parse_error(s, "class declarations can't appear in single-statement context");
            goto fail;
        }
        if (s->token.val == '@') {
            if (ts_parse_class_decorators(s))
                goto fail;
            if (s->token.val != TOK_CLASS) {
                js_parse_error(s, "a class is expected after a decorator");
                goto fail;
            }
        }
        if (js_parse_class(s, false, JS_PARSE_EXPORT_NONE))
            return -1;
        break;

    case TOK_DEBUGGER:
        /* currently no debugger, so just skip the keyword */
        if (next_token(s))
            goto fail;
        if (js_parse_expect_semi(s))
            goto fail;
        break;

    case TOK_ENUM:
    case TOK_EXPORT:
    case TOK_EXTENDS:
        js_unsupported_keyword(s, s->token.u.ident.atom);
        goto fail;

    default:
    hasexpr:
        if (s->token.val == '(')
            emit_source_loc_quiet(s, s->token.line_num, s->token.col_num);
        else
            emit_source_loc(s);
        if (js_parse_expr(s))
            goto fail;
        if (s->cur_func->eval_ret_idx >= 0) {
            /* store the expression value so that it can be returned
               by eval() */
            emit_op(s, OP_put_loc);
            emit_u16(s, s->cur_func->eval_ret_idx);
        } else {
            emit_op(s, OP_drop); /* drop the result */
        }
        if (js_parse_expect_semi(s))
            goto fail;
        break;
    }
done:
    JS_FreeAtom(ctx, label_name);
    return 0;
fail:
    JS_FreeAtom(ctx, label_name);
    return -1;
}

