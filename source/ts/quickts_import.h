/*
 * quickts: import elision.
 *
 * TypeScript lets a type be imported without saying so:
 *
 *     import { Point, distance } from "./geometry";   // Point is a type
 *
 * Nothing in this file says which is which, so tsc, and every bundler after
 * it, drops the names that are never used as a value. When a statement loses
 * all of its names the module is not requested at all. `import "x"` and
 * `import {} from "x"` name nothing and always stay.
 *
 * Whether a name is used is only known once scopes are resolved (a shadowed
 * name is not a use), so the parser records every import as usual, the scope
 * resolver marks the ones it reaches, and the rest are removed here, after
 * the bytecode exists and before the module graph is looked at.
 *
 * Included from quickts.h.
 */

/* `idx` is a closure variable of the module function. The imports are the
   first ones added, in order, so both arrays share their indexes. */
static void ts_import_used(JSModuleDef *m, int idx, bool dead)
{
    if (m && idx < m->import_entries_count && m->import_entries[idx].var_idx == idx) {
        if (dead)
            m->import_entries[idx].ts_dead = true;
        else
            m->import_entries[idx].ts_used = true;
    }
}

/* A local declaration with the name of an import: the import goes away. */
static void ts_drop_shadowed_imports(JSContext *ctx, JSFunctionDef *fd)
{
    JSModuleDef *m = fd->module;
    int i, j;

    for (i = 0; i < m->import_entries_count; i++) {
        JSClosureVar *cv = &fd->closure_var[m->import_entries[i].var_idx];
        bool found = find_global_var(fd, cv->var_name) != NULL;

        for (j = 0; j < fd->var_count && !found; j++) {
            found = fd->vars[j].var_name == cv->var_name &&
                    fd->vars[j].scope_level == fd->body_scope;
        }
        if (found) {
            JS_FreeAtom(ctx, cv->var_name);
            cv->var_name = JS_ATOM_empty_string;
        }
    }
}

/* Code behind a condition that is a constant, as in `if (false) { ... }`. An
   import that is only named there keeps its module, but it is not an error if
   the module does not export the name: it is a type. */
typedef struct {
    bool enabled;
    int value;          /* the constant on the stack, or -1 */
    int end;            /* the current code is dead until there */
    int count;
    struct {
        int start, end;
    } next[16];         /* the `else` branches seen so far */
} TSDeadCode;

static JSFunctionDef *ts_root(JSFunctionDef *fd);

static void ts_dead_init(TSDeadCode *d, JSFunctionDef *fd)
{
    JSFunctionDef *root = ts_root(fd);

    d->enabled = root->ts && root->module && !fd->ts_dead;
    d->value = -1;
    d->end = 0;
    d->count = 0;
}

static bool ts_dead_step(TSDeadCode *d, JSFunctionDef *fd, int pos)
{
    const uint8_t *buf = fd->byte_code.buf;
    int i, op = buf[pos], target, label;

    for (i = 0; i < d->count; i++) {
        /* the position of a label is the one after its OP_label */
        if (d->next[i].start == pos) {
            d->end = max_int(d->end, d->next[i].end);
            d->next[i] = d->next[--d->count];
            i--;
        }
    }
    switch (op) {
    case OP_source_loc:
    case OP_dup:
        break;
    case OP_push_true:
        d->value = 1;
        break;
    case OP_push_false:
    case OP_null:
    case OP_undefined:
        d->value = 0;
        break;
    case OP_push_i32:
        d->value = get_u32(buf + pos + 1) != 0;
        break;
    case OP_lnot:
        if (d->value >= 0)
            d->value = !d->value;
        op = buf[++pos];
        if (op != OP_if_false && op != OP_if_true)
            break;
        /* the caller skips the jump when it joins the two */
        /* fall through */
    case OP_if_false:
    case OP_if_true:
        if (d->value < 0)
            break;
        target = fd->label_slots[get_u32(buf + pos + 1)].pos;
        if (target > pos && (op == OP_if_true) == d->value) {
            d->end = max_int(d->end, target);
        } else if (target > pos + 10 && buf[target - 10] == OP_goto &&
                   d->count < countof(d->next)) {
            /* the other branch, from the label to the end of the statement */
            label = get_u32(buf + target - 9);
            if (label >= 0 && label < fd->label_count &&
                fd->label_slots[label].pos > target) {
                d->next[d->count].start = target;
                d->next[d->count++].end = fd->label_slots[label].pos;
            }
        }
        d->value = -1;
        break;
    default:
        d->value = -1;
        break;
    }
    return pos < d->end;
}

