/* Part of wirch.c (MIT license, see wirch.c): compiles only inside wirch.c, which
 * includes its parts in order as one compilation unit. */
static size_t js_malloc_usable_size_unknown(const void *ptr)
{
    return 0;
}

/* With NaN boxing on 64-bit targets a JSValue keeps 48 bits of a pointer, so the arenas refuse
   memory above that: the allocation fails as out of memory instead of losing the top bits. The
   check runs once per 16 KB arena or large block, not once per object. Desktop systems hand out
   addresses below 2^47; the check is for the rare system that does not (pointer tags, 57-bit
   address spaces). */
#if defined(JS_NAN_BOXING) && JS_NAN_BOXING && INTPTR_MAX >= INT64_MAX
#define js_ptr_fits(p) (((uintptr_t)(p) >> 48) == 0)
#else
#define js_ptr_fits(p) true
#endif

/* max overhead for size >= 64: 12.5% */
static const uint16_t arena_block_sizes[JS_ARENA_BLOCK_SIZE_COUNT] = {
    16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128,
    144, 160, 176, 192, 208, 224, 240, 256,
    288, 320, 352, 384, 416, 448, 480, 512,
};

static int arena_get_size_index(size_t size)
{
    if (size <= 16)
        return 0;
    else if (size <= 128)
        return (size + 7) / 8 - 2;
    else if (size <= 256)
        return (size + 15) / 16 + 6;
    else if (size <= 512)
        return (size + 31) / 32 + 14;
    else
        return JS_ARENA_BLOCK_SIZE_COUNT;
}

static inline JSMallocBlockHeader *arena_zero_block(JSRuntime *rt)
{
    return (JSMallocBlockHeader *)rt->arena_state.zero_size_block;
}

static void js_arena_init(JSRuntime *rt)
{
    JSArenaState *s = &rt->arena_state;
    int i;
    arena_zero_block(rt)->u.block_idx = JS_ARENA_FREE_NIL;
    for (i = 0; i < JS_ARENA_BLOCK_SIZE_COUNT; i++) {
        init_list_head(&s->arena_list[i]);
        init_list_head(&s->free_arena_list[i]);
    }
}

static inline void *arena_get_block(JSArena *ar, unsigned int idx,
                                    unsigned int block_size)
{
    return ar->blocks + (size_t)idx * block_size;
}

static no_inline JSArena *arena_new(JSRuntime *rt, int block_size_idx)
{
    JSMallocBlockHeader *b;
    JSArena *ar;
    int n_blocks, block_size, i;

    block_size = arena_block_sizes[block_size_idx];
    n_blocks = (JS_ARENA_SIZE - sizeof(JSArena)) / block_size;
    ar = rt->mf.js_malloc(rt->malloc_state.opaque,
                          sizeof(JSArena) + (size_t)n_blocks * block_size);
    if (!ar)
        return NULL;
    if (unlikely(!js_ptr_fits((uint8_t *)ar + JS_ARENA_SIZE))) {
        rt->mf.js_free(rt->malloc_state.opaque, ar);
        return NULL;
    }
    ar->block_size_idx = block_size_idx;
    ar->n_blocks = n_blocks;
    ar->n_used_blocks = 0;
    ar->first_free_block = 0;
    for (i = 0; i < n_blocks - 1; i++) {
        b = arena_get_block(ar, i, block_size);
        b->u.free_next = i + 1;
        b->block_size_idx = block_size_idx;
    }
    b = arena_get_block(ar, n_blocks - 1, block_size);
    b->u.free_next = JS_ARENA_FREE_NIL;
    b->block_size_idx = block_size_idx;
    list_add(&ar->link, &rt->arena_state.arena_list[block_size_idx]);
    list_add(&ar->free_link, &rt->arena_state.free_arena_list[block_size_idx]);
    return ar;
}

static no_inline void *arena_malloc_large(JSRuntime *rt, size_t size)
{
    JSMallocBlockHeader *b;
    b = rt->mf.js_malloc(rt->malloc_state.opaque,
                         sizeof(JSMallocBlockHeader) + size);
    if (!b)
        return NULL;
    if (unlikely(!js_ptr_fits(b->user_data + size))) {
        rt->mf.js_free(rt->malloc_state.opaque, b);
        return NULL;
    }
    b->u.block_idx = JS_ARENA_FREE_NIL;
    b->block_size_idx = 0xff; /* fail safe */
    return b->user_data;
}

