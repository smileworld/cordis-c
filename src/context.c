#include "cordis_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Values                                                                     */
/* ------------------------------------------------------------------------- */

cordis_value_t cordis_null(void) { cordis_value_t v; memset(&v, 0, sizeof(v)); v.type = CORDIS_NULL; return v; }
cordis_value_t cordis_bool(int value) { cordis_value_t v = cordis_null(); v.type = CORDIS_BOOL; v.as.b = value ? 1 : 0; return v; }
cordis_value_t cordis_int(int64_t value) { cordis_value_t v = cordis_null(); v.type = CORDIS_INT; v.as.i = value; return v; }
cordis_value_t cordis_double(double value) { cordis_value_t v = cordis_null(); v.type = CORDIS_DOUBLE; v.as.d = value; return v; }
cordis_value_t cordis_string(const char *value) { cordis_value_t v = cordis_null(); if (!value) return v; v.type = CORDIS_STRING; v.as.s = value; return v; }
cordis_value_t cordis_ptr(void *value) { cordis_value_t v = cordis_null(); if (!value) return v; v.type = CORDIS_PTR; v.as.p = value; return v; }
bool cordis_value_is_null(cordis_value_t value) { return value.type == CORDIS_NULL; }

const char *cordis_type_name(cordis_type_t type) {
    switch (type) {
        case CORDIS_NULL: return "null";
        case CORDIS_BOOL: return "boolean";
        case CORDIS_INT: return "integer";
        case CORDIS_DOUBLE: return "number";
        case CORDIS_STRING: return "string";
        case CORDIS_PTR: return "pointer";
        default: return "unknown";
    }
}

const char *cordis_disposer_call(const cordis_disposer_t *disposer) {
    if (!disposer || !disposer->fn) return NULL;
    return disposer->fn(disposer->data);
}

void cordis_disposer_clear(cordis_disposer_t *disposer) {
    if (!disposer) return;
    disposer->fn = NULL;
    disposer->data = NULL;
}

/* ------------------------------------------------------------------------- */
/* Allocation tracker and error state                                         */
/* ------------------------------------------------------------------------- */

void *app_alloc(cordis_app_t *app, size_t size) {
    void *ptr;
    if (!app || size == 0) size = 1;
    ptr = calloc(1, size);
    if (!ptr) return NULL;
    if (app->allocation_count == app->allocation_capacity) {
        size_t cap = app->allocation_capacity ? app->allocation_capacity * 2 : 64;
        void **next = (void **)realloc(app->allocations, cap * sizeof(void *));
        if (!next) { free(ptr); return NULL; }
        app->allocations = next;
        app->allocation_capacity = cap;
    }
    app->allocations[app->allocation_count++] = ptr;
    return ptr;
}

void *app_calloc(cordis_app_t *app, size_t count, size_t size) {
    if (count && size > ((size_t)-1) / count) return NULL;
    return app_alloc(app, count * size);
}

