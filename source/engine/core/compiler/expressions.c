/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static __exception int js_parse_delete(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;
    JSAtom name;
    int opcode, line_num, col_num;
    const uint8_t *start = s->token.ptr;

    if (next_token(s))
        return -1;
    if (js_parse_unary(s, PF_POW_FORBIDDEN))
        return -1;
    line_num = s->last_line_num;
    col_num = s->last_col_num;
    if (s->last_ptr[-1] == ']' && col_num > 1)
        col_num--;
    expr_note(s, JS_NOTE_DELETE, line_num, col_num, start, NULL, s->last_ptr);
    switch(opcode = get_prev_opcode(fd)) {
    case OP_get_field:
    case OP_get_field_opt_chain:
        {
            JSValue val;
            int ret, opt_chain_label, next_label;
            if (opcode == OP_get_field_opt_chain) {
                opt_chain_label = get_u32(fd->byte_code.buf +
                                          fd->last_opcode_pos + 1 + 4 + 1);
            } else {
                opt_chain_label = -1;
            }
            name = get_u32(fd->byte_code.buf + fd->last_opcode_pos + 1);
            fd->byte_code.size = fd->last_opcode_pos;
            val = JS_AtomToValue(s->ctx, name);
            ret = emit_push_const(s, val, 1);
            JS_FreeValue(s->ctx, val);
            JS_FreeAtom(s->ctx, name);
            if (ret)
                return ret;
            emit_source_loc_at(s, line_num, col_num);
            emit_op(s, OP_delete);
            if (opt_chain_label >= 0) {
                next_label = emit_goto(s, OP_goto, -1);
                emit_label(s, opt_chain_label);
                /* if the optional chain is not taken, return 'true' */
                emit_op(s, OP_drop);
                emit_op(s, OP_push_true);
                emit_label(s, next_label);
            }
            fd->last_opcode_pos = -1;
        }
        break;
    case OP_get_array_el:
        fd->byte_code.size = fd->last_opcode_pos;
        fd->last_opcode_pos = -1;
        emit_source_loc_at(s, line_num, col_num);
        emit_op(s, OP_delete);
        break;
    case OP_get_array_el_opt_chain:
        {
            int opt_chain_label, next_label;
            opt_chain_label = get_u32(fd->byte_code.buf +
                                      fd->last_opcode_pos + 1 + 1);
            fd->byte_code.size = fd->last_opcode_pos;
            emit_source_loc_at(s, line_num, col_num);
            emit_op(s, OP_delete);
            next_label = emit_goto(s, OP_goto, -1);
            emit_label(s, opt_chain_label);
            /* if the optional chain is not taken, return 'true' */
            emit_op(s, OP_drop);
            emit_op(s, OP_push_true);
            emit_label(s, next_label);
            fd->last_opcode_pos = -1;
        }
        break;
    case OP_scope_get_var:
        /* 'delete this': this is not a reference */
        name = get_u32(fd->byte_code.buf + fd->last_opcode_pos + 1);
        if (name == JS_ATOM_this || name == JS_ATOM_new_target)
            goto ret_true;
        if (fd->is_strict_mode) {
            return js_parse_error(s, "Delete of a bare identifier cannot be used in strict mode");
        } else {
            fd->byte_code.buf[fd->last_opcode_pos] = OP_scope_delete_var;
        }
        break;
    case OP_scope_get_private_field:
        return js_parse_error(s, "cannot delete a private class field");
    case OP_get_super_value:
        fd->byte_code.size = fd->last_opcode_pos;
        fd->last_opcode_pos = -1;
        emit_op(s, OP_throw_error);
        emit_atom(s, JS_ATOM_NULL);
        emit_u8(s, JS_THROW_ERROR_DELETE_SUPER);
        break;
    default:
    ret_true:
        emit_op(s, OP_drop);
        emit_op(s, OP_push_true);
        break;
    }
    return 0;
}

static __exception int js_parse_var(JSParseState *s, int parse_flags, int tok,
                                    bool export_flag);