static no_inline void *arena_calloc_large(JSRuntime *rt, size_t size)
{
    JSMallocBlockHeader *b;
    b = rt->mf.js_calloc(rt->malloc_state.opaque, 1,
                         sizeof(JSMallocBlockHeader) + size);
    if (!b)
        return NULL;
    if (unlikely(!js_ptr_fits(b->user_data + size))) {
        rt->mf.js_free(rt->malloc_state.opaque, b);
        return NULL;
    }
    b->u.block_idx = JS_ARENA_FREE_NIL;
    b->block_size_idx = 0xff; /* fail safe */
    return b->user_data;
}

static void *js_arena_malloc(JSRuntime *rt, size_t size)
{
    size_t total_size;

    if (unlikely(size == 0))
        return arena_zero_block(rt)->user_data;
    total_size = ((size + JS_ARENA_ALIGN - 1) & ~(size_t)(JS_ARENA_ALIGN - 1)) +
        sizeof(JSMallocBlockHeader);
    if (!JS_ARENA_LARGE_BLOCKS_ONLY && total_size <= JS_ARENA_MAX_SMALL_SIZE) {
        int block_size_idx;
        unsigned int block_idx, block_size;
        JSMallocBlockHeader *b;
        JSArena *ar;
        struct list_head *el, *head;

        block_size_idx = arena_get_size_index(total_size);
        block_size = arena_block_sizes[block_size_idx];
        head = &rt->arena_state.free_arena_list[block_size_idx];
        el = head->next;
        if (unlikely(el == head)) {
            ar = arena_new(rt, block_size_idx);
            if (!ar)
                return NULL;
        } else {
            ar = list_entry(el, JSArena, free_link);
        }
        block_idx = ar->first_free_block;
        b = arena_get_block(ar, block_idx, block_size);
        ar->first_free_block = b->u.free_next;
        b->u.block_idx = block_idx;
        ar->n_used_blocks++;
        if (unlikely(ar->n_used_blocks == ar->n_blocks))
            list_del(&ar->free_link);
        return b->user_data;
    } else {
        return arena_malloc_large(rt, size);
    }
}

static void js_arena_free(JSRuntime *rt, void *ptr)
{
    JSMallocBlockHeader *b;

    if (!ptr)
        return;
    b = container_of(ptr, JSMallocBlockHeader, user_data);
    if (unlikely(b->u.block_idx == JS_ARENA_FREE_NIL)) {
        /* large or zero-size block */
        if (b == arena_zero_block(rt)) {
            /* nothing to do */
        } else {
            rt->mf.js_free(rt->malloc_state.opaque, b);
        }
    } else {
        unsigned int block_idx = b->u.block_idx;
        unsigned int block_size_idx = b->block_size_idx;
        unsigned int block_size = arena_block_sizes[block_size_idx];
        JSArena *ar = (JSArena *)((uint8_t *)b -
                                  (size_t)block_size * block_idx -
                                  sizeof(JSArena));
        b->u.free_next = ar->first_free_block;
        ar->first_free_block = block_idx;
        if (unlikely(ar->n_used_blocks == ar->n_blocks))
            list_add(&ar->free_link,
                     &rt->arena_state.free_arena_list[block_size_idx]);
        ar->n_used_blocks--;
        if (unlikely(ar->n_used_blocks == 0)) {
            /* keep the last arena of a size, so that a block allocated and freed again
               and again does not make and free an arena each time */
            struct list_head *head = &rt->arena_state.free_arena_list[block_size_idx];
            if (head->next != &ar->free_link || ar->free_link.next != head) {
                list_del(&ar->link);
                list_del(&ar->free_link);
                rt->mf.js_free(rt->malloc_state.opaque, ar);
            }
        }
    }
}

