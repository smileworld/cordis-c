#include "cordis_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *store_key(cordis_app_t *app, const char *realm, const char *name) {
    return app_format(app, "%s\x1f%s", realm ? realm : "", name ? name : "");
}

static int store_find_index(cordis_app_t *app, const char *realm, const char *name) {
    const char *key;
    size_t i;
    if (!app || !name) return -1;
    key = store_key(app, realm, name);
    if (!key) return -1;
    for (i = 0; i < app->store_count; i++) {
        if (strcmp(app->store[i].key, key) == 0) return (int)i;
    }
    return -1;
}

static cordis_impl_t *store_find(cordis_app_t *app, const char *realm, const char *name) {
    int index = store_find_index(app, realm, name);
    return index >= 0 ? app->store[index].impl : NULL;
}

static int store_add(cordis_app_t *app, cordis_impl_t *impl) {
    if (app->store_count == app->store_capacity) {
        size_t cap = app->store_capacity ? app->store_capacity * 2 : 16;
        cordis_store_entry_t *next = (cordis_store_entry_t *)app_grow(app, app->store, app->store_count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_NOMEM;
        app->store = next;
        app->store_capacity = cap;
    }
    app->store[app->store_count].key = store_key(app, impl->realm, impl->name);
    app->store[app->store_count].impl = impl;
    app->store_count++;
    return CORDIS_OK;
}

static void store_remove_impl(cordis_app_t *app, cordis_impl_t *impl) {
    size_t i;
    for (i = 0; i < app->store_count; i++) {
        if (app->store[i].impl == impl) {
            if (i + 1 < app->store_count) {
                memmove(&app->store[i], &app->store[i + 1], (app->store_count - i - 1) * sizeof(cordis_store_entry_t));
            }
            app->store_count--;
            break;
        }
    }
}

static void fiber_remove_provision(cordis_fiber_t *fiber, cordis_impl_t *impl) {
    size_t i;
    if (!fiber) return;
    for (i = 0; i < fiber->provision_count; i++) {
        if (fiber->provisions[i].impl == impl) {
            if (i + 1 < fiber->provision_count) {
                memmove(&fiber->provisions[i], &fiber->provisions[i + 1], (fiber->provision_count - i - 1) * sizeof(cordis_provision_t));
            }
            fiber->provision_count--;
            break;
        }
    }
}

int service_impl_for(cordis_ctx_t *ctx, const char *name, bool strict_ready, cordis_impl_t **out_impl) {
    const char *realm;
    cordis_impl_t *impl;
    if (out_impl) *out_impl = NULL;
    if (!ctx || !ctx->app || !name) return CORDIS_OK;
    realm = service_realm_for(ctx, name, false);
    if (!realm) return CORDIS_OK;
    impl = store_find(ctx->app, realm, name);
    if (!impl) return CORDIS_OK;
    if (strict_ready && (!impl->fiber || !cordis_fiber_is_ready(impl->fiber))) return CORDIS_OK;
    if (impl->check && !impl->check(ctx, impl->value, impl->check_ud)) return CORDIS_OK;
    if (out_impl) *out_impl = impl;
    return CORDIS_OK;
}

bool service_stage(cordis_fiber_t *fiber, const char *name) {
    size_t i;
    cordis_impl_t *impl = NULL;
    if (!fiber || !name) return false;
    for (i = 0; i < fiber->inject_count; i++) {
        if (strcmp(fiber->inject[i].name, name) == 0) break;
    }
    if (i >= fiber->inject_count) return false;
    (void)service_impl_for(fiber->ctx, name, true, &impl);
    if (fiber->staged[i] == impl) return false;
    fiber->staged[i] = impl;
    return true;
}

bool service_stage_all(cordis_fiber_t *fiber) {
    bool changed = false;
    size_t i;
    if (!fiber) return false;
    for (i = 0; i < fiber->inject_count; i++) {
        cordis_impl_t *impl = NULL;
        (void)service_impl_for(fiber->ctx, fiber->inject[i].name, true, &impl);
        if (fiber->staged[i] != impl) {
            fiber->staged[i] = impl;
            changed = true;
        }
    }
    return changed;
}

static bool committable_internal(cordis_fiber_t *fiber) {
    size_t i, j;
    if (!fiber) return false;
    for (i = 0; i < fiber->inject_count; i++) {
        cordis_impl_t *staged = fiber->staged[i];
        if (!staged) return false;
        if (fiber->committed_valid) {
            bool found = false;
            for (j = 0; j < fiber->committed_count; j++) {
                if (strcmp(fiber->committed[j].name, fiber->inject[i].name) == 0) {
                    if (fiber->committed[j].impl != staged) return false;
                    found = true;
                    break;
                }
            }
            if (!found) return false;
        }
    }
    return true;
}

bool service_committable(cordis_fiber_t *fiber) { return committable_internal(fiber); }

void service_commit(cordis_fiber_t *fiber) {
    cordis_binding_t *bindings;
    size_t i, count = 0;
    if (!fiber) return;
    bindings = (cordis_binding_t *)app_calloc(fiber->app, fiber->inject_count ? fiber->inject_count : 1, sizeof(*bindings));
    if (!bindings) return;
    for (i = 0; i < fiber->inject_count; i++) {
        if (!fiber->staged[i]) continue;
        bindings[count].name = fiber->inject[i].name;
        bindings[count].impl = fiber->staged[i];
        count++;
    }
    fiber->committed = bindings;
    fiber->committed_count = count;
    fiber->committed_valid = true;
}

cordis_impl_t *service_find_committed(cordis_fiber_t *fiber, const char *name) {
    size_t i;
    if (!fiber || !fiber->committed_valid) return NULL;
    for (i = 0; i < fiber->committed_count; i++) {
        if (strcmp(fiber->committed[i].name, name) == 0) return fiber->committed[i].impl;
    }
    return NULL;
}

/* Locate the admitting fiber and implementation for name from ctx. */
int service_get_impl(cordis_ctx_t *ctx, const char *name, bool allow_missing, cordis_impl_t **out_impl,
    cordis_fiber_t **out_owner_fiber) {
    cordis_fiber_t *fiber;
    const char *realm;
    cordis_isolate_entry_t *access_scope;
    if (out_impl) *out_impl = NULL;
    if (out_owner_fiber) *out_owner_fiber = NULL;
    if (!ctx || !ctx->app || !name || !ctx->fiber) return allow_missing ? CORDIS_OK : CORDIS_ERR_ACCESS;
    fiber = ctx->fiber;
    realm = service_realm_for(ctx, name, false);
    access_scope = ctx_isolate_entry(ctx, name);
    while (fiber) {
        size_t i;
        /* 1. The fiber's own provisions within the same realm. */
        for (i = 0; i < fiber->provision_count; i++) {
            cordis_impl_t *impl = fiber->provisions[i].impl;
            if (impl && impl->active && strcmp(impl->name, name) == 0 && impl->realm && realm &&
                strcmp(impl->realm, realm) == 0) {
                if (out_impl) *out_impl = impl;
                if (out_owner_fiber) *out_owner_fiber = fiber;
                return CORDIS_OK;
            }
        }
        /* 2. Isolation boundary between the accessing context and this fiber's context. */
        if (access_scope != ctx_isolate_entry(fiber->ctx, name)) return allow_missing ? CORDIS_OK : CORDIS_ERR_ACCESS;
        /* 3. Committed view, or inject declarations when not committed. */
        if (fiber->committed_valid) {
            for (i = 0; i < fiber->committed_count; i++) {
                if (strcmp(fiber->committed[i].name, name) == 0) {
                    if (out_impl) *out_impl = fiber->committed[i].impl;
                    if (out_owner_fiber) *out_owner_fiber = fiber;
                    return CORDIS_OK;
                }
            }
        } else {
            for (i = 0; i < fiber->inject_count; i++) {
                if (strcmp(fiber->inject[i].name, name) == 0) {
                    if (out_impl) *out_impl = NULL;
                    if (out_owner_fiber) *out_owner_fiber = fiber;
                    return CORDIS_OK;
                }
            }
        }
        if (!fiber->runtime) return allow_missing ? CORDIS_OK : CORDIS_ERR_ACCESS;
        fiber = fiber->parent;
    }
    return allow_missing ? CORDIS_OK : CORDIS_ERR_ACCESS;
}

/* ------------------------------------------------------------------------- */
/* Service registry notifications and events                                  */
/* ------------------------------------------------------------------------- */

typedef struct realm_filter_ctx {
    const char *name;
    const char *realm;
} realm_filter_ctx_t;

static bool service_event_filter(void *userdata, cordis_ctx_t *listener_ctx) {
    realm_filter_ctx_t *filter = (realm_filter_ctx_t *)userdata;
    const char *realm = service_realm_for(listener_ctx, filter->name, false);
    return realm && filter->realm && strcmp(realm, filter->realm) == 0;
}

void service_notify_realm(cordis_app_t *app, const char *name, const char *realm, cordis_value_t value) {
    cordis_fiber_t **fibers;
    size_t total = 0, index = 0, r, i, k;
    if (!app || !name) return;
    for (r = 0; r < app->registry.runtime_count; r++) {
        cordis_runtime_t *rt = app->registry.runtimes[r];
        if (rt) total += rt->fiber_count;
    }
    fibers = total ? (cordis_fiber_t **)calloc(total, sizeof(*fibers)) : NULL;
    if (fibers) {
        for (r = 0; r < app->registry.runtime_count; r++) {
            cordis_runtime_t *rt = app->registry.runtimes[r];
            if (!rt) continue;
            for (i = 0; i < rt->fiber_count && index < total; i++) fibers[index++] = rt->fibers[i];
        }
        for (k = 0; k < index; k++) {
            cordis_fiber_t *fiber = fibers[k];
            if (!fiber || fiber->disposed) continue;
            if (fiber->runtime == NULL) continue;
            /* The realm must match for this service. */
            if (realm) {
                const char *dependent_realm = service_realm_for(fiber->ctx, name, false);
                if (!dependent_realm || strcmp(dependent_realm, realm) != 0) continue;
            }
            fiber_notify(fiber, name);
        }
        free(fibers);
    }
    {
        realm_filter_ctx_t filter;
        cordis_value_t args[2];
        filter.name = name;
        filter.realm = realm;
        args[0] = cordis_string(name);
        args[1] = value;
        (void)events_emit_internal(&app->registry_events, "service", args, 2, service_event_filter, &filter);
    }
}

int service_notify_name(cordis_app_t *app, const char *name) {
    size_t i;
    bool emitted = false;
    if (!app || !name) return CORDIS_OK;
    for (i = 0; i < app->store_count; i++) {
        cordis_impl_t *impl = app->store[i].impl;
        if (impl && strcmp(impl->name, name) == 0) {
            service_notify_realm(app, name, impl->realm, impl->value);
            emitted = true;
            break;
        }
    }
    if (!emitted) service_notify_realm(app, name, service_realm_for(app->root, name, false), cordis_null());
    return CORDIS_OK;
}

/* ------------------------------------------------------------------------- */
/* Get / set                                                                  */
/* ------------------------------------------------------------------------- */

static void fill_std_namespace(cordis_ctx_t *ctx, cordis_value_t *out_value) {
    cordis_namespace_t *view = (cordis_namespace_t *)app_calloc(ctx->app, 1, sizeof(*view));
    if (view) {
        view->app = ctx->app;
        view->ctx = ctx;
        view->prefix = app_strdup(ctx->app, "std");
        *out_value = cordis_ptr(view);
    } else {
        *out_value = cordis_null();
    }
}

int service_ctx_get(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value, bool checked) {
    cordis_value_t value;
    cordis_prop_def_t *def;
    cordis_fiber_t *fiber;
    if (out_value) *out_value = cordis_null();
    if (!ctx || !ctx->app || !name) return CORDIS_ERR_INVALID;
    fiber = ctx->fiber;
    /* 1. Own / extended properties always win. */
    if (ctx_own_property(ctx, name, &value)) {
        if (out_value) *out_value = value;
        return CORDIS_OK;
    }
    def = app_find_property(ctx->app, name);
    /* 2. Accessors. */
    if (def && def->kind == CORDIS_PROP_ACCESSOR) {
        int rc;
        if (strcmp(name, "std") == 0 && def->get_fn == NULL) {
            fill_std_namespace(ctx, &value);
            if (out_value) *out_value = value;
            return CORDIS_OK;
        }
        if (!def->get_fn) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "property \"%s\" has no getter", name);
            return CORDIS_ERR_ACCESS;
        }
        app_error_clear(ctx->app);
        rc = def->get_fn(ctx, &value, def->userdata);
        if (rc != 0) {
            if (ctx->app->error.code == CORDIS_OK) {
                app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot get property \"%s\"", name);
            } else if (ctx->app->error.code == CORDIS_ERR_EFFECT) {
                ctx->app->error.code = CORDIS_ERR_ACCESS;
            }
            return CORDIS_ERR_ACCESS;
        }
        if (out_value) *out_value = value;
        return CORDIS_OK;
    }
    /* 3. Unknown property. */
    if (!def) {
        if (!fiber || !fiber->runtime) {
            if (out_value) *out_value = cordis_null();
            return CORDIS_OK;
        }
        app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot get property \"%s\" without inject", name);
        return CORDIS_ERR_ACCESS;
    }
    /* 4. Service property. */
    if (!checked) {
        cordis_impl_t *impl = NULL;
        if (!fiber || !fiber->runtime) {
            const char *realm = service_realm_for(ctx, name, false);
            if (realm) impl = store_find(ctx->app, realm, name);
            if (impl && out_value) *out_value = impl->value;
            return CORDIS_OK;
        }
        {
            const char *realm = service_realm_for(ctx, name, false);
            if (realm) impl = store_find(ctx->app, realm, name);
        }
        if (!impl) return CORDIS_OK;
        if (!impl->fiber || !cordis_fiber_is_ready(impl->fiber)) {
            cordis_impl_t *located = NULL;
            cordis_fiber_t *owner_fiber = NULL;
            (void)service_get_impl(ctx, name, true, &located, &owner_fiber);
            if (located != impl) return CORDIS_OK;
        }
        if (out_value) *out_value = impl->value;
        return CORDIS_OK;
    }
    if (!fiber || !fiber->runtime) {
        cordis_impl_t *impl = NULL;
        const char *realm = service_realm_for(ctx, name, false);
        if (realm) impl = store_find(ctx->app, realm, name);
        if (impl && out_value) *out_value = impl->value;
        return CORDIS_OK;
    }
    {
        cordis_impl_t *impl = NULL;
        cordis_fiber_t *owner_fiber = NULL;
        (void)service_get_impl(ctx, name, true, &impl, &owner_fiber);
        if (!owner_fiber) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot get property \"%s\" without inject", name);
            return CORDIS_ERR_ACCESS;
        }
        if (!impl) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot get required service \"%s\" in inactive context", name);
            return CORDIS_ERR_ACCESS;
        }
        if (out_value) *out_value = impl->value;
        return CORDIS_OK;
    }
}