/* allowed parse_flags: PF_POW_ALLOWED, PF_POW_FORBIDDEN */
static __exception int js_parse_unary(JSParseState *s, int parse_flags)
{
    int op, line_num, col_num;

    switch(s->token.val) {
    case '+':
    case '-':
    case '!':
    case '~':
    case TOK_VOID:
        op = s->token.val;
        line_num = s->token.line_num;
        col_num = s->token.col_num;
        if (next_token(s))
            return -1;
        if (js_parse_unary(s, PF_POW_FORBIDDEN))
            return -1;
        if (op != '!' && op != TOK_VOID)
            emit_source_loc_at(s, line_num, col_num);
        switch(op) {
        case '-':
            emit_op(s, OP_neg);
            break;
        case '+':
            emit_op(s, OP_plus);
            break;
        case '!':
            emit_op(s, OP_lnot);
            break;
        case '~':
            emit_op(s, OP_not);
            break;
        case TOK_VOID:
            emit_op(s, OP_drop);
            emit_op(s, OP_undefined);
            break;
        default:
            abort();
        }
        parse_flags = 0;
        break;
    case TOK_DEC:
    case TOK_INC:
        {
            int opcode, op, scope, label;
            JSAtom name;
            op = s->token.val;
            if (next_token(s))
                return -1;
            if (js_parse_unary(s, 0))
                return -1;
            if (get_lvalue(s, &opcode, &scope, &name, &label, NULL, true, op))
                return -1;
            emit_op(s, OP_dec + op - TOK_DEC);
            put_lvalue(s, opcode, scope, name, label, PUT_LVALUE_KEEP_TOP,
                       false);
        }
        break;
    case TOK_TYPEOF:
        {
            JSFunctionDef *fd;
            if (next_token(s))
                return -1;
            if (js_parse_unary(s, PF_POW_FORBIDDEN))
                return -1;
            /* reference access should not return an exception, so we
               patch the get_var */
            fd = s->cur_func;
            if (get_prev_opcode(fd) == OP_scope_get_var) {
                fd->byte_code.buf[fd->last_opcode_pos] = OP_scope_get_var_undef;
            }
            emit_op(s, OP_typeof);
            parse_flags = 0;
        }
        break;
    case TOK_DELETE:
        if (js_parse_delete(s))
            return -1;
        parse_flags = 0;
        break;
    case TOK_AWAIT:
        if (!(s->cur_func->func_kind & JS_FUNC_ASYNC))
            return js_parse_error(s, "unexpected 'await' keyword");
        if (!s->cur_func->in_function_body)
            return js_parse_error(s, "await in default expression");
        if (next_token(s))
            return -1;
        if (js_parse_unary(s, PF_POW_FORBIDDEN))
            return -1;
        emit_op(s, OP_await);
        s->cur_func->has_await = true;
        parse_flags = 0;
        break;
    case '<':
    case TOK_SHL:
        if (s->ts && !s->jsx) {
            if (ts_skip_angle_assertion(s))
                return -1;
            return js_parse_unary(s, parse_flags);
        }
        /* fall through */
    default:
        if (js_parse_postfix_expr(s, PF_POSTFIX_CALL))
            return -1;
        if (!s->got_lf &&
            (s->token.val == TOK_DEC || s->token.val == TOK_INC)) {
            int opcode, op, scope, label;
            JSAtom name;
            op = s->token.val;
            if (get_lvalue(s, &opcode, &scope, &name, &label, NULL, true, op))
                return -1;
            emit_op(s, OP_post_dec + op - TOK_DEC);
            put_lvalue(s, opcode, scope, name, label, PUT_LVALUE_KEEP_SECOND,
                       false);
            if (next_token(s))
                return -1;
        }
        break;
    }
    if (parse_flags & (PF_POW_ALLOWED | PF_POW_FORBIDDEN)) {
        if (s->token.val == TOK_POW) {
            /* Strict ES7 exponentiation syntax rules: To solve
               conficting semantics between different implementations
               regarding the precedence of prefix operators and the
               postifx exponential, ES7 specifies that -2**2 is a
               syntax error. */
            if (parse_flags & PF_POW_FORBIDDEN)
                return js_parse_error(s, "Unexpected **");
            if (next_token(s))
                return -1;
            if (js_parse_unary(s, PF_POW_ALLOWED))
                return -1;
            emit_source_loc_at(s, s->expr_line_num, s->expr_col_num);
            emit_op(s, OP_pow);
            s->ts_pow_end = s->token.ptr;
        }
    }
    return 0;
}

/* 'a + b as T * 2': without the type it would be 'a + (b * 2)' */
static int ts_assertion_order_error(JSParseState *s)
{
    return js_parse_error(s, "the operand of a type assertion needs parentheses here");
}

/* allowed parse_flags: PF_IN_ACCEPTED */
static __exception int js_parse_expr_binary(JSParseState *s, int level,
                                            int parse_flags)
{
    int op, opcode;
    const uint8_t *start = parse_flags & PF_LEFT_PARSED ? NULL : s->token.ptr, *right;

    if (level == 0) {
        if (!(parse_flags & PF_LEFT_PARSED)) {
            if (js_parse_unary(s, PF_POW_ALLOWED))
                return -1;
            s->ts_left_level = (s->ts_pow_end == s->token.ptr);
            return 0;
        }
        if (s->token.val != TOK_POW)
            return 0;
        if (s->ts_left_level > 0)
            return ts_assertion_order_error(s);
        if (next_token(s))
            return -1;
        emit_source_loc(s);
        if (js_parse_unary(s, PF_POW_ALLOWED))
            return -1;
        emit_source_loc_at(s, s->expr_line_num, s->expr_col_num);
        emit_op(s, OP_pow);
        s->ts_left_level = 1;
        return 0;
    } else if (!(parse_flags & PF_LEFT_PARSED) &&
               s->token.val == TOK_PRIVATE_NAME &&
               (parse_flags & PF_IN_ACCEPTED) && level == 4 &&
               peek_token(s, false) == TOK_IN) {
        JSAtom atom;
        atom = JS_DupAtom(s->ctx, s->token.u.ident.atom);
        if (next_token(s))
            goto fail_private_in;
        if (s->token.val != TOK_IN)
            goto fail_private_in;
        if (next_token(s))
            goto fail_private_in;
        if (js_parse_expr_binary(s, level - 1, parse_flags)) {
        fail_private_in:
            JS_FreeAtom(s->ctx, atom);
            return -1;
        }
        emit_op(s, OP_scope_in_private_field);
        emit_atom(s, atom);
        emit_u16(s, s->cur_func->scope_level);
        JS_FreeAtom(s->ctx, atom);
        return 0;
    } else {
        if (js_parse_expr_binary(s, level - 1, parse_flags))
            return -1;
        parse_flags &= ~PF_LEFT_PARSED;
    }
    for(;;) {
        if (level == 4 && ts_is_assertion_op(s)) {
            const uint8_t *type_start = s->token.ptr;
            if (next_token(s))
                return -1;
            if (ts_skip_type(s) || ts_erased(s, type_start, ""))
                return -1;
            /* 'a as T * 2' */
            if (js_parse_expr_binary(s, level - 1, parse_flags | PF_LEFT_PARSED))
                return -1;
            continue;
        }
        op = s->token.val;
        switch(level) {
        case 1:
            switch(op) {
            case '*':
                opcode = OP_mul;
                break;
            case '/':
                opcode = OP_div;
                break;
            case '%':
                opcode = OP_mod;
                break;
            default:
                return 0;
            }
            break;
        case 2:
            switch(op) {
            case '+':
                opcode = OP_add;
                break;
            case '-':
                opcode = OP_sub;
                break;
            default:
                return 0;
            }
            break;
        case 3:
            switch(op) {
            case TOK_SHL:
                opcode = OP_shl;
                break;
            case TOK_SAR:
                opcode = OP_sar;
                break;
            case TOK_SHR:
                opcode = OP_shr;
                break;
            default:
                return 0;
            }
            break;
        case 4:
            switch(op) {
            case '<':
                opcode = OP_lt;
                break;
            case '>':
                opcode = OP_gt;
                break;
            case TOK_LTE:
                opcode = OP_lte;
                break;
            case TOK_GTE:
                opcode = OP_gte;
                break;
            case TOK_INSTANCEOF:
                opcode = OP_instanceof;
                break;
            case TOK_IN:
                if (parse_flags & PF_IN_ACCEPTED) {
                    opcode = OP_in;
                } else {
                    return 0;
                }
                break;
            default:
                return 0;
            }
            break;
        case 5:
            switch(op) {
            case TOK_EQ:
                opcode = OP_eq;
                break;
            case TOK_NEQ:
                opcode = OP_neq;
                break;
            case TOK_STRICT_EQ:
                opcode = OP_strict_eq;
                break;
            case TOK_STRICT_NEQ:
                opcode = OP_strict_neq;
                break;
            default:
                return 0;
            }
            break;
        case 6:
            switch(op) {
            case '&':
                opcode = OP_and;
                break;
            default:
                return 0;
            }
            break;
        case 7:
            switch(op) {
            case '^':
                opcode = OP_xor;
                break;
            default:
                return 0;
            }
            break;
        case 8:
            switch(op) {
            case '|':
                opcode = OP_or;
                break;
            default:
                return 0;
            }
            break;
        default:
            abort();
        }
        if (s->ts_left_level > 2 * level)
            return ts_assertion_order_error(s);
        if (next_token(s))
            return -1;
        emit_source_loc(s);
        right = s->token.ptr;
        if (js_parse_expr_binary(s, level - 1, parse_flags))
            return -1;
        if (start && (opcode == OP_in || opcode == OP_instanceof))
            expr_note(s, opcode == OP_in ? JS_NOTE_IN : JS_NOTE_INSTANCEOF,
                      s->cur_func->any_loc_line_num, s->cur_func->any_loc_col_num,
                      start, right, s->last_ptr);
        /* 'in' and 'instanceof' complain about the right operand */
        if (opcode != OP_in && opcode != OP_instanceof &&
            opcode != OP_strict_eq && opcode != OP_strict_neq)
            emit_source_loc_at(s, s->expr_line_num, s->expr_col_num);
        emit_op(s, opcode);
        s->ts_left_level = 2 * level;
    }
    return 0;
}

