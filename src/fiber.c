#include "cordis_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static const char *const state_names[] = {
    "PENDING", "VALIDATING", "LOADING", "ACTIVE", "UPDATING", "UNLOADING", "FAILED", "DISPOSED"
};

const char *cordis_fiber_state_name(cordis_fiber_state_t state) {
    if ((int)state < 0 || (int)state > 7) return "UNKNOWN";
    return state_names[(int)state];
}

uint64_t cordis_fiber_id(const cordis_fiber_t *fiber) { return fiber ? fiber->id : 0; }

const char *cordis_fiber_name(const cordis_fiber_t *fiber) {
    const cordis_fiber_t *cur = fiber;
    while (cur) {
        if (cur->runtime && cur->runtime->name && cur->runtime->name[0]) return cur->runtime->name;
        cur = cur->parent;
    }
    return "root";
}

cordis_fiber_state_t cordis_fiber_state(const cordis_fiber_t *fiber) {
    return fiber ? fiber->state : CORDIS_FIBER_DISPOSED;
}

bool cordis_fiber_is_live(const cordis_fiber_t *fiber) {
    if (!fiber) return false;
    return fiber->state == CORDIS_FIBER_LOADING || fiber->state == CORDIS_FIBER_ACTIVE ||
           fiber->state == CORDIS_FIBER_UPDATING;
}

bool cordis_fiber_is_ready(const cordis_fiber_t *fiber) {
    if (!fiber) return false;
    return fiber->state == CORDIS_FIBER_ACTIVE || fiber->state == CORDIS_FIBER_UPDATING;
}

bool cordis_fiber_is_disposed(const cordis_fiber_t *fiber) { return !fiber || fiber->disposed || fiber->state == CORDIS_FIBER_DISPOSED; }
cordis_fiber_t *cordis_fiber_parent(const cordis_fiber_t *fiber) { return fiber ? fiber->parent : NULL; }
cordis_ctx_t *cordis_fiber_ctx(const cordis_fiber_t *fiber) { return fiber ? fiber->ctx : NULL; }
const char *cordis_fiber_failure(const cordis_fiber_t *fiber) { return (fiber && fiber->failure) ? fiber->failure_message : NULL; }
const char *cordis_fiber_missing(const cordis_fiber_t *fiber) { return fiber ? fiber->missing_text : NULL; }
cordis_value_t cordis_fiber_config(const cordis_fiber_t *fiber) { return fiber && fiber->has_config ? fiber->config : cordis_null(); }
cordis_value_t cordis_fiber_raw_config(const cordis_fiber_t *fiber) { return fiber && fiber->has_config ? fiber->raw_config : cordis_null(); }

const cordis_inject_entry_t *cordis_fiber_inject(const cordis_fiber_t *fiber, size_t *out_count) {
    if (out_count) *out_count = fiber ? fiber->inject_count : 0;
    return fiber ? fiber->inject : NULL;
}

void fiber_report_error(cordis_fiber_t *fiber, const char *message) {
    cordis_error_state_t saved;
    cordis_value_t args[2];
    if (!fiber || !fiber->app) return;
    saved = app_error_save(fiber->app);
    args[0] = cordis_ptr(fiber);
    args[1] = cordis_string(message ? message : "error");
    (void)events_emit_internal(&fiber->app->registry_events, "error", args, 2, NULL, NULL);
    app_error_restore(fiber->app, saved);
}

void service_rebuild_missing(cordis_fiber_t *fiber) {
    size_t i, length = 0, count = 0;
    char *text;
    if (!fiber) return;
    for (i = 0; i < fiber->inject_count; i++) {
        if (fiber->staged && fiber->staged[i]) continue;
        length += strlen(fiber->inject[i].name) + 1;
        count++;
    }
    if (count == 0) { fiber->missing_text = NULL; return; }
    text = (char *)app_alloc(fiber->app, length + 1);
    if (!text) { fiber->missing_text = NULL; return; }
    text[0] = '\0';
    for (i = 0; i < fiber->inject_count; i++) {
        if (fiber->staged && fiber->staged[i]) continue;
        if (text[0] != '\0') strcat(text, ",");
        strcat(text, fiber->inject[i].name);
    }
    fiber->missing_text = text;
}

void service_notify_fiber_provisions(cordis_fiber_t *fiber) {
    size_t i;
    if (!fiber) return;
    for (i = 0; i < fiber->provision_count; i++) {
        cordis_impl_t *impl = fiber->provisions[i].impl;
        size_t s;
        if (!impl || !impl->active) continue;
        for (s = 0; s < fiber->app->store_count; s++) {
            if (fiber->app->store[s].impl == impl) {
                service_notify_realm(fiber->app, impl->name, impl->realm, impl->value);
                break;
            }
        }
    }
}