static void app_remove_property(cordis_app_t *app, const char *name) {
    size_t i;
    if (!app || !name) return;
    for (i = 0; i < app->prop_count; i++) {
        if (strcmp(app->props[i].name, name) == 0) {
            if (app->props[i].persistent) return;
            if (i + 1 < app->prop_count) {
                memmove(&app->props[i], &app->props[i + 1], (app->prop_count - i - 1) * sizeof(cordis_prop_def_t));
            }
            app->prop_count--;
            return;
        }
    }
}

int service_ctx_set(cordis_ctx_t *ctx, const char *name, cordis_value_t value) {
    cordis_prop_def_t *def;
    cordis_fiber_t *fiber;
    cordis_value_t existing;
    if (!ctx || !ctx->app || !name) return CORDIS_ERR_INVALID;
    fiber = ctx->fiber;
    if (ctx_own_property(ctx, name, &existing)) {
        (void)ctx_set_own_property(ctx, name, value);
        return CORDIS_OK;
    }
    def = app_find_property(ctx->app, name);
    if (!def) {
        if (!fiber || !fiber->runtime) {
            (void)ctx_set_own_property(ctx, name, value);
            return CORDIS_OK;
        }
        app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\" without provide", name);
        return CORDIS_ERR_ACCESS;
    }
    if (def->kind == CORDIS_PROP_ACCESSOR) {
        int rc;
        if (!def->set_fn) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\"", name);
            return CORDIS_ERR_ACCESS;
        }
        app_error_clear(ctx->app);
        rc = def->set_fn(ctx, value, def->userdata);
        if (rc != 0) {
            if (ctx->app->error.code == CORDIS_OK) {
                app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\"", name);
            } else if (ctx->app->error.code == CORDIS_ERR_EFFECT) {
                ctx->app->error.code = CORDIS_ERR_ACCESS;
            }
            return CORDIS_ERR_ACCESS;
        }
        return CORDIS_OK;
    }
    {
        const char *realm = service_realm_for(ctx, name, false);
        cordis_impl_t *impl = realm ? store_find(ctx->app, realm, name) : NULL;
        if (!impl) {
            if (!fiber || !fiber->runtime) {
                /* Root context without a provider: behave like an extension property. */
                (void)ctx_set_own_property(ctx, name, value);
                return CORDIS_OK;
            }
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\" without provide", name);
            return CORDIS_ERR_ACCESS;
        }
        if (!fiber || impl->fiber != fiber) {
            app_error(ctx->app, CORDIS_ERR_ACCESS, "cannot set property \"%s\" in multiple fibers", name);
            return CORDIS_ERR_ACCESS;
        }
        impl->value = value;
        return CORDIS_OK;
    }
}