char *app_strndup(cordis_app_t *app, const char *text, size_t length) {
    char *copy;
    if (!text) return NULL;
    copy = (char *)app_alloc(app, length + 1);
    if (!copy) return NULL;
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

char *app_strdup(cordis_app_t *app, const char *text) {
    if (!text) return NULL;
    return app_strndup(app, text, strlen(text));
}

char *app_vformat(cordis_app_t *app, const char *fmt, va_list args) {
    va_list copy;
    int length;
    char *buffer;
    va_copy(copy, args);
    length = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (length < 0) return app_strdup(app, "");
    buffer = (char *)app_alloc(app, (size_t)length + 1);
    if (!buffer) return NULL;
    vsnprintf(buffer, (size_t)length + 1, fmt, args);
    return buffer;
}

char *app_format(cordis_app_t *app, const char *fmt, ...) {
    va_list args;
    char *result;
    va_start(args, fmt);
    result = app_vformat(app, fmt, args);
    va_end(args);
    return result;
}

void *app_grow(cordis_app_t *app, const void *old_items, size_t old_count, size_t new_count, size_t element_size) {
    void *next;
    if (new_count == 0) new_count = 1;
    if (element_size && new_count > ((size_t)-1) / element_size) return NULL;
    next = app_calloc(app, new_count, element_size);
    if (!next) return NULL;
    if (old_items && old_count) memcpy(next, old_items, old_count * element_size);
    return next;
}

void app_error_set(cordis_app_t *app, int code, const char *message) {
    if (!app) return;
    app->error.code = code;
    if (!message) message = "";
    strncpy(app->error.message, message, CORDIS_ERROR_CAP - 1);
    app->error.message[CORDIS_ERROR_CAP - 1] = '\0';
}

void app_error(cordis_app_t *app, int code, const char *fmt, ...) {
    char buffer[CORDIS_ERROR_CAP];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    app_error_set(app, code, buffer);
}

void app_error_clear(cordis_app_t *app) {
    if (!app) return;
    app->error.code = CORDIS_OK;
    app->error.message[0] = '\0';
}

cordis_error_state_t app_error_save(const cordis_app_t *app) {
    cordis_error_state_t state;
    if (!app) { state.code = CORDIS_OK; state.message[0] = '\0'; return state; }
    state = app->error;
    return state;
}

void app_error_restore(cordis_app_t *app, cordis_error_state_t state) {
    if (app) app->error = state;
}

/* ------------------------------------------------------------------------- */
/* Properties and contexts                                                    */
/* ------------------------------------------------------------------------- */

cordis_prop_def_t *app_find_property(cordis_app_t *app, const char *name) {
    size_t i;
    if (!app || !name) return NULL;
    for (i = 0; i < app->prop_count; i++) {
        if (strcmp(app->props[i].name, name) == 0) return &app->props[i];
    }
    return NULL;
}

cordis_prop_def_t *app_define_property(cordis_app_t *app, const char *name, cordis_prop_kind_t kind,
    cordis_ctx_t *owner, bool persistent) {
    cordis_prop_def_t *def = app_find_property(app, name);
    if (def) return def;
    if (app->prop_count == app->prop_capacity) {
        size_t cap = app->prop_capacity ? app->prop_capacity * 2 : 16;
        cordis_prop_def_t *next = (cordis_prop_def_t *)app_grow(app, app->props, app->prop_count, cap, sizeof(*next));
        if (!next) return NULL;
        app->props = next;
        app->prop_capacity = cap;
    }
    def = &app->props[app->prop_count++];
    memset(def, 0, sizeof(*def));
    def->name = app_strdup(app, name);
    def->kind = kind;
    def->owner = owner;
    def->persistent = persistent;
    return def;
}

cordis_ctx_t *ctx_create(cordis_app_t *app, cordis_ctx_t *parent, cordis_fiber_t *fiber) {
    cordis_ctx_t *ctx = (cordis_ctx_t *)app_calloc(app, 1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->app = app;
    ctx->parent = parent;
    ctx->fiber = fiber;
    return ctx;
}

bool ctx_own_property(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value) {
    cordis_ctx_t *cur = ctx;
    if (!name) return false;
    while (cur) {
        size_t i = cur->prop_count;
        while (i > 0) {
            i--;
            if (strcmp(cur->props[i].name, name) == 0) {
                if (out_value) *out_value = cur->props[i].value;
                return true;
            }
        }
        cur = cur->parent;
    }
    return false;
}

bool ctx_set_own_property(cordis_ctx_t *ctx, const char *name, cordis_value_t value) {
    cordis_ctx_t *cur = ctx;
    if (!ctx || !name) return false;
    while (cur) {
        size_t i = cur->prop_count;
        while (i > 0) {
            i--;
            if (strcmp(cur->props[i].name, name) == 0) {
                cur->props[i].value = value;
                return true;
            }
        }
        cur = cur->parent;
    }
    {
        cordis_prop_t *next = (cordis_prop_t *)app_grow(ctx->app, ctx->props, ctx->prop_count,
            ctx->prop_count + 1, sizeof(*next));
        if (!next) return false;
        ctx->props = next;
        ctx->props[ctx->prop_count].name = app_strdup(ctx->app, name);
        ctx->props[ctx->prop_count].value = value;
        ctx->prop_count++;
        return true;
    }
}

cordis_ctx_t *cordis_ctx_new(void) {
    cordis_app_t *app = (cordis_app_t *)calloc(1, sizeof(*app));
    cordis_fiber_t *fiber;
    cordis_prop_def_t *def;
    if (!app) return NULL;
    app->next_fiber_id = 1;
    app->next_realm_id = 1;
    app->next_scope_id = 1;
    app->root = ctx_create(app, NULL, NULL);
    if (!app->root) { free(app); return NULL; }
    fiber = (cordis_fiber_t *)app_calloc(app, 1, sizeof(*fiber));
    if (!fiber) {
        for (size_t i = 0; i < app->allocation_count; i++) free(app->allocations[i]);
        free(app->allocations);
        free(app);
        return NULL;
    }
    fiber->app = app;
    fiber->ctx = app->root;
    fiber->id = 0;
    fiber->state = CORDIS_FIBER_ACTIVE;
    fiber->committed_valid = true;
    app->root->fiber = fiber;
    app->root_fiber = fiber;
    events_init(&app->global_events, app, app->root, false);
    events_init(&app->registry_events, app, app->root, true);
    /* Persistent "std" namespace accessor, surviving root disposal. */
    def = app_define_property(app, "std", CORDIS_PROP_ACCESSOR, app->root, true);
    if (def) {
        def->get_fn = NULL; /* handled specially by service_ctx_get */
        def->set_fn = NULL;
        def->userdata = NULL;
    }
    return app->root;
}

int root_restart(cordis_app_t *app) {
    cordis_fiber_t *root;
    cordis_error_state_t saved;
    uint64_t old_epoch;
    if (!app || !app->root_fiber) return CORDIS_ERR_INVALID;
    root = app->root_fiber;
    saved = app_error_save(app);
    old_epoch = root->epoch;
    root->epoch++;
    /* Root is always committed; unload its children/effects and reload. */
    root->pending_has_epoch = true;
    root->pending_epoch = old_epoch;
    fiber_advance(root);
    app_error_restore(app, saved);
    return CORDIS_OK;
}

int cordis_ctx_dispose(cordis_ctx_t *ctx) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    if (ctx->parent) {
        /* Disposing a non-root context restarts its fiber. */
        if (!ctx->fiber) return CORDIS_ERR_INVALID;
        return cordis_fiber_restart(ctx->fiber);
    }
    return root_restart(ctx->app);
}

void cordis_ctx_free(cordis_ctx_t *ctx) {
    cordis_app_t *app;
    size_t i;
    if (!ctx || !ctx->app) return;
    app = ctx->app;
    if (ctx->parent) return; /* only the root context owns the application */
    if (app->freeing) return;
    root_restart(app);
    app->freeing = true;
    for (i = 0; i < app->allocation_count; i++) free(app->allocations[i]);
    free(app->allocations);
    free(app);
}

cordis_ctx_t *cordis_ctx_root(const cordis_ctx_t *ctx) { return (ctx && ctx->app) ? ctx->app->root : NULL; }
cordis_app_t *cordis_ctx_app(const cordis_ctx_t *ctx) { return ctx ? ctx->app : NULL; }
cordis_fiber_t *cordis_ctx_fiber(const cordis_ctx_t *ctx) { return ctx ? ctx->fiber : NULL; }
cordis_event_emitter_t *cordis_ctx_events(cordis_ctx_t *ctx) { return ctx && ctx->app ? &ctx->app->global_events : NULL; }
cordis_event_emitter_t *cordis_ctx_registry_events(cordis_ctx_t *ctx) { return ctx && ctx->app ? &ctx->app->registry_events : NULL; }

cordis_ctx_t *cordis_ctx_extend(cordis_ctx_t *ctx, const cordis_prop_t *props, size_t count) {
    cordis_ctx_t *child;
    size_t i;
    if (!ctx || !ctx->app) return NULL;
    child = ctx_create(ctx->app, ctx, ctx->fiber);
    if (!child) return NULL;
    for (i = 0; i < count; i++) {
        const char *name;
        cordis_value_t value;
        if (!props[i].name) continue;
        /* Values with strings are copied so the context never depends on caller storage. */
        name = app_strdup(ctx->app, props[i].name);
        value = props[i].value;
        if (value.type == CORDIS_STRING && value.as.s) value.as.s = app_strdup(ctx->app, value.as.s);
        if (name) ctx_set_own_property(child, name, value);
    }
    return child;
}

cordis_ctx_t *cordis_ctx_extend1(cordis_ctx_t *ctx, const char *name, cordis_value_t value) {
    cordis_prop_t prop;
    prop.name = name;
    prop.value = value;
    return cordis_ctx_extend(ctx, &prop, name ? 1 : 0);
}

cordis_ctx_t *cordis_ctx_isolate(cordis_ctx_t *ctx, const char *name, uint64_t label) {
    cordis_ctx_t *child;
    cordis_isolate_entry_t *next;
    cordis_isolate_entry_t *entry;
    char realm[64];
    if (!ctx || !ctx->app || !name) return NULL;
    child = ctx_create(ctx->app, ctx, ctx->fiber);
    if (!child) return NULL;
    /* The entry belongs to the derived context only; the parent stays unchanged. */
    next = (cordis_isolate_entry_t *)app_grow(ctx->app, child->isolates, child->isolate_count,
        child->isolate_count + 1, sizeof(*next));
    if (!next) return NULL;
    child->isolates = next;
    entry = &child->isolates[child->isolate_count++];
    memset(entry, 0, sizeof(*entry));
    entry->name = app_strdup(ctx->app, name);
    if (label == 0) {
        snprintf(realm, sizeof(realm), "@%llu", (unsigned long long)ctx->app->next_realm_id++);
    } else {
        snprintf(realm, sizeof(realm), "@shared-%llu", (unsigned long long)label);
    }
    entry->realm = app_strdup(ctx->app, realm);
    entry->scope = entry;
    return child;
}

cordis_ctx_t *cordis_ctx_intercept(cordis_ctx_t *ctx, const char *name, cordis_value_t value) {
    cordis_ctx_t *child;
    cordis_intercept_entry_t *next;
    cordis_intercept_entry_t *entry;
    if (!ctx || !ctx->app || !name) return NULL;
    child = ctx_create(ctx->app, ctx, ctx->fiber) ;
    if (!child) return NULL;
    /* The overlay belongs to the derived context only; the parent stays unchanged. */
    next = (cordis_intercept_entry_t *)app_grow(ctx->app, child->intercepts, child->intercept_count,
        child->intercept_count + 1, sizeof(*next));
    if (!next) return NULL;
    child->intercepts = next;
    entry = &child->intercepts[child->intercept_count++];
    entry->name = app_strdup(ctx->app, name);
    entry->value = value;
    if (value.type == CORDIS_STRING && value.as.s) entry->value.as.s = app_strdup(ctx->app, value.as.s);
    return child;
}

cordis_isolate_entry_t *ctx_isolate_entry(cordis_ctx_t *ctx, const char *name) {
    while (ctx) {
        size_t i = ctx->isolate_count;
        while (i > 0) {
            i--;
            if (strcmp(ctx->isolates[i].name, name) == 0) return &ctx->isolates[i];
        }
        ctx = ctx->parent;
    }
    return NULL;
}

const char *service_realm_for(cordis_ctx_t *ctx, const char *name, bool create) {
    cordis_isolate_entry_t *entry;
    cordis_realm_t *realm;
    if (!ctx || !ctx->app || !name) return NULL;
    entry = ctx_isolate_entry(ctx, name);
    if (entry) return entry->realm;
    realm = app_realm_get(ctx->app, name, create);
    return realm ? realm->name : NULL;
}

cordis_realm_t *app_realm_get(cordis_app_t *app, const char *name, bool create) {
    size_t i;
    if (!app || !name) return NULL;
    for (i = 0; i < app->realm_count; i++) {
        if (app->realms[i].name && strcmp(app->realms[i].name, name) == 0) return &app->realms[i];
    }
    if (!create) return NULL;
    if (app->realm_count == app->realm_capacity) {
        size_t cap = app->realm_capacity ? app->realm_capacity * 2 : 16;
        cordis_realm_t *next = (cordis_realm_t *)app_grow(app, app->realms, app->realm_count, cap, sizeof(*next));
        if (!next) return NULL;
        app->realms = next;
        app->realm_capacity = cap;
    }
    app->realms[app->realm_count].name = app_strdup(app, name);
    app->realms[app->realm_count].id = app->next_realm_id++;
    app->realms[app->realm_count].used = true;
    return &app->realms[app->realm_count++];
}

/* ------------------------------------------------------------------------- */
/* Errors                                                                     */
/* ------------------------------------------------------------------------- */

const char *cordis_ctx_error(const cordis_ctx_t *ctx) {
    return (ctx && ctx->app) ? ctx->app->error.message : "";
}

int cordis_ctx_error_code(const cordis_ctx_t *ctx) {
    return (ctx && ctx->app) ? ctx->app->error.code : CORDIS_ERR_INVALID;
}

int cordis_ctx_fail(cordis_ctx_t *ctx, const char *fmt, ...) {
    char buffer[CORDIS_ERROR_CAP];
    va_list args;
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt ? fmt : "operation failed", args);
    va_end(args);
    app_error_set(ctx->app, CORDIS_ERR_EFFECT, buffer);
    return CORDIS_ERR_EFFECT;
}

