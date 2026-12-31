/*
 * quickts: use before the declaration, as Bun allows it in the files that it
 * loads (JS_EVAL_FLAG_COMMONJS here; eval and scripts are not touched).
 *
 *  - A simple class at the top level of the file, in JavaScript too, moves to
 *    the start of the file: no `extends`, no decorators, no computed keys, no
 *    static block, and static fields that are literals or functions.
 *  - An enum at the top level is `undefined`, and not in its dead zone, before
 *    its declaration.
 *  - `E.A` is replaced by its value when that is known at compile time, in any
 *    scope that sees the enum E.
 *
 * `let`, `const` and the other classes keep their dead zone.
 *
 * Included from core/compiler/literals.c, a part of wirch.c.
 */

struct TSMove {
    int start, end;     /* in the bytecode of the top level function */
};

static bool ts_at_hoist_level(JSParseState *s)
{
    JSFunctionDef *fd = s->cur_func;
    return fd->ts_hoist && fd->scope_level == fd->body_scope;
}

static __exception int ts_add_move(JSParseState *s, int start)
{
    JSFunctionDef *fd = s->cur_func;

    if (js_resize_array(s->ctx, (void **)&fd->ts_moves, sizeof(fd->ts_moves[0]),
                        &fd->ts_move_size, fd->ts_move_count + 1))
        return -1;
    fd->ts_moves[fd->ts_move_count++] = (TSMove){ start, fd->byte_code.size };
    return 0;
}

/* TRUE if the code of a static field is a literal or a function */
static bool ts_is_movable_value(JSFunctionDef *fd, int pos)
{
    const uint8_t *buf = fd->byte_code.buf;
    int count = 0;

    for (; pos < fd->byte_code.size; pos += opcode_info[buf[pos]].size) {
        switch (buf[pos]) {
        case OP_source_loc:
        case OP_nop:
        case OP_set_name:
            break;
        case OP_push_i32:
        case OP_push_bigint_i32:
        case OP_push_const:
        case OP_push_atom_value:
        case OP_push_true:
        case OP_push_false:
        case OP_push_empty_string:
        case OP_null:
        case OP_fclosure:
            count++;
            break;
        default:
            return false;
        }
    }
    return count == 1;
}

/* Reorder the code of the top level function. The parser is done with it. */
static __exception int ts_apply_moves(JSContext *ctx, JSFunctionDef *fd)
{
    DynBuf *bc = &fd->byte_code;
    int i, j, pos, out;
    uint8_t *old;

    if (fd->ts_move_count == 0)
        return 0;
    old = js_malloc(ctx, bc->size);
    if (!old)
        return -1;
    memcpy(old, bc->buf, bc->size);
    out = fd->ts_top;
    for (i = 0; i < fd->ts_move_count; i++) {
        TSMove *mv = &fd->ts_moves[i];
        memcpy(bc->buf + out, old + mv->start, mv->end - mv->start);
        out += mv->end - mv->start;
    }
    pos = fd->ts_top;
    for (i = 0; i <= fd->ts_move_count; i++) {
        int end = i < fd->ts_move_count ? fd->ts_moves[i].start : (int)bc->size;
        memcpy(bc->buf + out, old + pos, end - pos);
        out += end - pos;
        if (i < fd->ts_move_count)
            pos = fd->ts_moves[i].end;
    }
    js_free(ctx, old);
    for (i = 0; i < fd->label_count; i++) {
        LabelSlot *ls = &fd->label_slots[i];
        int before = 0, after = 0, inside = -1;
        if (ls->pos < fd->ts_top)
            continue;
        for (j = 0; j < fd->ts_move_count; j++) {
            TSMove *mv = &fd->ts_moves[j];
            if (ls->pos > mv->start && ls->pos <= mv->end)
                inside = fd->ts_top + before + ls->pos - mv->start;
            before += mv->end - mv->start;
            if (mv->start >= ls->pos)
                after += mv->end - mv->start;
        }
        ls->pos = inside >= 0 ? inside : ls->pos + after;
    }
    fd->last_opcode_pos = -1;
    return 0;
}

/* The value of `name.key` as seen from the scope `level` of `fd`, or NULL if
   it is not an enum member with a known value. */
