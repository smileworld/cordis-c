#include "cordis_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Built-in validators                                                        */
/* ------------------------------------------------------------------------- */

static int validation_fail(char *errbuf, size_t errcap, const char *message) {
    if (errbuf && errcap) {
        strncpy(errbuf, message, errcap - 1);
        errbuf[errcap - 1] = '\0';
    }
    return 1;
}

int cordis_validate_int_range(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata) {
    cordis_int_range_t *range = (cordis_int_range_t *)userdata;
    int64_t min = range ? range->min : INT64_MIN;
    int64_t max = range ? range->max : INT64_MAX;
    if (raw.type != CORDIS_INT) return validation_fail(errbuf, errcap, "expected an integer config");
    if (raw.as.i < min || raw.as.i > max) {
        char buffer[160];
        snprintf(buffer, sizeof(buffer), "config integer %lld is out of range [%lld, %lld]",
            (long long)raw.as.i, (long long)min, (long long)max);
        return validation_fail(errbuf, errcap, buffer);
    }
    if (out) *out = raw;
    return 0;
}

int cordis_validate_string(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata) {
    (void)userdata;
    if (raw.type != CORDIS_STRING) return validation_fail(errbuf, errcap, "expected a string config");
    if (out) *out = raw;
    return 0;
}

int cordis_validate_pointer(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata) {
    (void)userdata;
    if (raw.type != CORDIS_PTR || raw.as.p == NULL) return validation_fail(errbuf, errcap, "expected a pointer config");
    if (out) *out = raw;
    return 0;
}