static size_t js_arena_usable_size(JSRuntime *rt, const void *ptr)
{
    const JSMallocBlockHeader *b;

    if (!ptr)
        return 0;
    b = container_of(ptr, JSMallocBlockHeader, user_data);
    if (b->u.block_idx == JS_ARENA_FREE_NIL) {
        if (b == arena_zero_block(rt)) {
            return 0;
        } else {
            size_t size = rt->mf.js_malloc_usable_size(b);
            if (size != 0)
                size -= sizeof(JSMallocBlockHeader);
            return size;
        }
    } else {
        return arena_block_sizes[b->block_size_idx] - sizeof(JSMallocBlockHeader);
    }
}

static void *js_arena_realloc(JSRuntime *rt, void *ptr, size_t size)
{
    JSMallocBlockHeader *b;

    /* js_realloc_rt already handles ptr == NULL and size == 0 */
    b = container_of(ptr, JSMallocBlockHeader, user_data);
    if (b->u.block_idx == JS_ARENA_FREE_NIL) {
        if (b == arena_zero_block(rt)) {
            return js_arena_malloc(rt, size);
        } else {
            JSMallocBlockHeader *nb;
            nb = rt->mf.js_realloc(rt->malloc_state.opaque, b,
                                   sizeof(JSMallocBlockHeader) + size);
            if (!nb)
                return NULL;
            if (unlikely(!js_ptr_fits(nb->user_data + size))) {
                /* the block moved above 2^48: move it again, below. The old block is gone, so
                   there is nothing to hand back if that fails too. */
                void *np = arena_malloc_large(rt, size);
                if (!np)
                    abort();
                {
                    JSMallocBlockHeader *h = container_of(np, JSMallocBlockHeader, user_data);
                    h->gc_obj_type = nb->gc_obj_type;
                    h->mark = nb->mark;
                    h->ref_count = nb->ref_count;
                }
                memcpy(np, nb->user_data, size);
                rt->mf.js_free(rt->malloc_state.opaque, nb);
                return np;
            }
            nb->u.block_idx = JS_ARENA_FREE_NIL;
            nb->block_size_idx = 0xff;
            return nb->user_data;
        }
    } else {
        unsigned int block_size = arena_block_sizes[b->block_size_idx];
        size_t total_size, old_usable;
        void *new_ptr;

        total_size = ((size + JS_ARENA_ALIGN - 1) & ~(size_t)(JS_ARENA_ALIGN - 1)) +
            sizeof(JSMallocBlockHeader);
        if (total_size <= block_size)
            return ptr; /* still fits the current size class */
        new_ptr = js_arena_malloc(rt, size);
        if (!new_ptr)
            return NULL;
        {
            /* carry the merged GC/refcount fields to the relocated block */
            JSMallocBlockHeader *nb = container_of(new_ptr, JSMallocBlockHeader, user_data);
            nb->gc_obj_type = b->gc_obj_type;
            nb->mark = b->mark;
            nb->ref_count = b->ref_count;
        }
        old_usable = block_size - sizeof(JSMallocBlockHeader);
        if (size > old_usable)
            size = old_usable;
        memcpy(new_ptr, ptr, size);
        js_arena_free(rt, ptr);
        return new_ptr;
    }
}

static void *js_arena_calloc(JSRuntime *rt, size_t count, size_t size)
{
    size_t n = count * size; /* overflow already checked by js_calloc_rt */
    size_t total_size = ((n + JS_ARENA_ALIGN - 1) & ~(size_t)(JS_ARENA_ALIGN - 1)) +
        sizeof(JSMallocBlockHeader);
    if (!JS_ARENA_LARGE_BLOCKS_ONLY && total_size <= JS_ARENA_MAX_SMALL_SIZE) {
        // arena memory is reused, zero it
        void *ptr = js_arena_malloc(rt, n);
        if (unlikely(!ptr))
            return NULL;
        return memset(ptr, 0, n);
    }
    return arena_calloc_large(rt, n);
}

// normally a no-op, empty arenas are freed eagerly
static void js_arena_free_all(JSRuntime *rt)
{
    JSArenaState *s = &rt->arena_state;
    struct list_head *el, *el1;
    int i;
    for (i = 0; i < JS_ARENA_BLOCK_SIZE_COUNT; i++) {
        list_for_each_safe(el, el1, &s->arena_list[i]) {
            JSArena *ar = list_entry(el, JSArena, link);
            rt->mf.js_free(rt->malloc_state.opaque, ar);
        }
        init_list_head(&s->arena_list[i]);
        init_list_head(&s->free_arena_list[i]);
    }
}