/* ------------------------------------------------------------------------- */
/* Context convenience wrappers                                               */
/* ------------------------------------------------------------------------- */

/* Service registry get/set cascade (services._events in TS): listeners wrap the
   terminal access. Arguments follow the C convention:
     "get": [ctx pointer, name string]
     "set": [ctx pointer, name string, value]
   and `next` is `cordis_event_next`. Like the TS proxy traps, the cascade only
   runs for contexts attached to a component fiber (root / fiber-less contexts keep
   the unchecked root access), and excludes own properties and accessors. */

typedef struct get_terminal_ctx {
    cordis_ctx_t *ctx;
    const char *name;
    cordis_value_t value;
    int rc;
    cordis_error_state_t err;
} get_terminal_ctx_t;

static cordis_value_t get_terminal(const cordis_value_t *args, size_t argc, void *userdata) {
    get_terminal_ctx_t *term = (get_terminal_ctx_t *)userdata;
    (void)args; (void)argc;
    term->value = cordis_null();
    term->rc = service_ctx_get(term->ctx, term->name, &term->value, true);
    term->err = app_error_save(term->ctx->app);
    return term->rc == CORDIS_OK ? term->value : cordis_null();
}

typedef struct set_terminal_ctx {
    cordis_ctx_t *ctx;
    const char *name;
    cordis_value_t value;
    int rc;
    bool called;
    cordis_error_state_t err;
} set_terminal_ctx_t;