/* ------------------------------------------------------------------------- */
/* Provide                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct provide_binding {
    const char *name;
    cordis_value_t value;
    cordis_service_check_fn check;
    void *check_ud;
    cordis_impl_t *impl;
} provide_binding_t;

static const char *provide_cleanup(void *data) {
    provide_binding_t *binding = (provide_binding_t *)data;
    cordis_impl_t *impl = binding ? binding->impl : NULL;
    cordis_app_t *app;
    if (!impl) return NULL;
    app = impl->app;
    store_remove_impl(app, impl);
    {
        cordis_error_state_t saved = app_error_save(app);
        impl->active = false;
        service_notify_realm(app, impl->name, impl->realm, cordis_null());
        app_error_restore(app, saved);
    }
    fiber_remove_provision(impl->fiber, impl);
    return NULL;
}

static int provide_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    provide_binding_t *binding = (provide_binding_t *)userdata;
    cordis_app_t *app = ctx->app;
    cordis_prop_def_t *def;
    const char *realm;
    cordis_impl_t *existing;
    cordis_impl_t *impl;
    if (!binding->name || !binding->name[0]) return cordis_ctx_fail(ctx, "service name must not be empty");
    def = app_find_property(app, binding->name);
    if (def && def->kind != CORDIS_PROP_SERVICE) {
        return cordis_ctx_fail(ctx, "property \"%s\" is already declared as accessor", binding->name);
    }
    if (!def) {
        def = app_define_property(app, binding->name, CORDIS_PROP_SERVICE, ctx->fiber ? ctx->fiber->ctx : ctx, false);
        if (!def) return cordis_ctx_fail(ctx, "cannot allocate service property");
    }
    realm = service_realm_for(ctx, binding->name, true);
    if (!realm) return cordis_ctx_fail(ctx, "cannot resolve service realm");
    existing = store_find(app, realm, binding->name);
    if (existing) {
        return cordis_ctx_fail(ctx, "service \"%s\" has been registered at <%s>", binding->name,
            existing->fiber ? cordis_fiber_name(existing->fiber) : "root");
    }
    impl = (cordis_impl_t *)app_calloc(app, 1, sizeof(*impl));
    if (!impl) return cordis_ctx_fail(ctx, "out of memory");
    impl->app = app;
    impl->name = app_strdup(app, binding->name);
    impl->realm = app_strdup(app, realm);
    impl->value = binding->value;
    impl->ctx = ctx;
    impl->fiber = ctx->fiber;
    impl->check = binding->check;
    impl->check_ud = binding->check_ud;
    impl->active = true;
    if (store_add(app, impl) != CORDIS_OK) return cordis_ctx_fail(ctx, "out of memory");
    {
        cordis_fiber_t *fiber = ctx->fiber;
        if (fiber->provision_count % 4 == 0) {
            size_t cap = fiber->provision_count + 4;
            cordis_provision_t *next = (cordis_provision_t *)app_grow(app, fiber->provisions, fiber->provision_count, cap, sizeof(*next));
            if (!next) {
                store_remove_impl(app, impl);
                return cordis_ctx_fail(ctx, "out of memory");
            }
            fiber->provisions = next;
        }
        fiber->provisions[fiber->provision_count++].impl = impl;
    }
    binding->impl = impl;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ provide_cleanup, binding }) != CORDIS_OK) {
        store_remove_impl(app, impl);
        fiber_remove_provision(ctx->fiber, impl);
        return cordis_ctx_fail(ctx, "cannot register service cleanup");
    }
    if (cordis_fiber_is_ready(ctx->fiber)) {
        cordis_error_state_t saved = app_error_save(app);
        service_notify_realm(app, impl->name, impl->realm, impl->value);
        app_error_restore(app, saved);
    }
    return 0;
}

int cordis_ctx_provide(cordis_ctx_t *ctx, const char *name, cordis_value_t value,
    cordis_service_check_fn check, void *check_ud, cordis_disposer_t *out_disposer) {
    provide_binding_t *binding;
    if (!ctx || !ctx->app || !name) return CORDIS_ERR_INVALID;
    binding = (provide_binding_t *)app_calloc(ctx->app, 1, sizeof(*binding));
    if (!binding) return CORDIS_ERR_NOMEM;
    binding->name = app_strdup(ctx->app, name);
    binding->value = value;
    if (value.type == CORDIS_STRING && value.as.s) binding->value.as.s = app_strdup(ctx->app, value.as.s);
    binding->check = check;
    binding->check_ud = check_ud;
    return cordis_effect(ctx, provide_setup, binding, "ctx.provide()", out_disposer);
}

int cordis_ctx_provide1(cordis_ctx_t *ctx, const char *name, cordis_value_t value, cordis_disposer_t *out_disposer) {
    return cordis_ctx_provide(ctx, name, value, NULL, NULL, out_disposer);
}

/* ------------------------------------------------------------------------- */
/* Accessors, mixins and namespaces                                           */
/* ------------------------------------------------------------------------- */