/* allowed parse_flags: PF_IN_ACCEPTED */
static __exception int js_parse_logical_and_or(JSParseState *s, int op,
                                               int parse_flags)
{
    int label1;

    if (op == TOK_LAND) {
        if (js_parse_expr_binary(s, 8, parse_flags))
            return -1;
    } else {
        if (js_parse_logical_and_or(s, TOK_LAND, parse_flags))
            return -1;
    }
    if (s->token.val == op) {
        label1 = new_label(s);

        for(;;) {
            if (next_token(s))
                return -1;
            emit_op(s, OP_dup);
            emit_goto(s, op == TOK_LAND ? OP_if_false : OP_if_true, label1);
            emit_op(s, OP_drop);

            if (op == TOK_LAND) {
                if (js_parse_expr_binary(s, 8, parse_flags))
                    return -1;
            } else {
                if (js_parse_logical_and_or(s, TOK_LAND, parse_flags))
                    return -1;
            }
            if (s->token.val != op) {
                if (s->token.val == TOK_DOUBLE_QUESTION_MARK)
                    return js_parse_error_unexpected(s);
                break;
            }
        }

        emit_label(s, label1);
    }
    return 0;
}

static __exception int js_parse_coalesce_expr(JSParseState *s, int parse_flags)
{
    int label1;

    if (js_parse_logical_and_or(s, TOK_LOR, parse_flags))
        return -1;
    if (s->token.val == TOK_DOUBLE_QUESTION_MARK) {
        label1 = new_label(s);
        for(;;) {
            if (next_token(s))
                return -1;

            emit_op(s, OP_dup);
            emit_op(s, OP_is_undefined_or_null);
            emit_goto(s, OP_if_false, label1);
            emit_op(s, OP_drop);

            if (js_parse_expr_binary(s, 8, parse_flags))
                return -1;
            if (s->token.val != TOK_DOUBLE_QUESTION_MARK)
                break;
        }
        emit_label(s, label1);
    }
    return 0;
}

/* allowed parse_flags: PF_IN_ACCEPTED */
/* 'in_cond_true': the expression is in the '?' branch of another one */
static __exception int js_parse_cond_expr(JSParseState *s, int parse_flags,
                                          bool in_cond_true)
{
    int label1, label2;
    int old_line_num = s->expr_line_num, old_col_num = s->expr_col_num;

    s->expr_line_num = s->token.line_num;
    s->expr_col_num = s->token.col_num;
    if (js_parse_coalesce_expr(s, parse_flags))
        return -1;
    s->expr_line_num = old_line_num;
    s->expr_col_num = old_col_num;
    if (s->token.val == '?') {
        if (next_token(s))
            return -1;
        label1 = emit_goto(s, OP_if_false, -1);

        s->ts_cond_true = true;
        if (js_parse_assign_expr(s))
            return -1;
        if (js_parse_expect(s, ':'))
            return -1;

        label2 = emit_goto(s, OP_goto, -1);

        emit_label(s, label1);

        s->ts_cond_true = in_cond_true;
        if (js_parse_assign_expr2(s, parse_flags & PF_IN_ACCEPTED))
            return -1;

        emit_label(s, label2);
    }
    return 0;
}