static JSValue *ts_enum_const(JSContext *ctx, JSFunctionDef *fd, int level,
                              JSAtom name, JSAtom key)
{
    TSSymbol *sym;
    int i, idx, found = -1;

    if (!ts_root(fd)->ts_hoist)
        return NULL;
    for (sym = ts_root(fd)->ts_symbols; sym; sym = sym->next) {
        if (sym->const_count && sym->name == name)
            break;
    }
    if (!sym)
        return NULL;
    for (;;) {
        for (idx = fd->scopes[level].first; idx >= 0; idx = fd->vars[idx].scope_next) {
            if (fd->vars[idx].var_name == name) {
                found = fd->vars[idx].scope_level;
                break;
            }
            if (fd->vars[idx].var_name == JS_ATOM__with_)
                return NULL;
        }
        if (found >= 0)
            break;
        if (!fd->parent) {
            found = fd->body_scope;
            break;
        }
        if (find_var(ctx, fd, name) >= 0 || fd->var_object_idx >= 0 ||
            fd->arg_var_object_idx >= 0 || (fd->is_func_expr && fd->func_name == name) ||
            (fd->ts_ns && ts_symbol_has(fd->ts_ns, name)))
            return NULL;
        level = fd->parent_scope_level;
        fd = fd->parent;
    }
    for (sym = ts_root(fd)->ts_symbols; sym; sym = sym->next) {
        if (sym->owner != fd || sym->scope_level != found ||
            sym->name != name || sym->kind != TS_SYM_ENUM)
            continue;
        for (i = 0; i < sym->const_count; i++) {
            if (sym->consts[i].key == key)
                return &sym->consts[i].value;
        }
    }
    return NULL;
}

/* `pos` follows an OP_scope_get_var. If the code there reads a property with a
   constant name, return its atom, not duplicated, and the position after it. */
static JSAtom ts_next_member(const uint8_t *buf, int pos, int end, int *pnext)
{
    JSAtom key;

    while (pos < end && (buf[pos] == OP_source_loc || buf[pos] == OP_nop))
        pos += opcode_info[buf[pos]].size;
    if (pos >= end)
        return JS_ATOM_NULL;
    if (buf[pos] == OP_get_field) {
        *pnext = pos + opcode_info[OP_get_field].size;
        return get_u32(buf + pos + 1);
    }
    if (buf[pos] != OP_push_atom_value)
        return JS_ATOM_NULL;
    key = get_u32(buf + pos + 1);
    pos += opcode_info[OP_push_atom_value].size;
    while (pos < end && (buf[pos] == OP_source_loc || buf[pos] == OP_nop))
        pos += opcode_info[buf[pos]].size;
    if (pos >= end || buf[pos] != OP_get_array_el)
        return JS_ATOM_NULL;
    *pnext = pos + opcode_info[OP_get_array_el].size;
    return key;
}

/* Scope resolution of `E.A`: write the value and return the position after the
   member, or -1. The atom of `name` stays with the caller. */
static int ts_resolve_enum_const(JSContext *ctx, JSFunctionDef *fd, JSAtom name,
                                 int level, int pos, DynBuf *bc)
{
    const uint8_t *buf = fd->byte_code.buf;
    JSAtom key;
    JSValue *pv;
    int next;

    key = ts_next_member(buf, pos, fd->byte_code.size, &next);
    if (key == JS_ATOM_NULL)
        return -1;
    pv = ts_enum_const(ctx, fd, level, name, key);
    if (!pv)
        return -1;
    if (JS_VALUE_GET_TAG(*pv) == JS_TAG_INT) {
        dbuf_putc(bc, OP_push_i32);
        dbuf_put_u32(bc, JS_VALUE_GET_INT(*pv));
    } else {
        if (js_resize_array(ctx, (void **)&fd->cpool, sizeof(fd->cpool[0]),
                            &fd->cpool_size, fd->cpool_count + 1))
            return -1;
        fd->cpool[fd->cpool_count] = js_dup(*pv);
        dbuf_putc(bc, OP_push_const);
        dbuf_put_u32(bc, fd->cpool_count++);
    }
    JS_FreeAtom(ctx, key);
    return next;
}

static JSValue ts_fold_binary(JSContext *ctx, int op, JSValueConst a, JSValueConst b)
{
    double x, y;
    int32_t i, j;

    if (!JS_IsNumber(a) || !JS_IsNumber(b)) {
        JSValue l, r;
        if (op != OP_add)
            return JS_UNDEFINED;
        l = JS_ToString(ctx, a);
        if (JS_IsException(l))
            return l;
        r = JS_ToString(ctx, b);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, l);
            return r;
        }
        return JS_ConcatString(ctx, l, r);
    }
    if (JS_ToFloat64(ctx, &x, a) || JS_ToFloat64(ctx, &y, b) ||
        JS_ToInt32(ctx, &i, a) || JS_ToInt32(ctx, &j, b))
        return JS_EXCEPTION;
    switch (op) {
    case OP_add: return js_number(x + y);
    case OP_sub: return js_number(x - y);
    case OP_mul: return js_number(x * y);
    case OP_div: return js_number(x / y);
    case OP_mod: return js_number(fmod(x, y));
    case OP_pow: return js_number(js_math_pow(x, y));
    case OP_and: return js_int32(i & j);
    case OP_or:  return js_int32(i | j);
    case OP_xor: return js_int32(i ^ j);
    case OP_shl: return js_int32((uint32_t)i << (j & 31));
    case OP_sar: return js_int32(i >> (j & 31));
    default:     return js_number((uint32_t)i >> (j & 31));
    }
}