typedef struct accessor_binding {
    const char *name;
    cordis_ctx_t *ctx;
    cordis_accessor_get_fn get_fn;
    cordis_accessor_set_fn set_fn;
    void *userdata;
} accessor_binding_t;

static const char *accessor_cleanup(void *data) {
    accessor_binding_t *binding = (accessor_binding_t *)data;
    if (binding) app_remove_property(binding->ctx ? binding->ctx->app : NULL, binding->name);
    return NULL;
}

static int accessor_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    accessor_binding_t *binding = (accessor_binding_t *)userdata;
    cordis_prop_def_t *def = app_find_property(ctx->app, binding->name);
    if (def) {
        return cordis_ctx_fail(ctx, "property \"%s\" is already declared as %s", binding->name,
            def->kind == CORDIS_PROP_ACCESSOR ? "accessor" : "service");
    }
    def = app_define_property(ctx->app, binding->name, CORDIS_PROP_ACCESSOR, ctx, false);
    if (!def) return cordis_ctx_fail(ctx, "cannot allocate property");
    def->get_fn = binding->get_fn;
    def->set_fn = binding->set_fn;
    def->userdata = binding->userdata;
    def->owner = ctx;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ accessor_cleanup, binding }) != CORDIS_OK)
        return cordis_ctx_fail(ctx, "cannot register accessor cleanup");
    return 0;
}

