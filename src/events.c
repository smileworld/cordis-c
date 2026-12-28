#include "cordis_internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

void events_init(cordis_event_emitter_t *emitter, cordis_app_t *app, cordis_ctx_t *owner, bool registry) {
    memset(emitter, 0, sizeof(*emitter));
    emitter->app = app;
    emitter->owner = owner;
    emitter->registry = registry;
}

static cordis_bucket_t *find_bucket(cordis_event_emitter_t *emitter, const char *name) {
    size_t i;
    for (i = 0; i < emitter->count; i++) {
        if (strcmp(emitter->buckets[i].name, name) == 0) return &emitter->buckets[i];
    }
    return NULL;
}

static cordis_bucket_t *ensure_bucket(cordis_event_emitter_t *emitter, const char *name) {
    cordis_bucket_t *bucket = find_bucket(emitter, name);
    if (bucket) return bucket;
    if (emitter->count == emitter->capacity) {
        size_t cap = emitter->capacity ? emitter->capacity * 2 : 8;
        cordis_bucket_t *next = (cordis_bucket_t *)app_grow(emitter->app, emitter->buckets, emitter->count, cap, sizeof(*next));
        if (!next) return NULL;
        emitter->buckets = next;
        emitter->capacity = cap;
    }
    bucket = &emitter->buckets[emitter->count++];
    memset(bucket, 0, sizeof(*bucket));
    bucket->name = app_strdup(emitter->app, name);
    return bucket;
}

static void hook_unlink(cordis_event_emitter_t *emitter, const char *name, cordis_hook_t *hook) {
    size_t b, i;
    if (!hook || hook->removed) return;
    hook->removed = true;
    for (b = 0; b < emitter->count; b++) {
        cordis_bucket_t *bucket = &emitter->buckets[b];
        if (strcmp(bucket->name, name) != 0) continue;
        for (i = 0; i < bucket->count; i++) {
            if (bucket->hooks[i] == hook) {
                if (i + 1 < bucket->count) {
                    memmove(&bucket->hooks[i], &bucket->hooks[i + 1], (bucket->count - i - 1) * sizeof(cordis_hook_t *));
                }
                bucket->count--;
                break;
            }
        }
        if (bucket->count == 0) {
            if (b + 1 < emitter->count) {
                memmove(&emitter->buckets[b], &emitter->buckets[b + 1], (emitter->count - b - 1) * sizeof(cordis_bucket_t));
            }
            emitter->count--;
        }
        break;
    }
}

static cordis_hook_t **snapshot_hooks(cordis_event_emitter_t *emitter, const char *name, size_t *out_count,
    cordis_event_filter_fn filter, void *filter_ud) {
    cordis_bucket_t *bucket = find_bucket(emitter, name);
    cordis_hook_t **hooks;
    size_t i, count = 0;
    *out_count = 0;
    if (!bucket || bucket->count == 0) return NULL;
    hooks = (cordis_hook_t **)calloc(bucket->count, sizeof(*hooks));
    if (!hooks) return NULL;
    for (i = 0; i < bucket->count; i++) {
        cordis_hook_t *hook = bucket->hooks[i];
        if (hook->removed) continue;
        if (filter && !hook->global && !filter(filter_ud, hook->ctx)) continue;
        hooks[count++] = hook;
    }
    *out_count = count;
    return hooks;
}

typedef struct listener_binding {
    cordis_event_emitter_t *emitter;
    cordis_ctx_t *owner;
    const char *name;
    cordis_listener_fn fn;
    void *userdata;
    bool once;
    bool global;
    cordis_hook_t *hook;
} listener_binding_t;

static const char *listener_cleanup(void *userdata);

static int listener_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    listener_binding_t *binding = (listener_binding_t *)userdata;
    cordis_bucket_t *bucket;
    cordis_hook_t *hook;
    size_t index;
    (void)ctx;
    bucket = ensure_bucket(binding->emitter, binding->name);
    if (!bucket || !bucket->name) {
        app_error_set(binding->emitter->app, CORDIS_ERR_EFFECT, "cannot allocate event listener");
        return CORDIS_ERR_EFFECT;
    }
    hook = (cordis_hook_t *)app_calloc(binding->emitter->app, 1, sizeof(*hook));
    if (!hook) return CORDIS_ERR_EFFECT;
    hook->fn = binding->fn;
    hook->userdata = binding->userdata;
    hook->ctx = binding->owner;
    hook->once = binding->once;
    hook->global = binding->global;
    hook->label = binding->name;
    if (bucket->count == bucket->capacity) {
        size_t cap = bucket->capacity ? bucket->capacity * 2 : 4;
        cordis_hook_t **next = (cordis_hook_t **)app_grow(binding->emitter->app, bucket->hooks,
            bucket->count, cap, sizeof(*next));
        if (!next) return CORDIS_ERR_EFFECT;
        bucket->hooks = next;
        bucket->capacity = cap;
    }
    /* prepend option handled by wrapper setup below */
    index = bucket->count;
    bucket->hooks[index] = hook;
    bucket->count++;
    binding->hook = hook;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ listener_cleanup, binding }) != CORDIS_OK) {
        hook_unlink(binding->emitter, binding->name, hook);
        binding->hook = NULL;
        return CORDIS_ERR_EFFECT;
    }
    return 0;
}