void *js_calloc_rt(JSRuntime *rt, size_t count, size_t size)
{
    void *ptr;
    JSMallocState *s;

    /* Do not allocate zero bytes: behavior is platform dependent */
    assert(count != 0 && size != 0);

    if (size > 0)
        if (unlikely(count != (count * size) / size))
            return NULL;

    s = &rt->malloc_state;
    /* When malloc_limit is 0 (unlimited), malloc_limit - 1 will be SIZE_MAX. */
    if (unlikely(s->malloc_size + (count * size) > s->malloc_limit - 1))
        return NULL;

    ptr = js_arena_calloc(rt, count, size);
    if (!ptr)
        return NULL;

    s->malloc_count++;
    s->malloc_size += js_arena_usable_size(rt, ptr) + MALLOC_OVERHEAD;
    return ptr;
}

void *js_malloc_rt(JSRuntime *rt, size_t size)
{
    void *ptr;
    JSMallocState *s;

    /* Do not allocate zero bytes: behavior is platform dependent */
    if (unlikely(size == 0))
        return NULL;

    s = &rt->malloc_state;
    /* When malloc_limit is 0 (unlimited), malloc_limit - 1 will be SIZE_MAX. */
    if (unlikely(s->malloc_size + size > s->malloc_limit - 1))
        return NULL;

    ptr = js_arena_malloc(rt, size);
    if (!ptr)
        return NULL;

    s->malloc_count++;
    s->malloc_size += js_arena_usable_size(rt, ptr) + MALLOC_OVERHEAD;
    return ptr;
}

void js_free_rt(JSRuntime *rt, void *ptr)
{
    JSMallocState *s;

    if (!ptr)
        return;

    s = &rt->malloc_state;
    size_t free_size = js_arena_usable_size(rt, ptr) + MALLOC_OVERHEAD;
    if (unlikely(free_size > s->malloc_size)) {
        printf("js_free_rt: malloc_size underflow: freeing %zu but only %zu tracked\n", free_size, s->malloc_size);
        abort();
    }
    s->malloc_count--;
    s->malloc_size -= free_size;
    js_arena_free(rt, ptr);
}

void *js_realloc_rt(JSRuntime *rt, void *ptr, size_t size)
{
    size_t old_size;
    JSMallocState *s;

    if (!ptr) {
        if (size == 0)
            return NULL;
        return js_malloc_rt(rt, size);
    }
    if (unlikely(size == 0)) {
        js_free_rt(rt, ptr);
        return NULL;
    }
    old_size = js_arena_usable_size(rt, ptr);
    s = &rt->malloc_state;
    /* When malloc_limit is 0 (unlimited), malloc_limit - 1 will be SIZE_MAX. */
    if (s->malloc_size + size - old_size > s->malloc_limit - 1)
        return NULL;

    ptr = js_arena_realloc(rt, ptr, size);
    if (!ptr)
        return NULL;

    s->malloc_size += js_arena_usable_size(rt, ptr) - old_size;
    return ptr;
}

size_t js_malloc_usable_size_rt(JSRuntime *rt, const void *ptr)
{
    return js_arena_usable_size(rt, ptr);
}

/**
 * This used to be implemented as malloc + memset, but using calloc
 * yields better performance in initial, bursty allocations, something useful
 * for QuickJS.
 *
 * More information: https://github.com/quickjs-ng/quickjs/pull/519
 */
void *js_mallocz_rt(JSRuntime *rt, size_t size)
{
    return js_calloc_rt(rt, 1, size);
}

/* Throw out of memory in case of error */
void *js_calloc(JSContext *ctx, size_t count, size_t size)
{
    void *ptr;
    ptr = js_calloc_rt(ctx->rt, count, size);
    if (unlikely(!ptr)) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return ptr;
}

/* Throw out of memory in case of error */
void *js_malloc(JSContext *ctx, size_t size)
{
    void *ptr;
    ptr = js_malloc_rt(ctx->rt, size);
    if (unlikely(!ptr)) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return ptr;
}