int cordis_ctx_accessor(cordis_ctx_t *ctx, const char *name, cordis_accessor_get_fn get_fn,
    cordis_accessor_set_fn set_fn, void *userdata, cordis_disposer_t *out_disposer) {
    accessor_binding_t *binding;
    if (!ctx || !ctx->app || !name || !get_fn) return CORDIS_ERR_INVALID;
    binding = (accessor_binding_t *)app_calloc(ctx->app, 1, sizeof(*binding));
    if (!binding) return CORDIS_ERR_NOMEM;
    binding->name = app_strdup(ctx->app, name);
    binding->ctx = ctx;
    binding->get_fn = get_fn;
    binding->set_fn = set_fn;
    binding->userdata = userdata;
    return cordis_effect(ctx, accessor_setup, binding, "ctx.accessor()", out_disposer);
}

typedef struct mixin_binding {
    const char *source;
    const char *alias;
    cordis_ctx_t *ctx;
    cordis_mixin_get_fn field_get;
    cordis_mixin_set_fn field_set;
    void *userdata;
} mixin_binding_t;

static int mixin_get(cordis_ctx_t *ctx, cordis_value_t *out_value, void *userdata) {
    mixin_binding_t *binding = (mixin_binding_t *)userdata;
    cordis_value_t service;
    int rc = cordis_ctx_get(ctx, binding->source, &service);
    if (rc != CORDIS_OK) return rc;
    return binding->field_get(ctx, service, out_value, binding->userdata);
}