static const char *listener_cleanup(void *userdata) {
    listener_binding_t *binding = (listener_binding_t *)userdata;
    if (binding && binding->hook && !binding->hook->removed) {
        hook_unlink(binding->emitter, binding->name, binding->hook);
    }
    return NULL;
}

typedef struct listener_binding_ex {
    listener_binding_t base;
    bool prepend;
} listener_binding_ex_t;

static int listener_setup_ex(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    listener_binding_ex_t *ex = (listener_binding_ex_t *)userdata;
    int rc = listener_setup(ctx, effect, &ex->base);
    if (rc == 0 && ex->prepend && ex->base.hook) {
        cordis_bucket_t *bucket = find_bucket(ex->base.emitter, ex->base.name);
        if (bucket && bucket->count > 1) {
            cordis_hook_t *hook = ex->base.hook;
            memmove(&bucket->hooks[1], &bucket->hooks[0], (bucket->count - 1) * sizeof(cordis_hook_t *));
            bucket->hooks[0] = hook;
        }
    }
    return rc;
}

/* Prefix of the default effect labels, mirroring the EventEmitter hosts of the TS core:
   the global emitter is "ctx", the registry emitter merges the former components and
   services registries (component events use ctx[Context.components], service events
   ctx[Context.services]). */
static const char *emitter_label_prefix(const cordis_event_emitter_t *emitter, const char *name) {
    if (!emitter || !emitter->registry) return "ctx";
    if (name && (strcmp(name, "service") == 0 || strcmp(name, "get") == 0 || strcmp(name, "set") == 0)) {
        return "ctx[Context.services]";
    }
    return "ctx[Context.components]";
}

int events_on_owned(cordis_event_emitter_t *emitter, cordis_ctx_t *owner, const char *name,
    cordis_listener_fn listener, void *userdata, const cordis_event_options_t *options, bool once,
    cordis_disposer_t *out_disposer) {
    listener_binding_ex_t *binding;
    const char *label;
    int rc;
    if (!emitter || !emitter->app || !owner || !name || !listener) return CORDIS_ERR_INVALID;
    if (!owner->fiber || !cordis_fiber_is_live(owner->fiber)) {
        app_error_set(emitter->app, CORDIS_ERR_NOT_LIVE, "cannot register event listener on an inactive fiber");
        return CORDIS_ERR_NOT_LIVE;
    }
    binding = (listener_binding_ex_t *)app_calloc(emitter->app, 1, sizeof(*binding));
    if (!binding) return CORDIS_ERR_NOMEM;
    binding->base.emitter = emitter;
    binding->base.owner = owner;
    binding->base.name = app_strdup(emitter->app, name);
    binding->base.fn = listener;
    binding->base.userdata = userdata;
    binding->base.once = once;
    binding->base.global = options ? options->global : false;
    binding->prepend = options ? options->prepend : false;
    if (options && options->label) {
        label = options->label;
    } else {
        /* once() registers through on() in TS, so both default to `<prefix>.on("<name>")`. */
        label = app_format(emitter->app, "%s.on(\"%s\")", emitter_label_prefix(emitter, name), name);
        if (!label) return CORDIS_ERR_NOMEM;
    }
    rc = cordis_effect(owner, listener_setup_ex, binding, label, out_disposer);
    if (rc != CORDIS_OK) return rc;
    return CORDIS_OK;
}

/* Deprecated internal/* events forwarded to the host that dispatches them
   (mirrors forwardInternal() in the TS core). */
static const char *forwarded_event_name(const char *name) {
    static const struct { const char *from; const char *to; } map[] = {
        { "internal/update", "update" },
        { "internal/fiber", "fiber" },
        { "internal/replace", "replace" },
        { "internal/status", "status" },
        { "internal/service", "service" },
        { "internal/get", "get" },
        { "internal/set", "set" }
    };
    size_t i;
    if (!name) return NULL;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(name, map[i].from) == 0) return map[i].to;
    }
    return NULL;
}