/* allowed parse_flags: PF_IN_ACCEPTED */
static __exception int js_parse_assign_expr2(JSParseState *s, int parse_flags)
{
    int opcode, op, scope;
    bool ts_in_cond_true = s->ts_cond_true;
    s->ts_cond_true = false;
    s->ts_fn_in_cond = ts_in_cond_true;
    s->no_in = !(parse_flags & PF_IN_ACCEPTED);
    JSAtom name0 = JS_ATOM_NULL;
    JSAtom name;

    if (s->token.val == TOK_YIELD) {
        bool is_star = false, is_async;

        if (!(s->cur_func->func_kind & JS_FUNC_GENERATOR))
            return js_parse_error(s, "unexpected 'yield' keyword");
        if (!s->cur_func->in_function_body)
            return js_parse_error(s, "yield in default expression");
        if (next_token(s))
            return -1;
        /* XXX: is there a better method to detect 'yield' without
           parameters ? */
        if (s->token.val != ';' && s->token.val != ')' &&
            s->token.val != ']' && s->token.val != '}' &&
            s->token.val != ',' && s->token.val != ':' && !s->got_lf) {
            if (s->token.val == '*') {
                is_star = true;
                if (next_token(s))
                    return -1;
            }
            if (js_parse_assign_expr2(s, parse_flags))
                return -1;
        } else {
            emit_op(s, OP_undefined);
        }
        is_async = (s->cur_func->func_kind == JS_FUNC_ASYNC_GENERATOR);

        if (is_star) {
            int label_loop, label_return, label_next;
            int label_return1, label_yield, label_throw, label_throw1;
            int label_throw2;

            label_loop = new_label(s);
            label_yield = new_label(s);

            emit_op(s, is_async ? OP_for_await_of_start : OP_for_of_start);

            /* remove the catch offset (XXX: could avoid pushing back
               undefined) */
            emit_op(s, OP_drop);
            emit_op(s, OP_undefined);

            emit_op(s, OP_undefined); /* initial value */

            emit_label(s, label_loop);
            emit_op(s, OP_iterator_next);
            if (is_async)
                emit_op(s, OP_await);
            emit_op(s, OP_check_object);
            emit_op(s, OP_get_field2);
            emit_atom(s, JS_ATOM_done);
            label_next = emit_goto(s, OP_if_true, -1); /* end of loop */
            emit_label(s, label_yield);
            if (is_async) {
                /* OP_async_yield_star takes the value as parameter */
                emit_op(s, OP_get_field);
                emit_atom(s, JS_ATOM_value);
                emit_op(s, OP_async_yield_star);
            } else {
                /* OP_yield_star takes (value, done) as parameter */
                emit_op(s, OP_yield_star);
            }
            emit_op(s, OP_dup);
            label_return = emit_goto(s, OP_if_true, -1);
            emit_op(s, OP_drop);
            emit_goto(s, OP_goto, label_loop);

            emit_label(s, label_return);
            emit_op(s, OP_push_i32);
            emit_u32(s, 2);
            emit_op(s, OP_strict_eq);
            label_throw = emit_goto(s, OP_if_true, -1);

            /* return handling */
            if (is_async)
                emit_op(s, OP_await);
            emit_op(s, OP_iterator_call);
            emit_u8(s, 0);
            label_return1 = emit_goto(s, OP_if_true, -1);
            if (is_async)
                emit_op(s, OP_await);
            emit_op(s, OP_check_object);
            emit_op(s, OP_get_field2);
            emit_atom(s, JS_ATOM_done);
            emit_goto(s, OP_if_false, label_yield);

            emit_op(s, OP_get_field);
            emit_atom(s, JS_ATOM_value);

            emit_label(s, label_return1);
            emit_op(s, OP_nip);
            emit_op(s, OP_nip);
            emit_op(s, OP_nip);
            emit_return(s, true);

            /* throw handling */
            emit_label(s, label_throw);
            emit_op(s, OP_iterator_call);
            emit_u8(s, 1);
            label_throw1 = emit_goto(s, OP_if_true, -1);
            if (is_async)
                emit_op(s, OP_await);
            emit_op(s, OP_check_object);
            emit_op(s, OP_get_field2);
            emit_atom(s, JS_ATOM_done);
            emit_goto(s, OP_if_false, label_yield);
            emit_goto(s, OP_goto, label_next);
            /* close the iterator and throw a type error exception */
            emit_label(s, label_throw1);
            emit_op(s, OP_iterator_call);
            emit_u8(s, 2);
            label_throw2 = emit_goto(s, OP_if_true, -1);
            if (is_async)
                emit_op(s, OP_await);
            emit_label(s, label_throw2);

            emit_op(s, OP_throw_error);
            emit_atom(s, JS_ATOM_NULL);
            emit_u8(s, JS_THROW_ERROR_ITERATOR_THROW);

            emit_label(s, label_next);
            emit_op(s, OP_get_field);
            emit_atom(s, JS_ATOM_value);
            emit_op(s, OP_nip); /* keep the value associated with
                                   done = true */
            emit_op(s, OP_nip);
            emit_op(s, OP_nip);
        } else {
            int label_next;

            if (is_async)
                emit_op(s, OP_await);
            emit_op(s, OP_yield);
            label_next = emit_goto(s, OP_if_false, -1);
            emit_return(s, true);
            emit_label(s, label_next);
        }
        return 0;
    } else if (s->token.val == '(' &&
               ts_skip_parens_arrow(s, ts_in_cond_true) == TOK_ARROW) {
        return js_parse_function_decl(s, JS_PARSE_FUNC_ARROW,
                                      JS_FUNC_NORMAL, JS_ATOM_NULL,
                                      s->token.ptr, s->token.line_num,
                                      s->token.col_num);
    } else if (s->ts && s->token.val == '<' && ts_try_generic_arrow(s) > 0) {
        return js_parse_function_decl(s, JS_PARSE_FUNC_ARROW,
                                      JS_FUNC_NORMAL, JS_ATOM_NULL,
                                      s->token.ptr, s->token.line_num,
                                      s->token.col_num);
    } else if (token_is_pseudo_keyword(s, JS_ATOM_async)) {
        const uint8_t *source_ptr;
        int tok, source_line_num, source_col_num;
        JSParsePos pos;

        /* fast test */
        tok = peek_token(s, true);
        if (tok == TOK_ARROW) {
            return js_parse_function_decl(s, JS_PARSE_FUNC_ARROW,
                                          JS_FUNC_NORMAL, JS_ATOM_NULL,
                                          s->token.ptr, s->token.line_num,
                                          s->token.col_num);
        }
        if (tok == TOK_FUNCTION || tok == '\n')
            goto next;

        source_ptr = s->token.ptr;
        source_line_num = s->token.line_num;
        source_col_num = s->token.col_num;
        js_parse_get_pos(s, &pos);
        if (next_token(s))
            return -1;
        if ((s->token.val == '(' &&
             ts_skip_parens_arrow(s, ts_in_cond_true) == TOK_ARROW) ||
            (s->token.val == TOK_IDENT && !s->token.u.ident.is_reserved &&
             s->token.u.ident.atom != JS_ATOM_await &&
             peek_token(s, true) == TOK_ARROW) ||
            (s->token.val == '<' && ts_try_generic_arrow(s) > 0)) {
            return js_parse_function_decl(s, JS_PARSE_FUNC_ARROW,
                                          JS_FUNC_ASYNC, JS_ATOM_NULL,
                                          source_ptr, source_line_num,
                                          source_col_num);
        } else {
            /* undo the token parsing */
            if (js_parse_seek_token(s, &pos))
                return -1;
        }
    } else if (s->token.val == TOK_IDENT &&
               peek_token(s, true) == TOK_ARROW) {
        return js_parse_function_decl(s, JS_PARSE_FUNC_ARROW,
                                      JS_FUNC_NORMAL, JS_ATOM_NULL,
                                      s->token.ptr, s->token.line_num,
                                      s->token.col_num);
    }
 next:
    if (s->token.val == '{' || s->token.val == '[') {
        int skip_bits;
        if (js_parse_skip_parens_token(s, &skip_bits, false) == '=')
            return js_parse_destructuring_element(s, 0, false, false, skip_bits & SKIP_HAS_ELLIPSIS, true, false) < 0 ? -1 : 0;
    }
    if (s->token.val == TOK_IDENT) {
        /* name0 is used to check for OP_set_name pattern, not duplicated */
        name0 = s->token.u.ident.atom;
    }
    int line_num = s->token.line_num, col_num = s->token.col_num;
    const uint8_t *start = s->token.ptr;
    if (js_parse_cond_expr(s, parse_flags, ts_in_cond_true))
        return -1;

    op = s->token.val;
    if (op == '=' || (op >= TOK_MUL_ASSIGN && op <= TOK_POW_ASSIGN)) {
        int label, prev_op = get_prev_opcode(s->cur_func);
        if (prev_op == OP_get_field || prev_op == OP_get_array_el ||
            prev_op == OP_scope_get_private_field) {
            line_num = s->prop_line_num;
            col_num = s->prop_col_num;
        }
        if (next_token(s))
            return -1;
        if (get_lvalue(s, &opcode, &scope, &name, &label, NULL, (op != '='), op) < 0)
            return -1;
        if (op == '=' && opcode == OP_scope_get_var && s->cur_func->is_strict_mode) {
            emit_op(s, OP_scope_check_lhs);
            emit_atom(s, name);
            emit_u16(s, scope);
        }

        if (js_parse_assign_expr2(s, parse_flags)) {
            JS_FreeAtom(s->ctx, name);
            return -1;
        }

        if (op == '=') {
            if ((opcode == OP_get_ref_value || opcode == OP_scope_get_var) && name == name0) {
                set_object_name(s, name);
            }
            emit_source_loc_at(s, line_num, col_num);
            expr_note(s, prev_op == OP_scope_get_private_field ? JS_NOTE_PRIVATE : JS_NOTE_PUT,
                      line_num, col_num, start, NULL, s->last_ptr);
        } else {
            emit_source_loc_at(s, line_num, col_num);
            emit_op(s, op - TOK_MUL_ASSIGN + OP_mul);
        }
        put_lvalue(s, opcode, scope, name, label, PUT_LVALUE_KEEP_TOP, false);
    } else if (op >= TOK_LAND_ASSIGN && op <= TOK_DOUBLE_QUESTION_MARK_ASSIGN) {
        int label, label1, depth_lvalue, label2;

        if (next_token(s))
            return -1;
        if (get_lvalue(s, &opcode, &scope, &name, &label,
                       &depth_lvalue, true, op) < 0)
            return -1;

        emit_op(s, OP_dup);
        if (op == TOK_DOUBLE_QUESTION_MARK_ASSIGN)
            emit_op(s, OP_is_undefined_or_null);
        label1 = emit_goto(s, op == TOK_LOR_ASSIGN ? OP_if_true : OP_if_false,
                           -1);
        emit_op(s, OP_drop);

        if (js_parse_assign_expr2(s, parse_flags)) {
            JS_FreeAtom(s->ctx, name);
            return -1;
        }

        if ((opcode == OP_get_ref_value || opcode == OP_scope_get_var) && name == name0) {
            set_object_name(s, name);
        }

        switch(depth_lvalue) {
        case 0:
            emit_op(s, OP_dup);
            break;
        case 1:
            emit_op(s, OP_insert2);
            break;
        case 2:
            emit_op(s, OP_insert3);
            break;
        case 3:
            emit_op(s, OP_insert4);
            break;
        default:
            abort();
        }

        /* XXX: we disable the OP_put_ref_value optimization by not
           using put_lvalue() otherwise depth_lvalue is not correct */
        put_lvalue(s, opcode, scope, name, label, PUT_LVALUE_NOKEEP_DEPTH,
                   false);
        label2 = emit_goto(s, OP_goto, -1);

        emit_label(s, label1);

        /* remove the lvalue stack entries */
        while (depth_lvalue != 0) {
            emit_op(s, OP_nip);
            depth_lvalue--;
        }

        emit_label(s, label2);
    }
    return 0;
}