static int mixin_set(cordis_ctx_t *ctx, cordis_value_t value, void *userdata) {
    mixin_binding_t *binding = (mixin_binding_t *)userdata;
    cordis_value_t service;
    int rc;
    if (!binding->field_set) {
        app_error(ctx->app, CORDIS_ERR_ACCESS, "property \"%s\" is read-only", binding->alias);
        return CORDIS_ERR_ACCESS;
    }
    rc = cordis_ctx_get(ctx, binding->source, &service);
    if (rc != CORDIS_OK) return rc;
    return binding->field_set(ctx, service, value, binding->userdata);
}

static const char *mixin_cleanup(void *data) {
    mixin_binding_t *binding = (mixin_binding_t *)data;
    if (binding) app_remove_property(binding->ctx ? binding->ctx->app : NULL, binding->alias);
    return NULL;
}

static int mixin_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    mixin_binding_t *binding = (mixin_binding_t *)userdata;
    cordis_prop_def_t *def = app_find_property(ctx->app, binding->alias);
    if (def) {
        return cordis_ctx_fail(ctx, "property \"%s\" is already declared as %s", binding->alias,
            def->kind == CORDIS_PROP_ACCESSOR ? "accessor" : "service");
    }
    def = app_define_property(ctx->app, binding->alias, CORDIS_PROP_ACCESSOR, ctx, false);
    if (!def) return cordis_ctx_fail(ctx, "cannot allocate property");
    def->get_fn = mixin_get;
    def->set_fn = mixin_set;
    def->userdata = binding;
    def->owner = ctx;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ mixin_cleanup, binding }) != CORDIS_OK)
        return cordis_ctx_fail(ctx, "cannot register mixin cleanup");
    return 0;
}

