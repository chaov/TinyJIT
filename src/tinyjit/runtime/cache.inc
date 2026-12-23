/* One LRU entry owns all versions of a site, including private callees.
   A compiled caller never borrows machine code from another site. */
typedef struct {
    JSRuntime *rt;
    size_t bytes;
} JITAllocation;

/* An escaped literal's cached shape holds a prototype, which can
   participate in a cycle with the bytecode. OSR and its alternate may
   also materialize a literal when a call guard fails or a poll expires. */
static void jit_mark_recipes(JSRuntime *rt, JITSite *site, JS_MarkFunc *mark_func)
{
    for (; site; site = site->next) {
        JITCode *versions[] = { site->code, site->alternate };
        for (int v = 0; v < 2; v++) {
            JITCode *code = versions[v];
            if (!code)
                continue;
            for (int i = 0; i < code->recipe_count; i++) {
                JSShape *sh = code->recipes[i].shape;
                if (sh)
                    mark_func(rt, &sh->header);
            }
        }
    }
}

static void jit_release_code(JSRuntime *rt, JITCode *code)
{
    while (code) {
        JITCode *next = code->sibling;
        if (code->children)
            jit_release_code(rt, code->children);
        for (int i = 0; i < code->field_count; i++)
            JS_FreeAtomRT(rt, code->fields[i].atom);
        for (int i = 0; i < code->path_count; i++)
            JS_FreeAtomRT(rt, code->paths[i].atom);
        for (int i = 0; i < code->recipe_count; i++)
            js_free_shape_null(rt, code->recipes[i].shape);
        sljit_free_code(code->entry, NULL);
        assert(rt->jit_mapped >= code->mapped);
        rt->jit_mapped -= code->mapped;
        rt->malloc_state.malloc_size -= code->mapped;
        rt->malloc_state.malloc_count--;
        js_free_rt(rt, code);
        code = next;
    }
}

static void jit_free_code(JSRuntime *rt, JITCode *code)
{
    rt->jit_stats.active_code_bytes -= code->bytes;
    jit_release_code(rt, code);
}

static void jit_drop_site(JSRuntime *rt, JITSite *site)
{
    /* Releasing a cached prototype can collect the owning bytecode.
       Detach everything first and never access the site afterwards. */
    JITCode *code = site->code, *alternate = site->alternate;
    if (site->lru.next)
        list_del(&site->lru);
    site->code = site->alternate = NULL;
#ifdef CONFIG_BASELINE_JIT
    site->baseline_offsets = NULL;
#endif
    site->mutable_args = 0;
    site->tried_alternate = false;
    if (code)
        jit_free_code(rt, code);
    if (alternate)
        jit_free_code(rt, alternate);
}

static inline void jit_touch_site(JSRuntime *rt, JITSite *site)
{
    if (rt->jit_lru.next != &site->lru) {
        if (site->lru.next)
            list_del(&site->lru);
        list_add(&site->lru, &rt->jit_lru);
    }
}

static bool jit_make_room(JSRuntime *rt, size_t bytes)
{
    struct list_head *it = rt->jit_lru.prev;
    if (bytes > rt->jit_cache_limit)
        return false;
    while (rt->jit_mapped > rt->jit_cache_limit - bytes) {
        if (it == &rt->jit_lru)
            return false;
        JITSite *site = list_entry(it, JITSite, lru);
        if (site->busy) {
            it = it->prev;
            continue;
        }
        /* Keep feedback, but require more work before recompiling. */
        site->cooldown = 32;
        rt->jit_stats.cache_evictions++;
        jit_drop_site(rt, site);
        it = rt->jit_lru.prev; // releasing a prototype can unlink other sites
    }
    return true;
}

void JS_SetJITCacheLimit(JSRuntime *rt, size_t bytes)
{
    rt->jit_cache_limit = bytes;
    jit_make_room(rt, 0);
}

/* The pinned SLJIT W^X allocator prepends a single sljit_uw to each mmap.
   Take the target's actual request here, after instruction sizing. */
void *js_jit_alloc_exec(size_t size, void *opaque)
{
    JITAllocation *alloc = opaque;
    JSRuntime *rt = alloc->rt;
    JSMallocState *s = &rt->malloc_state;
    size_t page = (size_t)getpagesize(), bytes;
    if (size > SIZE_MAX - sizeof(sljit_uw) - (page - 1))
        return NULL;
    bytes = (size + sizeof(sljit_uw) + page - 1) & ~(page - 1);
    if (!jit_make_room(rt, bytes) || s->malloc_size > SIZE_MAX - bytes ||
        s->malloc_size + bytes > s->malloc_limit - 1) {
        rt->jit_stats.budget_skips++;
        return NULL;
    }
    void *entry = sljit_malloc_exec(size);
    if (entry) {
        alloc->bytes = bytes;
        s->malloc_size += bytes;
        s->malloc_count++;
        rt->jit_mapped += bytes;
        if (rt->jit_mapped > rt->jit_stats.peak_mapped_bytes)
            rt->jit_stats.peak_mapped_bytes = rt->jit_mapped;
    }
    return entry;
}