static __exception int js_parse_assign_expr(JSParseState *s)
{
    return js_parse_assign_expr2(s, PF_IN_ACCEPTED);
}

/* allowed parse_flags: PF_IN_ACCEPTED */
static __exception int js_parse_expr2(JSParseState *s, int parse_flags)
{
    bool comma = false;
    for(;;) {
        if (js_parse_assign_expr2(s, parse_flags))
            return -1;
        if (comma) {
            /* prevent get_lvalue from using the last expression
               as an lvalue. This also prevents the conversion of
               of get_var to get_ref for method lookup in function
               call inside `with` statement.
             */
            s->cur_func->last_opcode_pos = -1;
        }
        if (s->token.val != ',')
            break;
        comma = true;
        if (next_token(s))
            return -1;
        emit_op(s, OP_drop);
    }
    return 0;
}

static __exception int js_parse_expr(JSParseState *s)
{
    return js_parse_expr2(s, PF_IN_ACCEPTED);
}

static void push_break_entry(JSFunctionDef *fd, BlockEnv *be,
                             JSAtom label_name,
                             int label_break, int label_cont,
                             int drop_count)
{
    be->prev = fd->top_break;
    fd->top_break = be;
    be->label_name = label_name;
    be->label_break = label_break;
    be->label_cont = label_cont;
    be->drop_count = drop_count;
    be->label_finally = -1;
    be->scope_level = fd->scope_level;
    be->has_iterator = false;
    be->is_async_iterator = false;
    be->is_regular_stmt = false;
    be->is_label_chain = false;
    be->has_using = false;
    be->is_catch = false;
    be->using_scope_level = -1;
}