int cordis_ctx_mixin(cordis_ctx_t *ctx, const char *source_service, const char *alias,
    cordis_mixin_get_fn field_get, cordis_mixin_set_fn field_set, void *userdata,
    cordis_disposer_t *out_disposer) {
    mixin_binding_t *binding;
    if (!ctx || !ctx->app || !source_service || !alias || !field_get) return CORDIS_ERR_INVALID;
    binding = (mixin_binding_t *)app_calloc(ctx->app, 1, sizeof(*binding));
    if (!binding) return CORDIS_ERR_NOMEM;
    binding->source = app_strdup(ctx->app, source_service);
    binding->alias = app_strdup(ctx->app, alias);
    binding->ctx = ctx;
    binding->field_get = field_get;
    binding->field_set = field_set;
    binding->userdata = userdata;
    return cordis_effect(ctx, mixin_setup, binding, "ctx.mixin()", out_disposer);
}

typedef struct namespace_binding {
    const char *prefix;
    cordis_ctx_t *ctx;
} namespace_binding_t;

static int namespace_get(cordis_ctx_t *ctx, cordis_value_t *out_value, void *userdata) {
    namespace_binding_t *binding = (namespace_binding_t *)userdata;
    cordis_namespace_t *view = (cordis_namespace_t *)app_calloc(ctx->app, 1, sizeof(*view));
    if (!view) return CORDIS_ERR_NOMEM;
    view->app = ctx->app;
    view->ctx = ctx;
    view->prefix = binding->prefix;
    *out_value = cordis_ptr(view);
    return 0;
}

static const char *namespace_cleanup(void *data) {
    namespace_binding_t *binding = (namespace_binding_t *)data;
    if (binding) app_remove_property(binding->ctx ? binding->ctx->app : NULL, binding->prefix);
    return NULL;
}

static int namespace_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    namespace_binding_t *binding = (namespace_binding_t *)userdata;
    cordis_prop_def_t *def = app_find_property(ctx->app, binding->prefix);
    if (def) {
        return cordis_ctx_fail(ctx, "property \"%s\" is already declared", binding->prefix);
    }
    def = app_define_property(ctx->app, binding->prefix, CORDIS_PROP_ACCESSOR, ctx, false);
    if (!def) return cordis_ctx_fail(ctx, "cannot allocate property");
    def->get_fn = namespace_get;
    def->set_fn = NULL;
    def->userdata = binding;
    def->owner = ctx;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ namespace_cleanup, binding }) != CORDIS_OK)
        return cordis_ctx_fail(ctx, "cannot register namespace cleanup");
    return 0;
}

int cordis_ctx_namespace(cordis_ctx_t *ctx, const char *prefix, cordis_disposer_t *out_disposer) {
    namespace_binding_t *binding;
    if (!ctx || !ctx->app || !prefix || !prefix[0]) return CORDIS_ERR_INVALID;
    binding = (namespace_binding_t *)app_calloc(ctx->app, 1, sizeof(*binding));
    if (!binding) return CORDIS_ERR_NOMEM;
    binding->prefix = app_strdup(ctx->app, prefix);
    binding->ctx = ctx;
    return cordis_effect(ctx, namespace_setup, binding, "ctx.namespace()", out_disposer);
}