static cordis_value_t set_terminal(const cordis_value_t *args, size_t argc, void *userdata) {
    set_terminal_ctx_t *term = (set_terminal_ctx_t *)userdata;
    (void)args; (void)argc;
    term->called = true;
    term->rc = service_ctx_set(term->ctx, term->name, term->value);
    term->err = app_error_save(term->ctx->app);
    return cordis_bool(term->rc == CORDIS_OK);
}

int cordis_ctx_get(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value) {
    cordis_prop_def_t *def;
    cordis_value_t own;
    cordis_fiber_t *fiber;
    if (out_value) *out_value = cordis_null();
    if (!ctx || !ctx->app || !name) return CORDIS_ERR_INVALID;
    fiber = ctx->fiber;
    if (!fiber || !fiber->runtime) return service_ctx_get(ctx, name, out_value, true);
    if (ctx_own_property(ctx, name, &own)) {
        if (out_value) *out_value = own;
        return CORDIS_OK;
    }
    def = app_find_property(ctx->app, name);
    if (def && def->kind == CORDIS_PROP_ACCESSOR) return service_ctx_get(ctx, name, out_value, true);
    {
        get_terminal_ctx_t term;
        cordis_value_t args[2], result = cordis_null();
        int rc;
        term.ctx = ctx;
        term.name = name;
        term.rc = CORDIS_OK;
        term.value = cordis_null();
        args[0] = cordis_ptr(ctx);
        args[1] = cordis_string(name);
        rc = cordis_events_cascade(&ctx->app->registry_events, "get", args, 2, get_terminal, &term, &result);
        if (rc != CORDIS_OK) return rc;
        if (term.rc != CORDIS_OK) { app_error_restore(ctx->app, term.err); return term.rc; }
        /* Like the TS proxy get trap, the value returned through the cascade wins:
           a short-circuiting listener replaces it, a wrapping listener transforms it. */
        if (out_value) *out_value = result;
        return CORDIS_OK;
    }
}