static void pop_break_entry(JSFunctionDef *fd)
{
    BlockEnv *be;
    be = fd->top_break;
    fd->top_break = be->prev;
}

/* the body of a 'for await' threw. Stack: iter_obj next exception */
static void emit_async_iterator_throw(JSParseState *s, int closing_idx)
{
    int label_throw, label_ignore, label_no_return, label_done;

    emit_op(s, OP_get_loc);
    emit_u16(s, closing_idx);
    label_throw = emit_goto(s, OP_if_false, -1);
    emit_op(s, OP_nip);
    emit_op(s, OP_swap);
    emit_op(s, OP_put_loc);
    emit_u16(s, closing_idx);
    /* the errors of return() are ignored */
    label_ignore = emit_goto(s, OP_catch, -1);
    emit_op(s, OP_get_loc);
    emit_u16(s, closing_idx);
    emit_op(s, OP_get_field2);
    emit_atom(s, JS_ATOM_return);
    /* exception catch_offset iter_obj return_func */
    emit_op(s, OP_dup);
    emit_op(s, OP_is_undefined_or_null);
    label_no_return = emit_goto(s, OP_if_true, -1);
    emit_op(s, OP_call_method);
    emit_u16(s, 0);
    emit_op(s, OP_await);
    emit_op(s, OP_drop);
    label_done = emit_goto(s, OP_goto, -1);
    emit_label(s, label_no_return);
    emit_op(s, OP_drop);
    emit_op(s, OP_drop);
    emit_label(s, label_done);
    emit_op(s, OP_drop);
    emit_op(s, OP_throw);
    emit_label(s, label_ignore);
    emit_op(s, OP_drop);
    emit_op(s, OP_throw);
    emit_label(s, label_throw);
    emit_op(s, OP_throw);
}

static void emit_iterator_close(JSParseState *s, bool is_async,
                                bool preserve_completion)
{
    int label_no_return, label_done;

    if (!is_async) {
        emit_op(s, OP_iterator_close);
        return;
    }

    if (preserve_completion) {
        /* iter_obj next completion -> completion iter_obj */
        emit_op(s, OP_nip);
        emit_op(s, OP_swap);
    } else {
        /* iter_obj next catch_offset -> iter_obj */
        emit_op(s, OP_drop);
        emit_op(s, OP_drop);
    }
    emit_op(s, OP_dup);
    emit_op(s, OP_is_undefined);
    label_done = emit_goto(s, OP_if_true, -1);
    emit_op(s, OP_get_field2);
    emit_atom(s, JS_ATOM_return);
    /* completion? iter_obj return_func */
    emit_op(s, OP_dup);
    emit_op(s, OP_is_undefined_or_null);
    label_no_return = emit_goto(s, OP_if_true, -1);
    emit_op(s, OP_call_method);
    emit_u16(s, 0);
    emit_op(s, OP_await);
    emit_op(s, OP_check_object);
    emit_goto(s, OP_goto, label_done);
    emit_label(s, label_no_return);
    emit_op(s, OP_drop);
    emit_label(s, label_done);
    emit_op(s, OP_drop);
}

/* a loop answers to every label written directly before it */
static bool loop_has_label(const BlockEnv *loop, JSAtom name)
{
    const BlockEnv *be;

    if (loop->label_name == name)
        return true;
    for (be = loop->prev; be != NULL && be->is_label_chain; be = be->prev) {
        if (be->label_name == name)
            return true;
    }
    return false;
}

static __exception int emit_break(JSParseState *s, JSAtom name, int is_cont)
{
    BlockEnv *top;
    int i, scope_level;

    scope_level = s->cur_func->scope_level;
    top = s->cur_func->top_break;
    while (top != NULL) {
        close_scopes(s, scope_level, top->scope_level);
        scope_level = top->scope_level;
        if (is_cont &&
            top->label_cont != -1 &&
            (name == JS_ATOM_NULL || loop_has_label(top, name))) {
            /* continue stays inside the same block */
            emit_goto(s, OP_goto, top->label_cont);
            return 0;
        }
        if (!is_cont && top->label_break != -1) {
            if (top->label_name == name ||
                (name == JS_ATOM_NULL && !top->is_regular_stmt)) {
                emit_goto(s, OP_goto, top->label_break);
                return 0;
            }
        }
        i = 0;
        if (top->has_iterator) {
            emit_iterator_close(s, top->is_async_iterator, false);
            i += 3;
        }
        for(; i < top->drop_count; i++)
            emit_op(s, OP_drop);
        if (top->has_using) {
            emit_op(s, OP_using_dispose_init);
            emit_op(s, OP_dispose_scope);
            emit_u16(s, top->using_scope_level);
            emit_op(s, OP_using_dispose_end);
        }
        if (top->label_finally != -1) {
            /* must push dummy value to keep same stack depth */
            emit_op(s, OP_undefined);
            emit_goto(s, OP_gosub, top->label_finally);
            emit_op(s, OP_drop);
        }
        top = top->prev;
    }
    if (name == JS_ATOM_NULL) {
        if (is_cont)
            return js_parse_error_prev(s, "Cannot use \"continue\" here");
        else
            return js_parse_error_prev(s, "Cannot use \"break\" here");
    } else {
        {
        for (top = s->cur_func->top_break; top; top = top->prev) {
            if (top->label_name == name)
                return js_parse_error_atom_here(s, "Cannot \"continue\" to label %s", name);
        }
        return js_parse_error_atom_here(s, "There is no containing label named \"%s\"", name);
    }
    }
}