int events_forward_on(cordis_app_t *app, cordis_ctx_t *owner, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, bool once, cordis_disposer_t *out_disposer) {
    const char *target = forwarded_event_name(name);
    if (!target) return events_on_owned(&app->global_events, owner, name, listener, userdata, options, once, out_disposer);
    if (strcmp(name, "internal/update") == 0) {
        /* `fiber.on('update')` lives on the fiber emitter, labelled ctx.fiber. */
        if (options && options->label) {
            return events_on_owned(&app->global_events, owner, target, listener, userdata, options, once, out_disposer);
        }
        {
            cordis_event_options_t forwarded = options ? *options : (cordis_event_options_t){ false, false, NULL };
            forwarded.label = app_format(app, "ctx.fiber.on(\"%s\")", target);
            if (!forwarded.label) return CORDIS_ERR_NOMEM;
            return events_on_owned(&app->global_events, owner, target, listener, userdata, &forwarded, once, out_disposer);
        }
    }
    return events_on_owned(&app->registry_events, owner, target, listener, userdata, options, once, out_disposer);
}

int cordis_events_on(cordis_event_emitter_t *emitter, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, cordis_disposer_t *out_disposer) {
    if (!emitter) return CORDIS_ERR_INVALID;
    return events_on_owned(emitter, emitter->owner, name, listener, userdata, options, false, out_disposer);
}

int cordis_events_once(cordis_event_emitter_t *emitter, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, cordis_disposer_t *out_disposer) {
    if (!emitter) return CORDIS_ERR_INVALID;
    return events_on_owned(emitter, emitter->owner, name, listener, userdata, options, true, out_disposer);
}

cordis_ctx_t *cordis_events_owner(const cordis_event_emitter_t *emitter) { return emitter ? emitter->owner : NULL; }

static void event_reset(cordis_event_t *ev, cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc, cordis_hook_t *hook) {
    ev->emitter = emitter;
    ev->name = name;
    ev->ctx = hook ? hook->ctx : emitter->owner;
    ev->args = (cordis_value_t *)args;
    ev->argc = argc;
    ev->failed = false;
    ev->error = NULL;
    ev->error_buf[0] = '\0';
}

const char *cordis_event_name(const cordis_event_t *ev) { return ev ? ev->name : NULL; }
size_t cordis_event_argc(const cordis_event_t *ev) { return ev ? ev->argc : 0; }
cordis_ctx_t *cordis_event_ctx(const cordis_event_t *ev) { return ev ? ev->ctx : NULL; }

cordis_value_t cordis_event_arg(const cordis_event_t *ev, size_t index) {
    if (!ev || index >= ev->argc || !ev->args) return cordis_null();
    return ev->args[index];
}

void cordis_event_fail(cordis_event_t *ev, const char *message) {
    if (!ev) return;
    ev->failed = true;
    if (message) {
        strncpy(ev->error_buf, message, sizeof(ev->error_buf) - 1);
        ev->error_buf[sizeof(ev->error_buf) - 1] = '\0';
        ev->error = ev->error_buf;
    } else {
        ev->error = "listener failed";
    }
}

typedef enum dispatch_mode { DISPATCH_EMIT, DISPATCH_BAIL, DISPATCH_CASCADE } dispatch_mode_t;

static int dispatch_simple(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_event_filter_fn filter, void *filter_ud, dispatch_mode_t mode, cordis_value_t *out) {
    cordis_hook_t **hooks;
    size_t count = 0, i;
    bool any_failed = false;
    int result_code = CORDIS_OK;
    if (out) *out = cordis_null();
    if (!emitter || !emitter->app || !name) return CORDIS_ERR_INVALID;
    if (args && argc == 0) args = NULL;
    hooks = snapshot_hooks(emitter, name, &count, filter, filter_ud);
    if (!hooks) return CORDIS_OK;
    for (i = 0; i < count; i++) {
        cordis_hook_t *hook = hooks[i];
        cordis_event_t ev;
        cordis_value_t value;
        if (hook->removed) continue;
        if (hook->once) hook_unlink(emitter, name, hook);
        event_reset(&ev, emitter, name, args, argc, hook);
        value = hook->fn(&ev, hook->userdata);
        if (ev.failed) {
            if (mode == DISPATCH_BAIL) {
                app_error(emitter->app, CORDIS_ERR_EVENT, "listener of event \"%s\" failed: %s", name,
                    ev.error ? ev.error : "listener failed");
                result_code = CORDIS_ERR_EVENT;
                goto done;
            }
            any_failed = true;
            continue;
        }
        if (mode == DISPATCH_BAIL && value.type != CORDIS_NULL) {
            if (out) *out = value;
            goto done;
        }
    }
    if (any_failed) {
        /* TS throws AggregateError(errors, 'one or more listeners of event "<name>" failed'). */
        app_error(emitter->app, CORDIS_ERR_EVENT, "one or more listeners of event \"%s\" failed", name);
        result_code = CORDIS_ERR_EVENT;
    }
done:
    free(hooks);
    return result_code;
}