int cordis_ctx_get_unchecked(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value) {
    return service_ctx_get(ctx, name, out_value, false);
}

int cordis_ctx_set(cordis_ctx_t *ctx, const char *name, cordis_value_t value) {
    cordis_prop_def_t *def;
    cordis_value_t own;
    cordis_fiber_t *fiber;
    if (!ctx || !ctx->app || !name) return CORDIS_ERR_INVALID;
    fiber = ctx->fiber;
    if (!fiber || !fiber->runtime) return service_ctx_set(ctx, name, value);
    if (ctx_own_property(ctx, name, &own)) return service_ctx_set(ctx, name, value);
    def = app_find_property(ctx->app, name);
    /* Unknown properties and accessors do not enter the set cascade in TS. */
    if (!def || def->kind == CORDIS_PROP_ACCESSOR) return service_ctx_set(ctx, name, value);
    {
        set_terminal_ctx_t term;
        cordis_value_t args[3], result = cordis_null();
        int rc;
        term.ctx = ctx;
        term.name = name;
        term.value = value;
        term.rc = CORDIS_OK;
        term.called = false;
        args[0] = cordis_ptr(ctx);
        args[1] = cordis_string(name);
        args[2] = value;
        rc = cordis_events_cascade(&ctx->app->registry_events, "set", args, 3, set_terminal, &term, &result);
        if (rc != CORDIS_OK) return rc;
        if (term.called) {
            if (term.rc != CORDIS_OK) app_error_restore(ctx->app, term.err);
            return term.rc;
        }
        /* A short-circuiting listener returns a boolean like the TS proxy set trap. */
        if (result.type == CORDIS_BOOL && !result.as.b) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\"", name);
            return CORDIS_ERR_ACCESS;
        }
        return CORDIS_OK;
    }
}