/* The functions are resolved before the one that contains them. */
static void ts_mark_dead_children(JSFunctionDef *fd)
{
    const uint8_t *buf = fd->byte_code.buf;
    struct list_head *el;
    TSDeadCode dead;
    int pos;

    if (list_empty(&fd->child_list))
        return;
    if (fd->ts_dead) {
        list_for_each(el, &fd->child_list)
            list_entry(el, JSFunctionDef, link)->ts_dead = true;
        return;
    }
    ts_dead_init(&dead, fd);
    if (!dead.enabled)
        return;
    for (pos = 0; pos < fd->byte_code.size; pos += opcode_info[buf[pos]].size) {
        if (ts_dead_step(&dead, fd, pos) && buf[pos] == OP_fclosure) {
            list_for_each(el, &fd->child_list) {
                JSFunctionDef *child = list_entry(el, JSFunctionDef, link);
                if (child->parent_cpool_idx == get_u32(buf + pos + 1))
                    child->ts_dead = true;
            }
        }
    }
}

/* Remove the imports that were never used as a value. `func` is the bytecode
   of the module function. */
static int ts_elide_imports(JSContext *ctx, JSModuleDef *m, JSValueConst func)
{
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(func);
    int i, n, *map;

    if (m->req_module_entries_count == 0)
        return 0;
    for (i = 0, n = 0; i < m->import_entries_count; i++) {
        JSImportEntry *mi = &m->import_entries[i];
        if (mi->ts_used || mi->ts_dead) {
            m->req_module_entries[mi->req_module_idx].ts_needed = true;
            m->import_entries[n++] = *mi;
        } else {
            /* a direct eval may still capture the variable: leave it
               declared and never initialized */
            b->closure_var[mi->var_idx].closure_type = JS_CLOSURE_MODULE_DECL;
            JS_FreeAtom(ctx, mi->import_name);
        }
    }
    m->import_entries_count = n;

    map = js_malloc(ctx, sizeof(*map) * m->req_module_entries_count);
    if (!map)
        return -1;
    for (i = 0, n = 0; i < m->req_module_entries_count; i++) {
        JSReqModuleEntry *rme = &m->req_module_entries[i];
        map[i] = n;
        if (rme->ts_needed) {
            /* the import attributes of the imports that stay are checked
               now: tsc erases the others with their attributes */
            if (!JS_IsUndefined(rme->attributes) && ctx->rt->module_check_attrs &&
                ctx->rt->module_check_attrs(ctx, ctx->rt->module_loader_opaque, rme->attributes) < 0) {
                js_free(ctx, map);
                return -1;
            }
            m->req_module_entries[n++] = *rme;
        } else {
            JS_FreeAtom(ctx, rme->module_name);
            JS_FreeValue(ctx, rme->attributes);
        }
    }
    m->req_module_entries_count = n;
    for (i = 0; i < m->import_entries_count; i++)
        m->import_entries[i].req_module_idx = map[m->import_entries[i].req_module_idx];
    for (i = 0; i < m->export_entries_count; i++) {
        JSExportEntry *me = &m->export_entries[i];
        if (me->export_type == JS_EXPORT_TYPE_INDIRECT)
            me->u.req_module_idx = map[me->u.req_module_idx];
    }
    for (i = 0; i < m->star_export_entries_count; i++)
        m->star_export_entries[i].req_module_idx = map[m->star_export_entries[i].req_module_idx];
    js_free(ctx, map);
    return 0;
}