/* execute the finally blocks before return */
static void emit_return(JSParseState *s, bool hasval)
{
    BlockEnv *top;

    if (s->cur_func->func_kind != JS_FUNC_NORMAL) {
        if (!hasval) {
            /* no value: direct return in case of async generator */
            emit_op(s, OP_undefined);
            hasval = true;
        } else if (s->cur_func->func_kind == JS_FUNC_ASYNC_GENERATOR) {
            /* the await must be done before handling the "finally" in
               case it raises an exception */
            emit_op(s, OP_await);
        }
    }

    top = s->cur_func->top_break;
    while (top != NULL) {
        if (top->has_iterator || top->label_finally != -1 ||
            top->has_using) {
            if (!hasval) {
                emit_op(s, OP_undefined);
                hasval = true;
            }
            /* Remove the stack elements up to and including the catch
               offset. When 'yield' is used in an expression we have
               no easy way to count them, so we use this specific
               instruction instead. */
            if (top->is_catch)
                emit_op(s, OP_nop); /* see is_tail_position() */
            emit_op(s, OP_nip_catch);
            /* stack: iter_obj next ret_val */
            if (top->has_iterator) {
                if (top->is_async_iterator) {
                    emit_iterator_close(s, true, true);
                } else {
                    emit_op(s, OP_rot3r);
                    emit_op(s, OP_undefined); /* dummy catch offset */
                    emit_op(s, OP_iterator_close);
                }
            } else if (top->has_using) {
                /* Dispose using variables. The return value is on TOS.
                   stack: ret_val */
                emit_op(s, OP_using_dispose_init);  /* initial error_state */
                emit_op(s, OP_dispose_scope);
                emit_u16(s, top->using_scope_level);
                emit_op(s, OP_using_dispose_end);
                /* stack: ret_val */
            } else {
                /* execute the "finally" block */
                emit_goto(s, OP_gosub, top->label_finally);
            }
        }
        top = top->prev;
    }
    if (s->cur_func->is_derived_class_constructor) {
        int label_return;

        /* 'this' can be uninitialized, so it may be accessed only if
           the derived class constructor does not return an object */
        if (hasval) {
            emit_op(s, OP_check_ctor_return);
            label_return = emit_goto(s, OP_if_false, -1);
            emit_op(s, OP_drop);
        } else {
            label_return = -1;
        }

        /* XXX: if this is not initialized, should throw the
           ReferenceError in the caller realm */
        emit_op(s, OP_scope_get_var);
        emit_atom(s, JS_ATOM_this);
        emit_u16(s, 0);

        emit_label(s, label_return);
        emit_op(s, OP_return);
    } else if (s->cur_func->func_kind != JS_FUNC_NORMAL) {
        emit_op(s, OP_return_async);
    } else {
        emit_op(s, hasval ? OP_return : OP_return_undef);
    }
}

#define DECL_MASK_FUNC  (1 << 0) /* allow normal function declaration */
/* ored with DECL_MASK_FUNC if function declarations are allowed with a label */
#define DECL_MASK_FUNC_WITH_LABEL (1 << 1)
#define DECL_MASK_OTHER (1 << 2) /* all other declarations */
#define DECL_MASK_ALL   (DECL_MASK_FUNC | DECL_MASK_FUNC_WITH_LABEL | DECL_MASK_OTHER)

static __exception int js_parse_statement_or_decl(JSParseState *s,
                                                  int decl_mask);

static __exception int js_parse_statement(JSParseState *s)
{
    return js_parse_statement_or_decl(s, 0);
}

static __exception int js_parse_block(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;

    if (js_parse_expect(s, '{'))
        return -1;
    if (s->token.val != '}') {
        BlockEnv using_be;
        int has_using_be = 0;
        int scope_level;

        push_scope(s);
        scope_level = fd->scope_level;
        for(;;) {
            if (js_parse_statement_or_decl(s, DECL_MASK_ALL))
                return -1;
            if (!has_using_be && fd->scopes[scope_level].has_using) {
                has_using_be = 1;
                push_break_entry(fd, &using_be, JS_ATOM_NULL, -1, -1, 1);
                using_be.has_using = true;
                using_be.using_scope_level = scope_level;
            }
            if (s->token.val == '}')
                break;
        }
        if (has_using_be) {
            int label_catch = fd->scopes[scope_level].using_label_catch;
            int label_end = fd->scopes[scope_level].using_label_end;

            pop_break_entry(fd);

            if (js_is_live_code(s)) {
                emit_op(s, OP_drop);  /* drop catch_offset */
                emit_op(s, OP_using_dispose_init);  /* initial error_state: no error */
                emit_op(s, OP_dispose_scope);
                emit_u16(s, scope_level);
                emit_op(s, OP_using_dispose_end);
                emit_goto(s, OP_goto, label_end);
            }

            emit_label(s, label_catch);
            /* Stack: exception_value (= initial error_state) */
            emit_op(s, OP_dispose_scope);
            emit_u16(s, scope_level);
            /* Stack: final_error_state (original or SuppressedError) */
            emit_op(s, OP_throw);

            emit_label(s, label_end);
        }
        pop_scope(s);
    }
    if (next_token(s))
        return -1;
    return 0;
}