int cordis_validate_non_null(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata) {
    (void)userdata;
    if (raw.type == CORDIS_NULL) return validation_fail(errbuf, errcap, "config must not be null");
    if (out) *out = raw;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Registry helpers                                                           */
/* ------------------------------------------------------------------------- */

static cordis_component_t copy_descriptor(cordis_app_t *app, const cordis_component_t *source) {
    cordis_component_t copy;
    size_t i;
    memset(&copy, 0, sizeof(copy));
    if (!source) return copy;
    copy.name = source->name ? app_strdup(app, source->name) : NULL;
    copy.apply = source->apply;
    copy.userdata = source->userdata;
    copy.validate = source->validate;
    copy.validate_ud = source->validate_ud;
    copy.inject_count = source->inject_count;
    if (source->inject_count && source->inject) {
        cordis_inject_entry_t *entries = (cordis_inject_entry_t *)app_calloc(app, source->inject_count, sizeof(*entries));
        if (entries) {
            for (i = 0; i < source->inject_count; i++) {
                entries[i].name = app_strdup(app, source->inject[i].name ? source->inject[i].name : "");
                entries[i].config = source->inject[i].config;
            }
            copy.inject = entries;
        } else {
            copy.inject_count = 0;
        }
    }
    return copy;
}

cordis_runtime_t *registry_find_runtime(cordis_app_t *app, cordis_apply_fn apply, void *userdata) {
    size_t i;
    if (!app) return NULL;
    for (i = 0; i < app->registry.runtime_count; i++) {
        cordis_runtime_t *rt = app->registry.runtimes[i];
        if (rt && rt->registered && rt->apply == apply && rt->userdata == userdata) return rt;
    }
    return NULL;
}

static cordis_alias_t *registry_find_alias(cordis_app_t *app, cordis_apply_fn apply, void *userdata) {
    size_t i;
    if (!app) return NULL;
    for (i = 0; i < app->registry.alias_count; i++) {
        if (app->registry.aliases[i].apply == apply && app->registry.aliases[i].userdata == userdata) {
            return &app->registry.aliases[i];
        }
    }
    return NULL;
}

static void registry_add_alias(cordis_app_t *app, cordis_apply_fn old_apply, void *old_ud, const cordis_component_t *new_component) {
    cordis_alias_t *alias = registry_find_alias(app, old_apply, old_ud);
    if (!alias) {
        if (app->registry.alias_count == app->registry.alias_capacity) {
            size_t cap = app->registry.alias_capacity ? app->registry.alias_capacity * 2 : 8;
            cordis_alias_t *next = (cordis_alias_t *)app_grow(app, app->registry.aliases, app->registry.alias_count, cap, sizeof(*next));
            if (!next) return;
            app->registry.aliases = next;
            app->registry.alias_capacity = cap;
        }
        alias = &app->registry.aliases[app->registry.alias_count++];
        memset(alias, 0, sizeof(*alias));
        alias->apply = old_apply;
        alias->userdata = old_ud;
    }
    alias->descriptor = copy_descriptor(app, new_component);
}

static void registry_remove_alias(cordis_app_t *app, cordis_apply_fn apply, void *userdata) {
    size_t i;
    for (i = 0; i < app->registry.alias_count; i++) {
        if (app->registry.aliases[i].apply == apply && app->registry.aliases[i].userdata == userdata) {
            if (i + 1 < app->registry.alias_count) {
                memmove(&app->registry.aliases[i], &app->registry.aliases[i + 1],
                    (app->registry.alias_count - i - 1) * sizeof(cordis_alias_t));
            }
            app->registry.alias_count--;
            return;
        }
    }
}

int registry_resolve(cordis_app_t *app, const cordis_component_t *component, cordis_component_t *out_resolved,
    cordis_runtime_t **out_runtime) {
    cordis_component_t current;
    cordis_alias_t *alias;
    int guard = 0;
    if (out_runtime) *out_runtime = NULL;
    if (!app || !component || !component->apply) return CORDIS_ERR_INVALID;
    current = *component;
    while ((alias = registry_find_alias(app, current.apply, current.userdata)) != NULL && guard++ < 256) {
        current = alias->descriptor;
    }
    if (!current.apply) return CORDIS_ERR_INVALID;
    if (out_resolved) *out_resolved = current;
    if (out_runtime) *out_runtime = registry_find_runtime(app, current.apply, current.userdata);
    return CORDIS_OK;
}

int registry_create_runtime(cordis_app_t *app, const cordis_component_t *component, cordis_runtime_t **out_runtime) {
    cordis_runtime_t *runtime;
    if (out_runtime) *out_runtime = NULL;
    if (!app || !component || !component->apply) return CORDIS_ERR_INVALID;
    runtime = registry_find_runtime(app, component->apply, component->userdata);
    if (runtime) { if (out_runtime) *out_runtime = runtime; return CORDIS_OK; }
    runtime = (cordis_runtime_t *)app_calloc(app, 1, sizeof(*runtime));
    if (!runtime) return CORDIS_ERR_NOMEM;
    runtime->app = app;
    runtime->name = component->name ? app_strdup(app, component->name) : NULL;
    runtime->apply = component->apply;
    runtime->userdata = component->userdata;
    runtime->validate = component->validate;
    runtime->validate_ud = component->validate_ud;
    runtime->inject_count = component->inject_count;
    if (component->inject_count && component->inject) {
        size_t i;
        runtime->inject = (cordis_inject_entry_t *)app_calloc(app, component->inject_count, sizeof(*runtime->inject));
        if (!runtime->inject) return CORDIS_ERR_NOMEM;
        for (i = 0; i < component->inject_count; i++) {
            runtime->inject[i].name = app_strdup(app, component->inject[i].name ? component->inject[i].name : "");
            runtime->inject[i].config = component->inject[i].config;
        }
    }
    runtime->registered = true;
    if (app->registry.runtime_count == app->registry.runtime_capacity) {
        size_t cap = app->registry.runtime_capacity ? app->registry.runtime_capacity * 2 : 8;
        cordis_runtime_t **next = (cordis_runtime_t **)app_grow(app, app->registry.runtimes,
            app->registry.runtime_count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_NOMEM;
        app->registry.runtimes = next;
        app->registry.runtime_capacity = cap;
    }
    app->registry.runtimes[app->registry.runtime_count++] = runtime;
    if (out_runtime) *out_runtime = runtime;
    return CORDIS_OK;
}

void registry_unregister_runtime(cordis_runtime_t *runtime) {
    cordis_app_t *app;
    size_t i;
    if (!runtime || !runtime->registered) return;
    app = runtime->app;
    runtime->registered = false;
    for (i = 0; i < app->registry.runtime_count; i++) {
        if (app->registry.runtimes[i] == runtime) {
            app->registry.runtimes[i] = NULL;
            break;
        }
    }
}

void registry_emit(cordis_app_t *app, const char *name, size_t argc, ...) {
    cordis_value_t args[8];
    va_list ap;
    size_t i;
    cordis_error_state_t saved;
    if (!app || !name) return;
    saved = app_error_save(app);
    if (argc > 8) argc = 8;
    va_start(ap, argc);
    for (i = 0; i < argc; i++) args[i] = va_arg(ap, cordis_value_t);
    va_end(ap);
    (void)events_emit_internal(&app->registry_events, name, args, argc, NULL, NULL);
    app_error_restore(app, saved);
}

int cordis_registry_on(cordis_ctx_t *ctx, const char *event, cordis_listener_fn listener, void *userdata,
    const cordis_event_options_t *options, cordis_disposer_t *out_disposer) {
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    return events_on_owned(&ctx->app->registry_events, ctx, event, listener, userdata, options, false, out_disposer);
}

/* ------------------------------------------------------------------------- */
/* Registry queries                                                           */
/* ------------------------------------------------------------------------- */

cordis_runtime_t *cordis_registry_get(const cordis_ctx_t *ctx, const cordis_component_t *component) {
    cordis_runtime_t *runtime = NULL;
    if (!ctx || !ctx->app || !component) return NULL;
    if (registry_resolve(ctx->app, component, NULL, &runtime) != CORDIS_OK) return NULL;
    return runtime;
}

bool cordis_registry_has(const cordis_ctx_t *ctx, const cordis_component_t *component) {
    return cordis_registry_get(ctx, component) != NULL;
}

size_t cordis_registry_count(const cordis_ctx_t *ctx) {
    size_t i, count = 0;
    cordis_app_t *app;
    if (!ctx || !ctx->app) return 0;
    app = ctx->app;
    for (i = 0; i < app->registry.runtime_count; i++) {
        cordis_runtime_t *runtime = app->registry.runtimes[i];
        if (runtime && runtime->registered) count++;
    }
    return count;
}

cordis_runtime_t *cordis_registry_at(const cordis_ctx_t *ctx, size_t index) {
    size_t i, seen = 0;
    cordis_app_t *app;
    if (!ctx || !ctx->app) return NULL;
    app = ctx->app;
    for (i = 0; i < app->registry.runtime_count; i++) {
        cordis_runtime_t *runtime = app->registry.runtimes[i];
        if (!runtime || !runtime->registered) continue;
        if (seen == index) return runtime;
        seen++;
    }
    return NULL;
}

const char *cordis_runtime_name(const cordis_runtime_t *runtime) {
    return runtime ? runtime->name : NULL;
}

size_t cordis_runtime_fiber_count(const cordis_runtime_t *runtime) {
    return runtime ? runtime->fiber_count : 0;
}

cordis_fiber_t *cordis_runtime_fiber(const cordis_runtime_t *runtime, size_t index) {
    if (!runtime || index >= runtime->fiber_count) return NULL;
    return runtime->fibers[index];
}

/* ------------------------------------------------------------------------- */
/* Replace                                                                    */
/* ------------------------------------------------------------------------- */

static int runtime_add_fiber_ref(cordis_runtime_t *runtime, cordis_fiber_t *fiber) {
    size_t i;
    for (i = 0; i < runtime->fiber_count; i++) if (runtime->fibers[i] == fiber) return CORDIS_OK;
    if (runtime->fiber_count == runtime->fiber_capacity) {
        size_t cap = runtime->fiber_capacity ? runtime->fiber_capacity * 2 : 4;
        cordis_fiber_t **next = (cordis_fiber_t **)app_grow(runtime->app, runtime->fibers, runtime->fiber_count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_NOMEM;
        runtime->fibers = next;
        runtime->fiber_capacity = cap;
    }
    runtime->fibers[runtime->fiber_count++] = fiber;
    return CORDIS_OK;
}

static void replace_revalidate_pending(cordis_fiber_t *fiber) {
    cordis_value_t validated;
    char err[256];
    if (!fiber->pending_update) return;
    if (fiber_validate_raw(fiber, fiber->pending_raw, &validated, err, sizeof(err)) != 0) {
        fiber->pending_update = false;
    } else {
        fiber->pending_value = validated;
        if (validated.type == CORDIS_STRING && validated.as.s) fiber->pending_value.as.s = app_strdup(fiber->app, validated.as.s);
    }
}

int cordis_registry_replace(cordis_ctx_t *ctx, const cordis_component_t *old_component,
    const cordis_component_t *new_component, size_t *out_replaced) {
    cordis_app_t *app;
    cordis_component_t old_resolved;
    cordis_component_t new_component_resolved;
    cordis_runtime_t *old_runtime = NULL;
    cordis_runtime_t *target = NULL;
    cordis_component_t new_copy;
    cordis_fiber_t **fibers = NULL;
    size_t fiber_count = 0, i;
    int rc;
    if (out_replaced) *out_replaced = 0;
    if (!ctx || !ctx->app) return CORDIS_ERR_INVALID;
    app = ctx->app;
    if (!old_component || !old_component->apply || !new_component || !new_component->apply) {
        app_error_set(app, CORDIS_ERR_INVALID, "invalid component, expect an apply function");
        return CORDIS_ERR_INVALID;
    }
    app_error_clear(app);
    rc = registry_resolve(app, old_component, &old_resolved, &old_runtime);
    if (rc != CORDIS_OK || !old_resolved.apply) {
        app_error_set(app, CORDIS_ERR_INVALID, "invalid old component");
        return CORDIS_ERR_INVALID;
    }
    /* The new component may itself be an alias (for example an older key in a
       replace chain); always install the concrete implementation it resolves to. */
    rc = registry_resolve(app, new_component, &new_component_resolved, NULL);
    if (rc != CORDIS_OK || !new_component_resolved.apply) {
        app_error_set(app, CORDIS_ERR_INVALID, "invalid component, expect an apply function");
        return CORDIS_ERR_INVALID;
    }
    /* Resolve the old key after forwarding aliases, then remove the binding. */
    {
        cordis_apply_fn old_apply = old_resolved.apply;
        void *old_ud = old_resolved.userdata;
        bool same_key = (old_apply == new_component_resolved.apply && old_ud == new_component_resolved.userdata);
        /* The new component is an implementation of its own again. */
        registry_remove_alias(app, new_component_resolved.apply, new_component_resolved.userdata);
        if (!old_runtime) {
            /* Unregistered old component: just establish an alias and return zero. */
            if (!same_key) registry_add_alias(app, old_apply, old_ud, &new_component_resolved);
            return CORDIS_OK;
        }
        new_copy = copy_descriptor(app, &new_component_resolved);
        if (!same_key) {
            registry_unregister_runtime(old_runtime);
            registry_add_alias(app, old_apply, old_ud, &new_component_resolved);
        }
        target = same_key ? old_runtime : registry_find_runtime(app, new_component_resolved.apply, new_component_resolved.userdata);
        if (!target) {
            rc = registry_create_runtime(app, &new_component_resolved, &target);
            if (rc != CORDIS_OK) return rc;
        }
        fiber_count = old_runtime->fiber_count;
        if (fiber_count) {
            fibers = (cordis_fiber_t **)calloc(fiber_count, sizeof(*fibers));
            if (!fibers) return CORDIS_ERR_NOMEM;
            for (i = 0; i < fiber_count; i++) fibers[i] = old_runtime->fibers[i];
        }
        if (target != old_runtime) {
            for (i = 0; i < fiber_count; i++) {
                fibers[i]->runtime = target;
                (void)runtime_add_fiber_ref(target, fibers[i]);
            }
            old_runtime->fiber_count = 0;
        }
        for (i = 0; i < fiber_count; i++) {
            cordis_fiber_t *fiber = fibers[i];
            cordis_value_t validated;
            char err[256];
            /* Install the new inject declaration before publishing "replace". */
            (void)fiber_set_inject_entries(fiber, new_copy.inject, new_copy.inject_count);
            {
                cordis_error_state_t saved = app_error_save(app);
                cordis_value_t args[1];
                args[0] = cordis_ptr(fiber);
                (void)events_emit_internal(&app->registry_events, "replace", args, 1, NULL, NULL);
                app_error_restore(app, saved);
            }
            /* Revalidate the raw config with the new runtime's validator. */
            if (fiber_validate_raw(fiber, fiber->raw_config, &validated, err, sizeof(err)) != 0) {
                fiber->failure = true;
                fiber->failure_message = app_strdup(app, err[0] ? err : "config validation failed");
                fiber_report_error(fiber, err[0] ? err : "config validation failed");
                app_error(app, CORDIS_ERR_VALIDATION, "%s", err[0] ? err : "config validation failed");
            } else {
                fiber->failure = false;
                fiber->failure_message = NULL;
                fiber->config = validated;
                if (validated.type == CORDIS_STRING && validated.as.s) fiber->config.as.s = app_strdup(app, validated.as.s);
                app_error_clear(app);
            }
            replace_revalidate_pending(fiber);
            fiber_bump(fiber);
        }
    }
    free(fibers);
    if (out_replaced) *out_replaced = fiber_count;
    return CORDIS_OK;
}