void fiber_set_state(cordis_fiber_t *fiber, cordis_fiber_state_t state) {
    cordis_fiber_state_t old;
    bool was_ready, now_ready;
    cordis_value_t args[2];
    if (!fiber || fiber->state == state) return;
    old = fiber->state;
    was_ready = cordis_fiber_is_ready(fiber);
    fiber->state = state;
    now_ready = cordis_fiber_is_ready(fiber);
    args[0] = cordis_ptr(fiber);
    args[1] = cordis_string(cordis_fiber_state_name(old));
    (void)events_emit_internal(&fiber->app->registry_events, "status", args, 2, NULL, NULL);
    if (was_ready != now_ready) {
        service_notify_fiber_provisions(fiber);
    }
}

/* ------------------------------------------------------------------------- */
/* Effects                                                                    */
/* ------------------------------------------------------------------------- */

static const char *effect_dispose_internal(cordis_effect_t *effect) {
    size_t i;
    const char *first_error = NULL;
    char first_message[CORDIS_ERROR_CAP];
    first_message[0] = '\0';
    if (!effect || effect->disposed) return NULL;
    effect->disposed = true;
    fiber_remove_effect(effect->fiber, effect);
    for (i = effect->cleanup_count; i > 0; i--) {
        cordis_cleanup_t cleanup = effect->cleanups[i - 1];
        const char *error;
        if (!cleanup.fn) continue;
        error = cleanup.fn(cleanup.data);
        if (error && !first_error) {
            first_error = error;
            strncpy(first_message, error, sizeof(first_message) - 1);
            first_message[sizeof(first_message) - 1] = '\0';
        }
    }
    if (first_error) app_error_set(effect->app, CORDIS_ERR_EFFECT, first_message);
    return first_error ? first_message : NULL;
}

static const char *effect_disposer_fn(void *data) {
    return effect_dispose_internal((cordis_effect_t *)data);
}

void fiber_remove_effect(cordis_fiber_t *fiber, cordis_effect_t *effect) {
    size_t i;
    if (!fiber || !effect) return;
    for (i = 0; i < fiber->effect_count; i++) {
        if (fiber->effects[i] == effect) {
            if (i + 1 < fiber->effect_count) {
                memmove(&fiber->effects[i], &fiber->effects[i + 1], (fiber->effect_count - i - 1) * sizeof(cordis_effect_t *));
            }
            fiber->effect_count--;
            effect->registered = false;
            return;
        }
    }
}