/* allowed parse_flags: PF_IN_ACCEPTED */
static __exception int js_parse_var(JSParseState *s, int parse_flags, int tok,
                                    bool export_flag)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    JSAtom name = JS_ATOM_NULL;
    int decl_line_num = s->last_line_num, decl_col_num = s->last_col_num;

    for (;;) {
        if (s->token.val == TOK_IDENT) {
            if (s->token.u.ident.is_reserved) {
                return js_parse_error_reserved_identifier(s);
            }
            name = JS_DupAtom(ctx, s->token.u.ident.atom);
            if (name == JS_ATOM_let &&
                (tok == TOK_LET || tok == TOK_CONST || tok == TOK_USING)) {
                js_parse_error(s, "Cannot use \"let\" as an identifier here");
                goto var_error;
            }
            int using_method_idx = -1;
            if (next_token(s))
                goto var_error;
            if (js_define_var(s, name, tok))
                goto var_error;
            if (tok == TOK_USING) {
                /* Allocate a paired hidden local for the cached dispose
                   method. Must be allocated immediately after the value
                   var so OP_using_dispose can locate it at value_idx + 1.
                */
                if (s->is_module && !fd->parent && fd->scope_level == fd->body_scope) {
                    /* what other modules see if it is exported */
                    JSGlobalVar *hf = add_global_var(ctx, fd, name);
                    if (!hf)
                        goto var_error;
                    hf->is_lexical = true;
                    hf->is_const = true;
                }
                using_method_idx = add_scope_var(ctx, fd,
                                                 JS_ATOM__using_dispose_,
                                                 JS_VAR_USING_METHOD);
                if (using_method_idx < 0)
                    goto var_error;
                fd->vars[using_method_idx].is_lexical = 1;
                fd->vars[using_method_idx].is_const = 1;
            }
            if (export_flag) {
                if (!add_export_entry(s, s->cur_func->module, name, name,
                                      JS_EXPORT_TYPE_LOCAL))
                    goto var_error;
            }

            /* `let x!: T` */
            if (s->ts && s->token.val == '!' && !s->got_lf && ts_skip_token(s))
                goto var_error;
            if (ts_annotation(s))
                goto var_error;

            if (s->token.val == '=') {
                if (next_token(s))
                    goto var_error;
                if (tok == TOK_VAR) {
                    /* Must make a reference for proper `with` semantics */
                    int opcode, scope, label;
                    JSAtom name1;

                    emit_op(s, OP_scope_get_var);
                    emit_atom(s, name);
                    emit_u16(s, fd->scope_level);
                    if (get_lvalue(s, &opcode, &scope, &name1, &label, NULL, false, '=') < 0)
                        goto var_error;
                    if (js_parse_assign_expr2(s, parse_flags)) {
                        JS_FreeAtom(ctx, name1);
                        goto var_error;
                    }
                    set_object_name(s, name);
                    put_lvalue(s, opcode, scope, name1, label,
                               PUT_LVALUE_NOKEEP, false);
                } else {
                    bool init;

                    if (tok == TOK_USING) {
                        bool is_await = (parse_flags & PF_AWAIT_USING) != 0;

                        if (!fd->scopes[fd->scope_level].has_using) {
                            // first using declaration in this scope
                            fd->scopes[fd->scope_level].has_using = 1;
                            fd->scopes[fd->scope_level].using_label_catch =
                                new_label(s);
                            fd->scopes[fd->scope_level].using_label_end =
                                new_label(s);

                            emit_goto(s, OP_catch,
                                fd->scopes[fd->scope_level].using_label_catch);
                        }
                        if (is_await)
                            fd->scopes[fd->scope_level].is_await_using = 1;
                    }

                    if (js_parse_assign_expr2(s, parse_flags))
                        goto var_error;
                    if (s->ts_ns_decl != fd)
                        set_object_name(s, name);

                    if (tok == TOK_USING) {
                        emit_op(s, OP_using_check);
                        emit_u8(s, (parse_flags & PF_AWAIT_USING) != 0);
                        // stack: value method. By index, all the hidden
                        // variables have the same name
                        emit_op(s, OP_put_loc);
                        emit_u16(s, using_method_idx);
                    }

                    init = (tok == TOK_CONST || tok == TOK_LET || tok == TOK_USING);
                    if (tok == TOK_USING && s->is_module && !fd->parent &&
                        fd->scope_level == fd->body_scope) {
                        emit_op(s, OP_dup);
                        emit_op(s, OP_scope_put_var_init);
                        emit_atom(s, name);
                        emit_u16(s, 0);
                    }
                    emit_op(s, init ? OP_scope_put_var_init : OP_scope_put_var);
                    emit_atom(s, name);
                    emit_u16(s, fd->scope_level);
                }
            } else {
                if (tok == TOK_CONST || tok == TOK_USING) {
                    js_parse_error_prev_atom(s, "The constant \"%s\" must be initialized", name);
                    goto var_error;
                }
                if (tok == TOK_LET && s->ts_ns_decl != fd) {
                    /* initialize lexical variable upon entering its scope */
                    emit_op(s, OP_undefined);
                    emit_op(s, OP_scope_put_var_init);
                    emit_atom(s, name);
                    emit_u16(s, fd->scope_level);
                }
            }
            JS_FreeAtom(ctx, name);
        } else {
            int skip_bits;
            if ((s->token.val == '[' || s->token.val == '{')
            &&  js_parse_skip_parens_token(s, &skip_bits, false) == '=') {
                /* using declarations do not allow binding patterns */
                if (tok == TOK_USING) {
                    return js_parse_error(s, "binding patterns are not allowed in using declarations");
                }
                emit_op(s, OP_undefined);
                s->decl_line_num = decl_line_num;
                s->decl_col_num = decl_col_num;
                if (js_parse_destructuring_element(s, tok, false, true, skip_bits & SKIP_HAS_ELLIPSIS, true, export_flag) < 0)
                    return -1;
            } else {
                return js_parse_error(s, "variable name expected");
            }
        }
        if (s->token.val != ',')
            break;
        if (next_token(s))
            return -1;
    }
    return 0;

 var_error:
    JS_FreeAtom(ctx, name);
    return -1;
}