int events_emit_internal(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_event_filter_fn filter, void *filter_ud) {
    return dispatch_simple(emitter, name, args, argc, filter, filter_ud, DISPATCH_EMIT, NULL);
}

int cordis_events_emit(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args, size_t argc) {
    return dispatch_simple(emitter, name, args, argc, NULL, NULL, DISPATCH_EMIT, NULL);
}

int cordis_events_emit_async(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args, size_t argc) {
    return cordis_events_emit(emitter, name, args, argc);
}

int cordis_events_bail(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_value_t *out_value) {
    return dispatch_simple(emitter, name, args, argc, NULL, NULL, DISPATCH_BAIL, out_value);
}

int cordis_events_bail_async(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_value_t *out_value) {
    return cordis_events_bail(emitter, name, args, argc, out_value);
}

int cordis_events_emit_filtered(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_event_filter_fn filter, void *filter_ud) {
    return dispatch_simple(emitter, name, args, argc, filter, filter_ud, DISPATCH_EMIT, NULL);
}

static cordis_value_t cascade_dispatch(cordis_event_t *ev) {
    while (ev->hook_index < ev->hook_count && ev->hooks[ev->hook_index]->removed) ev->hook_index++;
    if (ev->hook_index >= ev->hook_count) {
        if (ev->terminal) return ev->terminal(ev->args, ev->argc, ev->terminal_ud);
        return cordis_null();
    }
    {
        cordis_hook_t *hook = ev->hooks[ev->hook_index++];
        cordis_value_t value;
        if (hook->once) hook_unlink(ev->emitter, ev->name, hook);
        ev->ctx = hook->ctx;
        ev->failed = false;
        ev->error = NULL;
        ev->error_buf[0] = '\0';
        ev->next_called = false;
        value = hook->fn(ev, hook->userdata);
        if (ev->failed) {
            if (!ev->cascade_failed) {
                ev->cascade_failed = true;
                ev->cascade_err = CORDIS_ERR_EVENT;
                ev->cascade_message = ev->error ? ev->error : "listener failed";
            }
            return cordis_null();
        }
        if (ev->cascade_failed) return cordis_null();
        return value;
    }
}

cordis_value_t cordis_event_next(cordis_event_t *ev) {
    if (!ev || !ev->cascade) return cordis_null();
    if (ev->next_called) {
        if (!ev->cascade_failed) {
            ev->cascade_failed = true;
            ev->cascade_err = CORDIS_ERR_CASCADE;
            ev->cascade_message = "next() called multiple times";
        }
        return cordis_null();
    }
    ev->next_called = true;
    if (ev->cascade_failed) return cordis_null();
    return cascade_dispatch(ev);
}

int cordis_events_cascade(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_cascade_terminal_fn terminal_fn, void *terminal_ud, cordis_value_t *out_value) {
    cordis_hook_t **hooks;
    size_t count = 0;
    cordis_event_t ev;
    cordis_value_t result;
    cordis_error_state_t cascade_saved;
    if (out_value) *out_value = cordis_null();
    if (!emitter || !emitter->app || !name) return CORDIS_ERR_INVALID;
    /* Like an exception thrown inside a cascade in TS, a listener failure aborts the
       remainder of the chain; the error observed by listeners that ran before it (for
       example `ctx.error` after an inner `next()`) must not survive the dispatch. */
    cascade_saved = app_error_save(emitter->app);
    hooks = snapshot_hooks(emitter, name, &count, NULL, NULL);
    memset(&ev, 0, sizeof(ev));
    ev.emitter = emitter;
    ev.name = name;
    ev.ctx = emitter->owner;
    ev.args = (cordis_value_t *)args;
    ev.argc = argc;
    ev.cascade = true;
    ev.hooks = hooks;
    ev.hook_count = count;
    ev.hook_index = 0;
    ev.terminal = terminal_fn;
    ev.terminal_ud = terminal_ud;
    ev.cascade_err = CORDIS_OK;
    result = cascade_dispatch(&ev);
    if (ev.cascade_failed) {
        app_error_set(emitter->app, ev.cascade_err, ev.cascade_message ? ev.cascade_message : "cascade failed");
        free(hooks);
        return ev.cascade_err;
    }
    app_error_restore(emitter->app, cascade_saved);
    if (out_value) *out_value = result;
    free(hooks);
    return CORDIS_OK;
}