int cordis_ctx_on(cordis_ctx_t *ctx, const char *name, cordis_listener_fn listener, void *userdata,
    const cordis_event_options_t *options, cordis_disposer_t *out_disposer) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return events_forward_on(ctx->app, ctx, name, listener, userdata, options, false, out_disposer);
}

int cordis_ctx_once(cordis_ctx_t *ctx, const char *name, cordis_listener_fn listener, void *userdata,
    const cordis_event_options_t *options, cordis_disposer_t *out_disposer) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return events_forward_on(ctx->app, ctx, name, listener, userdata, options, true, out_disposer);
}

int cordis_ctx_emit(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return events_emit_internal(&ctx->app->global_events, name, args, argc, NULL, NULL);
}

int cordis_ctx_emit_async(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc) {
    return cordis_ctx_emit(ctx, name, args, argc);
}

int cordis_ctx_bail(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_value_t *out_value) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return cordis_events_bail(&ctx->app->global_events, name, args, argc, out_value);
}

int cordis_ctx_bail_async(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_value_t *out_value) {
    return cordis_ctx_bail(ctx, name, args, argc, out_value);
}

int cordis_ctx_cascade(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_cascade_terminal_fn terminal_fn, void *terminal_ud, cordis_value_t *out_value) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return cordis_events_cascade(&ctx->app->global_events, name, args, argc, terminal_fn, terminal_ud, out_value);
}

int cordis_ctx_use(cordis_ctx_t *ctx, const cordis_component_t *component, cordis_value_t config,
    cordis_fiber_t **out_fiber) {
    cordis_component_t resolved;
    cordis_runtime_t *runtime = NULL;
    int rc;
    if (!ctx || !ctx->app || !component) { if (ctx && ctx->app) app_error_set(ctx->app, CORDIS_ERR_INVALID, "invalid component"); return CORDIS_ERR_INVALID; }
    rc = registry_resolve(ctx->app, component, &resolved, &runtime);
    if (rc != CORDIS_OK) {
        app_error_set(ctx->app, CORDIS_ERR_INVALID, "invalid component, expect an apply function");
        return CORDIS_ERR_INVALID;
    }
    /* Match the TS order: validate the component, then require a live fiber before registering a runtime. */
    if (!ctx->fiber || !cordis_fiber_is_live(ctx->fiber)) {
        app_error_set(ctx->app, CORDIS_ERR_NOT_LIVE, "fiber is not live");
        return CORDIS_ERR_NOT_LIVE;
    }
    if (!runtime) {
        rc = registry_create_runtime(ctx->app, &resolved, &runtime);
        if (rc != CORDIS_OK) return rc;
    }
    return fiber_spawn(ctx, runtime, config, out_fiber);
}

int cordis_ctx_plugin(cordis_ctx_t *ctx, const cordis_component_t *component, cordis_value_t config,
    cordis_fiber_t **out_fiber) {
    return cordis_ctx_use(ctx, component, config, out_fiber);
}

int cordis_ctx_inject(cordis_ctx_t *ctx, const cordis_inject_entry_t *inject, size_t inject_count,
    cordis_apply_fn apply, void *userdata, const char *name, cordis_value_t config, cordis_fiber_t **out_fiber) {
    cordis_component_t component;
    memset(&component, 0, sizeof(component));
    component.name = name;
    component.apply = apply;
    component.userdata = userdata;
    component.inject = inject;
    component.inject_count = inject_count;
    return cordis_ctx_use(ctx, &component, config, out_fiber);
}