/* Throw out of memory in case of error */
void *js_mallocz(JSContext *ctx, size_t size)
{
    void *ptr;
    ptr = js_mallocz_rt(ctx->rt, size);
    if (unlikely(!ptr)) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return ptr;
}

void js_free(JSContext *ctx, void *ptr)
{
    js_free_rt(ctx->rt, ptr);
}

/* Throw out of memory in case of error */
void *js_realloc(JSContext *ctx, void *ptr, size_t size)
{
    void *ret;
    ret = js_realloc_rt(ctx->rt, ptr, size);
    if (unlikely(!ret && size != 0)) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return ret;
}

size_t js_malloc_usable_size(JSContext *ctx, const void *ptr)
{
    return js_malloc_usable_size_rt(ctx->rt, ptr);
}

/* Throw out of memory exception in case of error */
char *js_strndup(JSContext *ctx, const char *s, size_t n)
{
    char *ptr;
    ptr = js_malloc(ctx, n + 1);
    if (ptr) {
        memcpy(ptr, s, n);
        ptr[n] = '\0';
    }
    return ptr;
}

char *js_strdup(JSContext *ctx, const char *str)
{
    return js_strndup(ctx, str, strlen(str));
}

static no_inline int js_realloc_array(JSContext *ctx, void **parray,
                                      int elem_size, int *psize, int req_size)
{
    int new_size;
    void *new_array;
    /* XXX: potential arithmetic overflow */
    new_size = max_int(req_size, *psize * 3 / 2);
    assert(elem_size > 0 && new_size > 0);
    new_array = js_realloc(ctx, *parray, (size_t)new_size * (size_t)elem_size);
    if (!new_array)
        return -1;
    *psize = new_size;
    *parray = new_array;
    return 0;
}

/* resize the array and update its size if req_size > *psize */
static inline int js_resize_array(JSContext *ctx, void **parray, int elem_size,
                                  int *psize, int req_size)
{
    if (unlikely(req_size > *psize))
        return js_realloc_array(ctx, parray, elem_size, psize, req_size);
    else
        return 0;
}

static void *js_dbuf_realloc(void *ctx, void *ptr, size_t size)
{
    return js_realloc(ctx, ptr, size);
}

static inline void js_dbuf_init(JSContext *ctx, DynBuf *s)
{
    dbuf_init2(s, ctx, js_dbuf_realloc);
}

static inline int is_digit(int c) {
    return c >= '0' && c <= '9';
}

static inline int string_get(JSString *p, int idx) {
    return p->is_wide_char ? str16(p)[idx] : str8(p)[idx];
}

typedef struct JSClassShortDef {
    JSAtom class_name;
    JSClassFinalizer *finalizer;
    JSClassGCMark *gc_mark;
} JSClassShortDef;