int cordis_effect_add(cordis_effect_t *effect, cordis_cleanup_t cleanup) {
    if (!effect || !effect->app) return CORDIS_ERR_INVALID;
    if (effect->disposed) return CORDIS_ERR_EFFECT;
    if (!effect->fiber || !cordis_fiber_is_live(effect->fiber)) {
        app_error_set(effect->app, CORDIS_ERR_NOT_LIVE, "cannot add cleanup to an inactive effect");
        return CORDIS_ERR_NOT_LIVE;
    }
    if (effect->cleanup_count == effect->cleanup_capacity) {
        size_t cap = effect->cleanup_capacity ? effect->cleanup_capacity * 2 : 4;
        cordis_cleanup_t *next = (cordis_cleanup_t *)app_grow(effect->app, effect->cleanups,
            effect->cleanup_count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_NOMEM;
        effect->cleanups = next;
        effect->cleanup_capacity = cap;
    }
    effect->cleanups[effect->cleanup_count++] = cleanup;
    return CORDIS_OK;
}

bool cordis_effect_is_disposed(const cordis_effect_t *effect) { return !effect || effect->disposed; }

const char *cordis_effect_label(const cordis_effect_t *effect) { return effect ? effect->label : NULL; }

int cordis_effect_leak(cordis_fiber_t *fiber, const cordis_disposer_t *disposer) {
    size_t i;
    if (!fiber || !disposer || !disposer->data) return CORDIS_ERR_INVALID;
    for (i = 0; i < fiber->effect_count; i++) {
        cordis_effect_t *effect = fiber->effects[i];
        if (effect && effect->disposer.data == disposer->data && effect->disposer.fn == effect_disposer_fn) {
            fiber_remove_effect(fiber, effect);
            return CORDIS_OK;
        }
    }
    return CORDIS_ERR_NOT_FOUND;
}

size_t cordis_fiber_effect_count(const cordis_fiber_t *fiber) { return fiber ? fiber->effect_count : 0; }

cordis_effect_t *cordis_fiber_effect(const cordis_fiber_t *fiber, size_t index) {
    if (!fiber || index >= fiber->effect_count) return NULL;
    return fiber->effects[index];
}

cordis_runtime_t *cordis_fiber_runtime(const cordis_fiber_t *fiber) { return fiber ? fiber->runtime : NULL; }

int cordis_effect(cordis_ctx_t *ctx, cordis_effect_setup_fn setup, void *userdata, const char *label,
    cordis_disposer_t *out_disposer) {
    cordis_app_t *app;
    cordis_fiber_t *fiber;
    cordis_effect_t *effect;
    int rc;
    if (!ctx || !ctx->app || !setup) return CORDIS_ERR_INVALID;
    app = ctx->app;
    fiber = ctx->fiber;
    if (!fiber || !cordis_fiber_is_live(fiber)) {
        app_error_set(app, CORDIS_ERR_NOT_LIVE, "cannot create effect on an inactive fiber");
        return CORDIS_ERR_NOT_LIVE;
    }
    effect = (cordis_effect_t *)app_calloc(app, 1, sizeof(*effect));
    if (!effect) return CORDIS_ERR_NOMEM;
    effect->app = app;
    effect->fiber = fiber;
    effect->label = app_strdup(app, label ? label : "effect");
    effect->disposer.fn = effect_disposer_fn;
    effect->disposer.data = effect;
    if (fiber->effect_count == fiber->effect_capacity) {
        size_t cap = fiber->effect_capacity ? fiber->effect_capacity * 2 : 8;
        cordis_effect_t **next = (cordis_effect_t **)app_grow(app, fiber->effects, fiber->effect_count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_NOMEM;
        fiber->effects = next;
        fiber->effect_capacity = cap;
    }
    fiber->effects[fiber->effect_count++] = effect;
    effect->registered = true;
    rc = setup(ctx, effect, userdata);
    if (rc != 0) {
        cordis_error_state_t original;
        bool had_effect_error = (ctx->app->error.code == CORDIS_ERR_EFFECT && ctx->app->error.message[0] != '\0');
        original = app_error_save(app);
        if (!had_effect_error) {
            app_error_set(app, CORDIS_ERR_EFFECT, "effect setup failed");
            original = app_error_save(app);
        }
        (void)effect_dispose_internal(effect);
        app_error_restore(app, original);
        if (out_disposer) cordis_disposer_clear(out_disposer);
        return CORDIS_ERR_EFFECT;
    }
    if (out_disposer) *out_disposer = effect->disposer;
    return CORDIS_OK;
}

int cordis_effect_dispose(cordis_disposer_t *disposer) {
    cordis_effect_t *effect;
    if (!disposer || !disposer->fn) return CORDIS_OK;
    effect = (cordis_effect_t *)disposer->data;
    if (effect && effect->app && disposer->fn == effect_disposer_fn) {
        const char *error;
        error = effect_dispose_internal(effect);
        if (error) {
            if (effect->app->error.code == CORDIS_OK) app_error_set(effect->app, CORDIS_ERR_EFFECT, error);
            return CORDIS_ERR_EFFECT;
        }
        return CORDIS_OK;
    }
    {
        const char *error = cordis_disposer_call(disposer);
        return error ? CORDIS_ERR_EFFECT : CORDIS_OK;
    }
}

/* ------------------------------------------------------------------------- */
/* Inject declarations and staging                                            */
/* ------------------------------------------------------------------------- */

static void fiber_rebind_capacity(cordis_fiber_t *fiber, size_t count) {
    size_t i;
    fiber->inject = (cordis_inject_entry_t *)app_calloc(fiber->app, count ? count : 1, sizeof(*fiber->inject));
    fiber->staged = (cordis_impl_t **)app_calloc(fiber->app, count ? count : 1, sizeof(*fiber->staged));
    fiber->inject_count = count;
    for (i = 0; i < count; i++) fiber->staged[i] = NULL;
}

int fiber_set_inject_entries(cordis_fiber_t *fiber, const cordis_inject_entry_t *entries, size_t count) {
    size_t i;
    if (!fiber) return CORDIS_ERR_INVALID;
    fiber_rebind_capacity(fiber, count);
    if (!fiber->inject || !fiber->staged) return CORDIS_ERR_NOMEM;
    for (i = 0; i < count; i++) {
        fiber->inject[i].name = app_strdup(fiber->app, entries[i].name ? entries[i].name : "");
        fiber->inject[i].config = entries[i].config;
    }
    service_stage_all(fiber);
    service_rebuild_missing(fiber);
    return CORDIS_OK;
}

void fiber_notify(cordis_fiber_t *fiber, const char *name) {
    size_t i;
    bool found = false;
    if (!fiber || fiber->disposed || !name) return;
    for (i = 0; i < fiber->inject_count; i++) {
        if (strcmp(fiber->inject[i].name, name) == 0) { found = true; break; }
    }
    if (!found) return;
    if (service_stage(fiber, name)) {
        service_rebuild_missing(fiber);
        fiber_advance(fiber);
    }
}

int cordis_fiber_set_inject(cordis_fiber_t *fiber, const char *const *names, size_t count) {
    cordis_inject_entry_t *entries;
    size_t i;
    int rc;
    if (!fiber) return CORDIS_ERR_INVALID;
    if (fiber->disposed) {
        app_error_set(fiber->app, CORDIS_ERR_DISPOSED, "fiber is disposed");
        return CORDIS_ERR_DISPOSED;
    }
    entries = (cordis_inject_entry_t *)app_calloc(fiber->app, count ? count : 1, sizeof(*entries));
    if (!entries) return CORDIS_ERR_NOMEM;
    for (i = 0; i < count; i++) {
        entries[i].name = names ? names[i] : NULL;
        entries[i].config = cordis_null();
    }
    rc = fiber_set_inject_entries(fiber, entries, count);
    service_rebuild_missing(fiber);
    if (rc == CORDIS_OK) fiber_advance(fiber);
    else service_rebuild_missing(fiber);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Unload and load                                                            */
/* ------------------------------------------------------------------------- */

static void fiber_dispose_all_effects(cordis_fiber_t *fiber) {
    cordis_error_state_t saved = app_error_save(fiber->app);
    while (fiber->effect_count > 0) {
        cordis_effect_t *effect = fiber->effects[fiber->effect_count - 1];
        const char *error = effect_dispose_internal(effect);
        if (error) {
            char message[CORDIS_ERROR_CAP];
            strncpy(message, error, sizeof(message) - 1);
            message[sizeof(message) - 1] = '\0';
            fiber_report_error(fiber, message);
        }
        if (fiber->effect_count > 0 && fiber->effects[fiber->effect_count - 1] == effect) {
            /* Defensive: ensure the effect is unlinked even if a callback misbehaved. */
            effect->disposed = true;
            fiber_remove_effect(fiber, effect);
        }
    }
    app_error_restore(fiber->app, saved);
}

void fiber_unload(cordis_fiber_t *fiber) {
    cordis_error_state_t saved = app_error_save(fiber->app);
    if (fiber->state != CORDIS_FIBER_UNLOADING) fiber_set_state(fiber, CORDIS_FIBER_UNLOADING);
    fiber_dispose_all_effects(fiber);
    if (fiber->committed_valid) {
        fiber->committed_valid = false;
        fiber->committed = NULL;
        fiber->committed_count = 0;
    }
    app_error_restore(fiber->app, saved);
}

static int add_cleanup_effect_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    cordis_cleanup_t *cleanup = (cordis_cleanup_t *)userdata;
    (void)ctx;
    return cordis_effect_add(effect, *cleanup);
}

static void fiber_advance_inactive(cordis_fiber_t *fiber) {
    cordis_runtime_t *runtime = fiber->runtime;
    if (fiber->disposed) {
        fiber->failure = false;
        fiber->failure_message = NULL;
        fiber_set_state(fiber, CORDIS_FIBER_DISPOSED);
        return;
    }
    if (fiber->failure) {
        service_rebuild_missing(fiber);
        fiber_set_state(fiber, CORDIS_FIBER_FAILED);
        return;
    }
    service_stage_all(fiber);
    service_rebuild_missing(fiber);
    if (!service_committable(fiber)) {
        fiber_set_state(fiber, CORDIS_FIBER_PENDING);
        return;
    }
    service_commit(fiber);
    if (!runtime) { /* root fiber */
        fiber_set_state(fiber, CORDIS_FIBER_LOADING);
        fiber_set_state(fiber, CORDIS_FIBER_ACTIVE);
        return;
    }
    fiber_set_state(fiber, CORDIS_FIBER_LOADING);
    {
        cordis_cleanup_t extra;
        int rc;
        memset(&extra, 0, sizeof(extra));
        rc = runtime->apply(fiber->ctx, fiber->config, &extra, runtime->userdata);
        if (rc != 0) {
            char message[256];
            if (fiber->app->error.code == CORDIS_ERR_EFFECT && fiber->app->error.message[0]) {
                strncpy(message, fiber->app->error.message, sizeof(message) - 1);
                message[sizeof(message) - 1] = '\0';
            } else {
                snprintf(message, sizeof(message), "component \"%s\" apply failed", cordis_fiber_name(fiber));
            }
            fiber->committed_valid = false;
            fiber->committed = NULL;
            fiber->committed_count = 0;
            fiber->failure = true;
            fiber->failure_message = app_strdup(fiber->app, message);
            fiber_dispose_all_effects(fiber);
            service_rebuild_missing(fiber);
            fiber_set_state(fiber, CORDIS_FIBER_FAILED);
            fiber_report_error(fiber, message);
            app_error_set(fiber->app, CORDIS_ERR_EFFECT, message);
            return;
        }
        if (extra.fn) {
            cordis_cleanup_t *copy = (cordis_cleanup_t *)app_calloc(fiber->app, 1, sizeof(*copy));
            int erc;
            if (!copy) { app_error_set(fiber->app, CORDIS_ERR_NOMEM, "out of memory"); return; }
            *copy = extra;
            erc = cordis_effect(fiber->ctx, add_cleanup_effect_setup, copy, "apply cleanup", NULL);
            if (erc != CORDIS_OK) {
                char message[CORDIS_ERROR_CAP];
                strncpy(message, cordis_ctx_error(fiber->ctx), sizeof(message) - 1);
                message[sizeof(message) - 1] = '\0';
                fiber->committed_valid = false;
                fiber->committed = NULL;
                fiber->committed_count = 0;
                fiber->failure = true;
                fiber->failure_message = app_strdup(fiber->app, message);
                fiber_dispose_all_effects(fiber);
                fiber_set_state(fiber, CORDIS_FIBER_FAILED);
                fiber_report_error(fiber, message);
                return;
            }
        }
    }
    fiber_set_state(fiber, CORDIS_FIBER_ACTIVE);
    if (fiber->disposed) {
        /* disposal requested reentrantly during apply */
        fiber_advance(fiber);
    }
}

/* ------------------------------------------------------------------------- */
/* Update dispatch                                                            */
/* ------------------------------------------------------------------------- */

typedef struct update_terminal_ctx {
    cordis_fiber_t *fiber;
    uint64_t epoch;
} update_terminal_ctx_t;

static cordis_value_t update_terminal(const cordis_value_t *args, size_t argc, void *userdata) {
    update_terminal_ctx_t *term = (update_terminal_ctx_t *)userdata;
    (void)args;
    (void)argc;
    if (term->fiber->epoch == term->epoch && !term->fiber->disposed) {
        fiber_bump(term->fiber);
    }
    return cordis_null();
}

static void fiber_run_update(cordis_fiber_t *fiber) {
    cordis_value_t raw = fiber->pending_raw;
    cordis_value_t value = fiber->pending_value;
    uint64_t epoch;
    cordis_value_t args[1];
    update_terminal_ctx_t term;
    cordis_value_t ignored = cordis_null();
    int rc;
    fiber->pending_update = false;
    fiber->has_config = true;
    fiber->raw_config = raw;
    fiber->config = value;
    epoch = fiber->epoch;
    fiber_set_state(fiber, CORDIS_FIBER_UPDATING);
    args[0] = cordis_int(1);
    term.fiber = fiber;
    term.epoch = epoch;
    app_error_clear(fiber->app);
    rc = cordis_events_cascade(&fiber->app->global_events, "update", args, 1, update_terminal, &term, &ignored);
    if (rc != CORDIS_OK) {
        char message[CORDIS_ERROR_CAP];
        strncpy(message, fiber->app->error.message[0] ? fiber->app->error.message : "update listener failed",
            sizeof(message) - 1);
        message[sizeof(message) - 1] = '\0';
        fiber->pending_update = false;
        fiber->failure = true;
        fiber->failure_message = app_strdup(fiber->app, message);
        fiber_report_error(fiber, message);
        app_error(fiber->app, rc, "%s", message);
        fiber->advance_pending = true;
        return;
    }
    if (fiber->failure || fiber->disposed) {
        fiber->advance_pending = true;
        return;
    }
    if (fiber->state == CORDIS_FIBER_UPDATING) {
        service_commit(fiber);
        fiber_set_state(fiber, CORDIS_FIBER_ACTIVE);
    }
    if (fiber->pending_update) fiber->advance_pending = true;
}

static void fiber_advance_once(cordis_fiber_t *fiber, uint64_t epoch) {
    if (fiber->committed_valid) {
        bool need_unload = false;
        if (fiber->failure) need_unload = true;
        else if (!service_committable(fiber)) need_unload = true;
        if (!need_unload && fiber->state == CORDIS_FIBER_ACTIVE && fiber->pending_update) {
            fiber_run_update(fiber);
            return;
        }
        if (!need_unload && epoch != fiber->epoch) need_unload = true;
        if (!need_unload) {
            service_commit(fiber);
            if (fiber->state == CORDIS_FIBER_UPDATING) fiber_set_state(fiber, CORDIS_FIBER_ACTIVE);
            return;
        }
        fiber_unload(fiber);
    }
    fiber_advance_inactive(fiber);
}

void fiber_advance_with_epoch(cordis_fiber_t *fiber, uint64_t epoch) {
    if (!fiber || fiber->app->freeing) return;
    fiber->pending_has_epoch = true;
    fiber->pending_epoch = epoch;
    fiber->advance_pending = true;
    if (fiber->busy) return;
    fiber_advance(fiber);
}

void fiber_advance(cordis_fiber_t *fiber) {
    if (!fiber || fiber->app->freeing) return;
    if (fiber->busy) { fiber->advance_pending = true; return; }
    fiber->busy = true;
    {
        int guard = 0;
        fiber->advance_pending = false;
        for (;;) {
            uint64_t epoch = fiber->pending_has_epoch ? fiber->pending_epoch : fiber->epoch;
            fiber->pending_has_epoch = false;
            fiber->advance_pending = false;
            fiber_advance_once(fiber, epoch);
            if (!fiber->advance_pending) break;
            if (++guard > 100000) break; /* defensive: stop pathological update loops */
        }
    }
    fiber->busy = false;
}

void fiber_bump(cordis_fiber_t *fiber) {
    uint64_t old_epoch;
    if (!fiber) return;
    old_epoch = fiber->epoch;
    fiber->epoch++;
    fiber_advance_with_epoch(fiber, old_epoch);
}

/* ------------------------------------------------------------------------- */
/* Creation, update, disposal                                                 */
/* ------------------------------------------------------------------------- */

static int runtime_add_fiber(cordis_runtime_t *runtime, cordis_fiber_t *fiber) {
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

static void runtime_remove_fiber(cordis_runtime_t *runtime, cordis_fiber_t *fiber) {
    size_t i;
    if (!runtime) return;
    for (i = 0; i < runtime->fiber_count; i++) {
        if (runtime->fibers[i] == fiber) {
            if (i + 1 < runtime->fiber_count) {
                memmove(&runtime->fibers[i], &runtime->fibers[i + 1], (runtime->fiber_count - i - 1) * sizeof(cordis_fiber_t *));
            }
            runtime->fiber_count--;
            break;
        }
    }
}

int fiber_validate_raw(cordis_fiber_t *fiber, cordis_value_t raw, cordis_value_t *out, char *err, size_t errcap) {
    cordis_runtime_t *runtime = fiber->runtime;
    if (err && errcap) err[0] = '\0';
    if (runtime && runtime->validate) {
        int rc = runtime->validate(raw, out, err, errcap, runtime->validate_ud);
        if (rc != 0) {
            if (err && errcap && err[0] == '\0') {
                strncpy(err, "config validation failed", errcap - 1);
                err[errcap - 1] = '\0';
            }
            return rc;
        }
        return 0;
    }
    *out = raw;
    return 0;
}

static const char *child_dispose_cleanup(void *data) {
    cordis_fiber_t *fiber = (cordis_fiber_t *)data;
    if (fiber && fiber->runtime) {
        /* Disposal may fail only if already disposed, which is idempotent. */
        (void)cordis_fiber_dispose(fiber);
    } else if (fiber && !fiber->parent) {
        (void)root_restart(fiber->app);
    }
    return NULL;
}

static int child_effect_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    cordis_fiber_t *fiber = (cordis_fiber_t *)userdata;
    (void)ctx;
    fiber->parent_effect = effect;
    return cordis_effect_add(effect, (cordis_cleanup_t){ child_dispose_cleanup, fiber });
}

int fiber_spawn(cordis_ctx_t *ctx, cordis_runtime_t *runtime, cordis_value_t raw_config,
    cordis_fiber_t **out_fiber) {
    cordis_app_t *app = ctx->app;
    cordis_fiber_t *fiber;
    cordis_ctx_t *fiber_ctx;
    cordis_value_t validated;
    char err[256];
    int rc;
    if (out_fiber) *out_fiber = NULL;
    if (!runtime) {
        app_error_set(app, CORDIS_ERR_INVALID, "invalid component runtime");
        return CORDIS_ERR_INVALID;
    }
    if (!ctx->fiber || !cordis_fiber_is_live(ctx->fiber)) {
        app_error_set(app, CORDIS_ERR_NOT_LIVE, "fiber is not live");
        return CORDIS_ERR_NOT_LIVE;
    }
    app_error_clear(app);
    fiber = (cordis_fiber_t *)app_calloc(app, 1, sizeof(*fiber));
    if (!fiber) return CORDIS_ERR_NOMEM;
    fiber_ctx = ctx_create(app, ctx, fiber);
    if (!fiber_ctx) return CORDIS_ERR_NOMEM;
    fiber->app = app;
    fiber->ctx = fiber_ctx;
    fiber->parent = ctx->fiber;
    fiber->runtime = runtime;
    fiber->id = app->next_fiber_id++;
    fiber->state = CORDIS_FIBER_PENDING;
    fiber->epoch = 0;
    rc = runtime_add_fiber(runtime, fiber);
    if (rc != CORDIS_OK) return rc;
    rc = fiber_set_inject_entries(fiber, runtime->inject, runtime->inject_count);
    if (rc != CORDIS_OK) return rc;
    /* Register the child as an effect of its parent so parent unload disposes it. */
    rc = cordis_effect(ctx, child_effect_setup, fiber, "ctx.use()", NULL);
    if (rc != CORDIS_OK) {
        runtime_remove_fiber(runtime, fiber);
        return rc;
    }
    /* Registry: fiber added (still PENDING). */
    {
        cordis_error_state_t saved = app_error_save(app);
        cordis_value_t args[1];
        args[0] = cordis_ptr(fiber);
        (void)events_emit_internal(&app->registry_events, "fiber", args, 1, NULL, NULL);
        app_error_restore(app, saved);
    }
    /* Initial validation. */
    rc = fiber_validate_raw(fiber, raw_config, &validated, err, sizeof(err));
    fiber->has_config = true;
    fiber->raw_config = raw_config;
    if (raw_config.type == CORDIS_STRING && raw_config.as.s) fiber->raw_config.as.s = app_strdup(app, raw_config.as.s);
    if (rc != 0) {
        fiber->failure = true;
        fiber->failure_message = app_strdup(app, err[0] ? err : "config validation failed");
        fiber->missing_text = NULL;
        fiber_set_state(fiber, CORDIS_FIBER_FAILED);
        fiber_report_error(fiber, err[0] ? err : "config validation failed");
        app_error(app, CORDIS_ERR_VALIDATION, "%s", err[0] ? err : "config validation failed");
        if (out_fiber) *out_fiber = fiber;
        return CORDIS_OK;
    }
    fiber->config = validated;
    if (validated.type == CORDIS_STRING && validated.as.s) fiber->config.as.s = app_strdup(app, validated.as.s);
    service_rebuild_missing(fiber);
    fiber_advance(fiber);
    if (out_fiber) *out_fiber = fiber;
    return CORDIS_OK;
}

int cordis_fiber_update(cordis_fiber_t *fiber, cordis_value_t raw_config) {
    cordis_app_t *app;
    cordis_value_t validated;
    char err[256];
    int rc;
    if (!fiber || !fiber->app) return CORDIS_ERR_INVALID;
    app = fiber->app;
    if (fiber->disposed) {
        app_error_set(app, CORDIS_ERR_DISPOSED, "fiber is disposed");
        return CORDIS_ERR_DISPOSED;
    }
    rc = fiber_validate_raw(fiber, raw_config, &validated, err, sizeof(err));
    if (rc != 0) {
        app_error(app, CORDIS_ERR_VALIDATION, "%s", err[0] ? err : "config validation failed");
        return CORDIS_ERR_VALIDATION;
    }
    if (!fiber->committed_valid) {
        fiber->has_config = true;
        fiber->raw_config = raw_config;
        if (raw_config.type == CORDIS_STRING && raw_config.as.s) fiber->raw_config.as.s = app_strdup(app, raw_config.as.s);
        fiber->config = validated;
        if (validated.type == CORDIS_STRING && validated.as.s) fiber->config.as.s = app_strdup(app, validated.as.s);
        fiber->pending_update = false;
        fiber->failure = false;
        fiber->failure_message = NULL;
        service_stage_all(fiber);
        service_rebuild_missing(fiber);
        fiber_advance(fiber);
        return CORDIS_OK;
    }
    if (fiber->state != CORDIS_FIBER_ACTIVE && fiber->state != CORDIS_FIBER_UPDATING && !fiber->busy) {
        app_error_set(app, CORDIS_ERR_STATE, "fiber is not active");
        return CORDIS_ERR_STATE;
    }
    fiber->pending_update = true;
    fiber->pending_raw = raw_config;
    if (raw_config.type == CORDIS_STRING && raw_config.as.s) fiber->pending_raw.as.s = app_strdup(app, raw_config.as.s);
    fiber->pending_value = validated;
    if (validated.type == CORDIS_STRING && validated.as.s) fiber->pending_value.as.s = app_strdup(app, validated.as.s);
    fiber_bump(fiber);
    return CORDIS_OK;
}

int cordis_fiber_dispose(cordis_fiber_t *fiber) {
    cordis_app_t *app;
    if (!fiber || !fiber->app) return CORDIS_ERR_INVALID;
    app = fiber->app;
    if (!fiber->parent) return root_restart(app);
    if (fiber->disposed) return CORDIS_OK;
    fiber->disposed = true;
    /* Like TS, fiber.dispose is the parent's "ctx.use()" effect disposer, so detach it from the parent. */
    if (fiber->parent_effect) {
        cordis_effect_t *parent_effect = fiber->parent_effect;
        fiber->parent_effect = NULL;
        (void)effect_dispose_internal(parent_effect);
    }
    if (fiber->runtime) {
        cordis_runtime_t *runtime = fiber->runtime;
        runtime_remove_fiber(runtime, fiber);
        if (runtime->fiber_count == 0 && runtime->registered) registry_unregister_runtime(runtime);
    }
    {
        cordis_error_state_t saved = app_error_save(app);
        cordis_value_t args[1];
        args[0] = cordis_ptr(fiber);
        (void)events_emit_internal(&app->registry_events, "fiber", args, 1, NULL, NULL);
        app_error_restore(app, saved);
    }
    fiber_bump(fiber);
    service_rebuild_missing(fiber);
    return CORDIS_OK;
}

int cordis_fiber_restart(cordis_fiber_t *fiber) {
    cordis_fiber_t *target;
    uint64_t old_epoch;
    cordis_value_t validated;
    char err[256];
    int rc;
    if (!fiber || !fiber->app) return CORDIS_ERR_INVALID;
    if (!fiber->parent) return root_restart(fiber->app);
    if (fiber->disposed) {
        app_error_set(fiber->app, CORDIS_ERR_DISPOSED, "fiber is disposed");
        return CORDIS_ERR_DISPOSED;
    }
    target = fiber;
    target->pending_update = false;
    old_epoch = target->epoch;
    target->epoch++;
    rc = fiber_validate_raw(target, target->raw_config, &validated, err, sizeof(err));
    if (rc != 0) {
        target->failure = true;
        target->failure_message = app_strdup(target->app, err[0] ? err : "config validation failed");
        app_error(target->app, CORDIS_ERR_VALIDATION, "%s", err[0] ? err : "config validation failed");
        fiber_report_error(target, err[0] ? err : "config validation failed");
    } else {
        target->failure = false;
        target->failure_message = NULL;
        target->config = validated;
        if (validated.type == CORDIS_STRING && validated.as.s) target->config.as.s = app_strdup(target->app, validated.as.s);
    }
    target->pending_has_epoch = true;
    target->pending_epoch = old_epoch;
    target->advance_pending = true;
    fiber_advance(target);
    return CORDIS_OK;
}

bool cordis_fiber_signal(const cordis_fiber_t *fiber) {
    if (!fiber) return true;
    return fiber->disposed || fiber->state == CORDIS_FIBER_UNLOADING || fiber->state == CORDIS_FIBER_DISPOSED;
}

int cordis_fiber_task(cordis_fiber_t *fiber, int (*task)(cordis_ctx_t *ctx, void *userdata), void *userdata) {
    if (!fiber || !fiber->app || !task) return CORDIS_ERR_INVALID;
    if (!cordis_fiber_is_live(fiber)) {
        app_error_set(fiber->app, CORDIS_ERR_NOT_LIVE, "fiber is not live");
        return CORDIS_ERR_NOT_LIVE;
    }
    return task(fiber->ctx, userdata);
}