/* The value of the initializer of an enum member, whose code starts at `pos`:
   a number or a string, or undefined if it is only known at run time. */
static JSValue ts_enum_eval(JSParseState *s, TSSymbol *sym, int pos)
{
    JSContext *ctx = s->ctx;
    JSFunctionDef *fd = s->cur_func;
    const uint8_t *buf = fd->byte_code.buf;
    int end = fd->byte_code.size, sp = 0, i, op, next;
    JSValue st[16], v, *pv;
    JSAtom name, key;
    double d;

    while (pos < end) {
        op = buf[pos];
        next = pos + opcode_info[op].size;
        v = JS_UNDEFINED;
        switch (op) {
        case OP_source_loc:
        case OP_nop:
            pos = next;
            continue;
        case OP_push_i32:
            v = js_int32(get_u32(buf + pos + 1));
            break;
        case OP_push_const:
            v = js_dup(fd->cpool[get_u32(buf + pos + 1)]);
            break;
        case OP_push_atom_value:
            v = JS_AtomToString(ctx, get_u32(buf + pos + 1));
            break;
        case OP_push_empty_string:
            v = JS_AtomToString(ctx, JS_ATOM_empty_string);
            break;
        case OP_scope_get_var:
            name = get_u32(buf + pos + 1);
            for (i = 0; i < sym->const_count; i++) {
                if (sym->consts[i].key == name)
                    v = js_dup(sym->consts[i].value);
            }
            if (!JS_IsUndefined(v))
                break;
            key = ts_next_member(buf, next, end, &next);
            if (key != JS_ATOM_NULL) {
                pv = ts_enum_const(ctx, fd, get_u16(buf + pos + 5), name, key);
                if (pv)
                    v = js_dup(*pv);
            } else if (name == JS_ATOM_NaN) {
                v = JS_NAN;
            } else if (name == JS_ATOM_Infinity) {
                v = js_float64(INFINITY);
            }
            break;
        case OP_get_field:
            if (sp > 0 && JS_IsString(st[sp - 1]) &&
                get_u32(buf + pos + 1) == JS_ATOM_length) {
                v = JS_GetProperty(ctx, st[sp - 1], JS_ATOM_length);
                JS_FreeValue(ctx, st[--sp]);
            }
            break;
        case OP_neg:
        case OP_plus:
        case OP_not:
            if (sp > 0) {
                if (JS_ToFloat64(ctx, &d, st[sp - 1])) {
                    v = JS_EXCEPTION;
                } else if (op == OP_not) {
                    JSValue n = js_number(d);
                    int32_t k;
                    v = JS_ToInt32(ctx, &k, n) ? JS_EXCEPTION : js_int32(~k);
                } else {
                    v = js_number(op == OP_neg ? -d : d);
                }
                JS_FreeValue(ctx, st[--sp]);
            }
            break;
        case OP_add: case OP_sub: case OP_mul: case OP_div: case OP_mod:
        case OP_pow: case OP_and: case OP_or: case OP_xor: case OP_shl:
        case OP_sar: case OP_shr:
            if (sp > 1) {
                v = ts_fold_binary(ctx, op, st[sp - 2], st[sp - 1]);
                JS_FreeValue(ctx, st[--sp]);
                JS_FreeValue(ctx, st[--sp]);
            }
            break;
        }
        if ((!JS_IsNumber(v) && !JS_IsString(v)) || sp == countof(st)) {
            JS_FreeValue(ctx, v);
            goto unknown;
        }
        st[sp++] = v;
        pos = next;
    }
    if (sp == 1)
        return st[0];
    v = JS_UNDEFINED;
 unknown:
    while (sp > 0)
        JS_FreeValue(ctx, st[--sp]);
    return JS_IsException(v) ? JS_EXCEPTION : JS_UNDEFINED;
}

/* Record the value of a member, which is freed */
static __exception int ts_enum_set(JSContext *ctx, TSSymbol *sym, JSAtom key, JSValue v)
{
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsException(v))
        return -1;
    if (js_resize_array(ctx, (void **)&sym->consts, sizeof(sym->consts[0]),
                        &sym->const_size, sym->const_count + 1)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    sym->consts[sym->const_count].key = JS_DupAtom(ctx, key);
    sym->consts[sym->const_count++].value = v;
    return 0;
}