static JSClassShortDef const js_std_class_def[] = {
    { JS_ATOM_Object, NULL, NULL },                             /* JS_CLASS_OBJECT */
    { JS_ATOM_Array, js_array_finalizer, js_array_mark },       /* JS_CLASS_ARRAY */
    { JS_ATOM_Error, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_ERROR */
    { JS_ATOM_Number, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_NUMBER */
    { JS_ATOM_String, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_STRING */
    { JS_ATOM_Boolean, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_BOOLEAN */
    { JS_ATOM_Symbol, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_SYMBOL */
    { JS_ATOM_Arguments, js_array_finalizer, js_array_mark },   /* JS_CLASS_ARGUMENTS */
    { JS_ATOM_Arguments, js_mapped_arguments_finalizer, js_mapped_arguments_mark }, /* JS_CLASS_MAPPED_ARGUMENTS */
    { JS_ATOM_Date, js_object_data_finalizer, js_object_data_mark }, /* JS_CLASS_DATE */
    { JS_ATOM_Object, js_module_ns_finalizer, js_module_ns_mark }, /* JS_CLASS_MODULE_NS */
    { JS_ATOM_Function, js_c_function_finalizer, js_c_function_mark }, /* JS_CLASS_C_FUNCTION */
    { JS_ATOM_Function, js_bytecode_function_finalizer, js_bytecode_function_mark }, /* JS_CLASS_BYTECODE_FUNCTION */
    { JS_ATOM_Function, js_bound_function_finalizer, js_bound_function_mark }, /* JS_CLASS_BOUND_FUNCTION */
    { JS_ATOM_Function, js_c_function_data_finalizer, js_c_function_data_mark }, /* JS_CLASS_C_FUNCTION_DATA */
    { JS_ATOM_Function, js_c_closure_finalizer, NULL},                           /* JS_CLASS_C_CLOSURE */
    { JS_ATOM_GeneratorFunction, js_bytecode_function_finalizer, js_bytecode_function_mark },  /* JS_CLASS_GENERATOR_FUNCTION */
    { JS_ATOM_ForInIterator, js_for_in_iterator_finalizer, js_for_in_iterator_mark },      /* JS_CLASS_FOR_IN_ITERATOR */
    { JS_ATOM_RegExp, js_regexp_finalizer, NULL },                              /* JS_CLASS_REGEXP */
    { JS_ATOM_ArrayBuffer, js_array_buffer_finalizer, NULL },                   /* JS_CLASS_ARRAY_BUFFER */
    { JS_ATOM_SharedArrayBuffer, js_array_buffer_finalizer, NULL },             /* JS_CLASS_SHARED_ARRAY_BUFFER */
    { JS_ATOM_Uint8ClampedArray, js_typed_array_finalizer, js_typed_array_mark }, /* JS_CLASS_UINT8C_ARRAY */
    { JS_ATOM_Int8Array, js_typed_array_finalizer, js_typed_array_mark },       /* JS_CLASS_INT8_ARRAY */
    { JS_ATOM_Uint8Array, js_typed_array_finalizer, js_typed_array_mark },      /* JS_CLASS_UINT8_ARRAY */
    { JS_ATOM_Int16Array, js_typed_array_finalizer, js_typed_array_mark },      /* JS_CLASS_INT16_ARRAY */
    { JS_ATOM_Uint16Array, js_typed_array_finalizer, js_typed_array_mark },     /* JS_CLASS_UINT16_ARRAY */
    { JS_ATOM_Int32Array, js_typed_array_finalizer, js_typed_array_mark },      /* JS_CLASS_INT32_ARRAY */
    { JS_ATOM_Uint32Array, js_typed_array_finalizer, js_typed_array_mark },     /* JS_CLASS_UINT32_ARRAY */
    { JS_ATOM_BigInt64Array, js_typed_array_finalizer, js_typed_array_mark },   /* JS_CLASS_BIG_INT64_ARRAY */
    { JS_ATOM_BigUint64Array, js_typed_array_finalizer, js_typed_array_mark },  /* JS_CLASS_BIG_UINT64_ARRAY */
    { JS_ATOM_Float16Array, js_typed_array_finalizer, js_typed_array_mark },    /* JS_CLASS_FLOAT16_ARRAY */
    { JS_ATOM_Float32Array, js_typed_array_finalizer, js_typed_array_mark },    /* JS_CLASS_FLOAT32_ARRAY */
    { JS_ATOM_Float64Array, js_typed_array_finalizer, js_typed_array_mark },    /* JS_CLASS_FLOAT64_ARRAY */
    { JS_ATOM_DataView, js_typed_array_finalizer, js_typed_array_mark },        /* JS_CLASS_DATAVIEW */
    { JS_ATOM_BigInt, js_object_data_finalizer, js_object_data_mark },      /* JS_CLASS_BIG_INT */
    { JS_ATOM_Map, js_map_finalizer, js_map_mark },             /* JS_CLASS_MAP */
    { JS_ATOM_Set, js_map_finalizer, js_map_mark },             /* JS_CLASS_SET */
    { JS_ATOM_WeakMap, js_map_finalizer, NULL },         /* JS_CLASS_WEAKMAP */
    { JS_ATOM_WeakSet, js_map_finalizer, NULL },         /* JS_CLASS_WEAKSET */
    { JS_ATOM_Iterator, NULL, NULL },                           /* JS_CLASS_ITERATOR */
    { JS_ATOM_IteratorConcat, js_iterator_concat_finalizer, js_iterator_concat_mark }, /* JS_CLASS_ITERATOR_CONCAT */
    { JS_ATOM_IteratorHelper, js_iterator_helper_finalizer, js_iterator_helper_mark }, /* JS_CLASS_ITERATOR_HELPER */
    { JS_ATOM_IteratorWrap, js_iterator_wrap_finalizer, js_iterator_wrap_mark }, /* JS_CLASS_ITERATOR_WRAP */
    { JS_ATOM_IteratorHelper, js_iterator_zip_finalizer, js_iterator_zip_mark }, /* JS_CLASS_ITERATOR_ZIP */
    { JS_ATOM_Array, js_array_from_async_finalizer, js_array_from_async_mark }, /* JS_CLASS_ARRAY_FROM_ASYNC */
    { JS_ATOM_Map_Iterator, js_map_iterator_finalizer, js_map_iterator_mark }, /* JS_CLASS_MAP_ITERATOR */
    { JS_ATOM_Set_Iterator, js_map_iterator_finalizer, js_map_iterator_mark }, /* JS_CLASS_SET_ITERATOR */
    { JS_ATOM_Array_Iterator, js_array_iterator_finalizer, js_array_iterator_mark }, /* JS_CLASS_ARRAY_ITERATOR */
    { JS_ATOM_String_Iterator, js_array_iterator_finalizer, js_array_iterator_mark }, /* JS_CLASS_STRING_ITERATOR */
    { JS_ATOM_RegExp_String_Iterator, js_regexp_string_iterator_finalizer, js_regexp_string_iterator_mark }, /* JS_CLASS_REGEXP_STRING_ITERATOR */
    { JS_ATOM_Generator, js_generator_finalizer, js_generator_mark }, /* JS_CLASS_GENERATOR */
    { JS_ATOM_DisposableStack, js_disposable_stack_finalizer, js_disposable_stack_mark }, /* JS_CLASS_DISPOSABLE_STACK */
};

static int init_class_range(JSRuntime *rt, JSClassShortDef const *tab,
                            int start, int count)
{
    JSClassDef cm_s, *cm = &cm_s;
    int i, class_id;

    for(i = 0; i < count; i++) {
        class_id = i + start;
        memset(cm, 0, sizeof(*cm));
        cm->finalizer = tab[i].finalizer;
        cm->gc_mark = tab[i].gc_mark;
        if (JS_NewClass1(rt, class_id, cm, tab[i].class_name) < 0)
            return -1;
    }
    return 0;
}

/* Uses code from LLVM project. */
static inline uintptr_t js_get_stack_pointer(void)
{
#if defined(__clang__) || defined(__GNUC__)
    return (uintptr_t)__builtin_frame_address(0);
#elif defined(_MSC_VER)
    return (uintptr_t)_AddressOfReturnAddress();
#else
    char CharOnStack = 0;
    // The volatile store here is intended to escape the local variable, to
    // prevent the compiler from optimizing CharOnStack into anything other
    // than a char on the stack.
    //
    // Tested on: MSVC 2015 - 2019, GCC 4.9 - 9, Clang 3.2 - 9, ICC 13 - 19.
    char *volatile Ptr = &CharOnStack;
    return (uintptr_t) Ptr;
#endif
}

static inline bool js_check_stack_overflow(JSRuntime *rt, size_t alloca_size)
{
    uintptr_t sp;
    sp = js_get_stack_pointer() - alloca_size;
    return unlikely(sp < rt->stack_limit);
}

static int js_random_bytes(JSRuntime *rt, void *buf, size_t len)
{
    if (!rt->random_bytes)
        return js__random_bytes(buf, len);
    if (rt->random_bytes(rt->random_opaque, buf, len))
        return -1;
    return 0;
}

static const JSMallocFunctions def_malloc_funcs;

JSRuntime *JS_NewRuntime3(const JSRuntimeOptions *options)
{
    const JSMallocFunctions *mf;
    JSRandomBytesFunc *random_bytes;
    void *opaque, *random_opaque;
    uint64_t random[3 + WYHASH_KEY_WORDS];
    JSRuntime *rt;
    JSMallocState ms;

    mf = &def_malloc_funcs;
    opaque = NULL;
    random_bytes = NULL;
    random_opaque = NULL;
    if (options) {
        if (options->version != JS_RUNTIME_OPTIONS_VERSION)
            return NULL;
        if (options->malloc_functions)
            mf = options->malloc_functions;
        opaque = options->malloc_opaque;
        random_bytes = options->random_bytes;
        random_opaque = options->random_opaque;
    }

    memset(&ms, 0, sizeof(ms));
    ms.opaque = opaque;
    ms.malloc_limit = 0;

    rt = mf->js_calloc(opaque, 1, sizeof(JSRuntime));
    if (!rt)
        return NULL;
    if (!js_ptr_fits((uint8_t *)rt + sizeof(JSRuntime))) {
        mf->js_free(opaque, rt);
        return NULL;
    }
    rt->mf = *mf;
    if (!rt->mf.js_malloc_usable_size) {
        /* use dummy function if none provided */
        rt->mf.js_malloc_usable_size = js_malloc_usable_size_unknown;
    }
    /* Inline what js_malloc_rt does since we cannot use it here. */
    ms.malloc_count++;
    ms.malloc_size += rt->mf.js_malloc_usable_size(rt) + MALLOC_OVERHEAD;
    rt->malloc_state = ms;
    js_arena_init(rt);
    rt->malloc_gc_threshold = 256 * 1024;

    init_list_head(&rt->context_list);
#ifdef QJS_ENABLE_NAPI
    init_list_head(&rt->napi_envs);
#endif
#ifdef WIRCH_JIT
    js_jit_init(rt);
#endif
    init_list_head(&rt->gc_obj_list);
    init_list_head(&rt->gc_zero_ref_count_list);
    rt->gc_phase = JS_GC_PHASE_NONE;

#ifdef ENABLE_DUMPS // JS_DUMP_LEAKS
    init_list_head(&rt->string_list);
#endif
    init_list_head(&rt->job_list);
    rt->async_context = JS_UNDEFINED;
    init_list_head(&rt->async_waiters);
    init_list_head(&rt->async_notified);

    rt->random_bytes = random_bytes;
    rt->random_opaque = random_opaque;
    if (options) {
        rt->realtime_clock = options->realtime_clock;
        rt->monotonic_clock = options->monotonic_clock;
        rt->timezone_offset = options->timezone_offset;
        rt->clock_opaque = options->clock_opaque;
    }
    if (js_random_bytes(rt, random, sizeof(random)))
        goto fail;
    // the constants make for good multipliers when the bytes are not random
    rt->shape_hash_mul[0] = (random[0] ^ 0x9E3779B97F4A7C15) | 1;
    rt->shape_hash_mul[1] = (random[1] ^ 0xC2B2AE3D27D4EB4F) | 1;
    rt->prop_hash_seed = random[2] & 0x7FFFFFFF;
    memcpy(rt->hash_key, &random[3], sizeof(rt->hash_key));

    if (JS_InitAtoms(rt))
        goto fail;

    /* create the object, array and function classes */
    if (init_class_range(rt, js_std_class_def, JS_CLASS_OBJECT,
                         countof(js_std_class_def)) < 0)
        goto fail;
    rt->class_array[JS_CLASS_ARGUMENTS].exotic = &js_arguments_exotic_methods;
    rt->class_array[JS_CLASS_MAPPED_ARGUMENTS].exotic = &js_arguments_exotic_methods;
    rt->class_array[JS_CLASS_STRING].exotic = &js_string_exotic_methods;
    rt->class_array[JS_CLASS_MODULE_NS].exotic = &js_module_ns_exotic_methods;

    rt->class_array[JS_CLASS_C_FUNCTION].call = js_call_c_function;
    rt->class_array[JS_CLASS_C_FUNCTION_DATA].call = js_call_c_function_data;
    rt->class_array[JS_CLASS_C_CLOSURE].call = js_call_c_closure;
    rt->class_array[JS_CLASS_BOUND_FUNCTION].call = js_call_bound_function;
    rt->class_array[JS_CLASS_GENERATOR_FUNCTION].call = js_call_generator_function;
    if (init_shape_hash(rt))
        goto fail;

    rt->js_class_id_alloc = JS_CLASS_INIT_COUNT;

    rt->stack_size = JS_DEFAULT_STACK_SIZE;

    JS_UpdateStackTop(rt);

    rt->current_exception = JS_UNINITIALIZED;

    return rt;
 fail:
    JS_FreeRuntime(rt);
    return NULL;
}