int cordis_namespace_get(cordis_ctx_t *ctx, const char *prefix, const char *key, cordis_value_t *out_value) {
    char *full;
    int rc;
    if (!ctx || !ctx->app || !prefix || !key) return CORDIS_ERR_INVALID;
    full = app_format(ctx->app, "%s:%s", prefix, key);
    if (!full) return CORDIS_ERR_NOMEM;
    rc = cordis_ctx_get(ctx, full, out_value);
    return rc;
}

int cordis_namespace_set(cordis_ctx_t *ctx, const char *prefix, const char *key, cordis_value_t value) {
    char *full;
    int rc;
    if (!ctx || !ctx->app || !prefix || !key) return CORDIS_ERR_INVALID;
    full = app_format(ctx->app, "%s:%s", prefix, key);
    if (!full) return CORDIS_ERR_NOMEM;
    rc = cordis_ctx_set(ctx, full, value);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Intercept metadata resolution                                              */
/* ------------------------------------------------------------------------- */

int cordis_ctx_resolve_intercept_ex(cordis_ctx_t *use_ctx, cordis_ctx_t *def_ctx, const char *name,
    cordis_merge_fn merge, void *merge_ud, cordis_value_t *out_value) {
    cordis_value_t *values;
    size_t count = 0, cap = 8;
    cordis_impl_t *impl = NULL;
    cordis_fiber_t *owner_fiber = NULL;
    cordis_ctx_t **chain = NULL;
    size_t chain_count = 0, i;
    int rc = CORDIS_OK;
    if (out_value) *out_value = cordis_null();
    if (!use_ctx || !use_ctx->app || !def_ctx || !name) return CORDIS_ERR_INVALID;
    values = (cordis_value_t *)calloc(cap, sizeof(*values));
    if (!values) return CORDIS_ERR_NOMEM;
    /* 1. Inject metadata of the admitting fiber (if locate resolves through a fiber binding).
       A fiber that provides the service itself admits through its own provision, which
       carries no inject metadata (mirrors Service.ts resolveIntercept + locate()). */
    (void)service_get_impl(def_ctx, name, true, &impl, &owner_fiber);
    if (owner_fiber && impl) {
        size_t p;
        for (p = 0; p < owner_fiber->provision_count; p++) {
            if (owner_fiber->provisions[p].impl == impl) { owner_fiber = NULL; break; }
        }
    }
    if (owner_fiber) {
        size_t k;
        for (k = 0; k < owner_fiber->inject_count; k++) {
            if (strcmp(owner_fiber->inject[k].name, name) == 0) {
                cordis_value_t meta = owner_fiber->inject[k].config;
                if (meta.type != CORDIS_NULL) values[count++] = meta;
                break;
            }
        }
    }
    /* 2. Intercept overlays from outer to inner. */
    {
        cordis_ctx_t *cur = use_ctx;
        while (cur) { chain_count++; cur = cur->parent; }
        chain = chain_count ? (cordis_ctx_t **)calloc(chain_count, sizeof(*chain)) : NULL;
        if (chain) {
            cur = use_ctx;
            for (i = 0; i < chain_count; i++) { chain[i] = cur; cur = cur->parent; }
            /* chain[0] is innermost; walk from outermost (chain_count-1) down to 0. */
            for (i = chain_count; i > 0; i--) {
                cordis_ctx_t *node = chain[i - 1];
                size_t k;
                for (k = 0; k < node->intercept_count; k++) {
                    if (strcmp(node->intercepts[k].name, name) == 0) {
                        if (count == cap) {
                            size_t next_cap = cap * 2;
                            cordis_value_t *next = (cordis_value_t *)realloc(values, next_cap * sizeof(*next));
                            if (!next) { rc = CORDIS_ERR_NOMEM; goto done; }
                            values = next;
                            cap = next_cap;
                        }
                        values[count++] = node->intercepts[k].value;
                    }
                }
            }
        }
        free(chain);
        chain = NULL;
    }
    if (merge) {
        if (out_value) *out_value = merge(values, count, merge_ud);
    } else if (out_value) {
        *out_value = count ? values[count - 1] : cordis_null();
    }
done:
    free(chain);
    free(values);
    return rc;
}

int cordis_ctx_resolve_intercept(cordis_ctx_t *ctx, const char *name, cordis_merge_fn merge,
    void *merge_ud, cordis_value_t *out_value) {
    return cordis_ctx_resolve_intercept_ex(ctx, ctx, name, merge, merge_ud, out_value);
}
