#ifndef CORDIS_INTERNAL_H
#define CORDIS_INTERNAL_H

#include "cordis/cordis.h"
#include <stdarg.h>

#define CORDIS_ERROR_CAP 512

typedef struct cordis_error_state {
    int code;
    char message[CORDIS_ERROR_CAP];
} cordis_error_state_t;

typedef struct cordis_hook {
    cordis_listener_fn fn;
    void *userdata;
    cordis_ctx_t *ctx;
    bool once;
    bool global;
    bool removed;
    const char *label;
} cordis_hook_t;

typedef struct cordis_bucket {
    const char *name;
    cordis_hook_t **hooks;
    size_t count;
    size_t capacity;
} cordis_bucket_t;

struct cordis_event_emitter {
    cordis_app_t *app;
    cordis_ctx_t *owner;
    bool registry;
    cordis_bucket_t *buckets;
    size_t count;
    size_t capacity;
};

struct cordis_event {
    cordis_event_emitter_t *emitter;
    const char *name;
    cordis_ctx_t *ctx;
    cordis_value_t *args;
    size_t argc;
    bool failed;
    const char *error;
    char error_buf[256];
    /* cascade state */
    bool cascade;
    cordis_hook_t **hooks;
    size_t hook_count;
    size_t hook_index;
    bool next_called;
    cordis_cascade_terminal_fn terminal;
    void *terminal_ud;
    int cascade_err;
    bool cascade_failed;
    const char *cascade_message;
};

typedef enum cordis_prop_kind {
    CORDIS_PROP_SERVICE = 1,
    CORDIS_PROP_ACCESSOR = 2
} cordis_prop_kind_t;

typedef struct cordis_prop_def {
    const char *name;
    cordis_prop_kind_t kind;
    cordis_accessor_get_fn get_fn;
    cordis_accessor_set_fn set_fn;
    void *userdata;
    cordis_ctx_t *owner;
    bool persistent;
} cordis_prop_def_t;

typedef struct cordis_impl cordis_impl_t;

struct cordis_impl {
    cordis_app_t *app;
    const char *name;
    const char *realm;
    cordis_value_t value;
    cordis_ctx_t *ctx;
    cordis_fiber_t *fiber;
    cordis_service_check_fn check;
    void *check_ud;
    bool active;
};

typedef struct cordis_isolate_entry {
    const char *name;
    const char *realm;
    struct cordis_isolate_entry *scope;
} cordis_isolate_entry_t;

typedef struct cordis_intercept_entry {
    const char *name;
    cordis_value_t value;
} cordis_intercept_entry_t;

typedef struct cordis_provision {
    cordis_impl_t *impl;
} cordis_provision_t;

struct cordis_ctx {
    cordis_app_t *app;
    cordis_ctx_t *parent;
    cordis_fiber_t *fiber;
    cordis_prop_t *props;
    size_t prop_count;
    cordis_isolate_entry_t *isolates;
    size_t isolate_count;
    cordis_intercept_entry_t *intercepts;
    size_t intercept_count;
};

struct cordis_effect {
    cordis_app_t *app;
    cordis_fiber_t *fiber;
    const char *label;
    cordis_cleanup_t *cleanups;
    size_t cleanup_count;
    size_t cleanup_capacity;
    bool disposed;
    bool registered;
    cordis_disposer_t disposer;
};

typedef struct cordis_binding {
    const char *name;
    cordis_impl_t *impl;
} cordis_binding_t;

typedef struct cordis_runtime cordis_runtime_t;

struct cordis_fiber {
    cordis_app_t *app;
    cordis_ctx_t *ctx;
    cordis_fiber_t *parent;
    cordis_runtime_t *runtime;
    cordis_effect_t *parent_effect; /* the "ctx.use()" effect owned by the parent fiber */
    uint64_t id;
    cordis_fiber_state_t state;
    bool disposed;
    bool failure;
    char *failure_message;
    bool has_config;
    cordis_value_t raw_config;
    cordis_value_t config;
    /* inject declarations and metadata (parallel arrays) */
    cordis_inject_entry_t *inject;
    size_t inject_count;
    /* staged bindings, parallel with inject */
    cordis_impl_t **staged;
    /* committed view */
    bool committed_valid;
    cordis_binding_t *committed;
    size_t committed_count;
    /* config update */
    bool pending_update;
    cordis_value_t pending_raw;
    cordis_value_t pending_value;
    /* effects */
    cordis_effect_t **effects;
    size_t effect_count;
    size_t effect_capacity;
    /* provisions owned by this fiber */
    cordis_provision_t *provisions;
    size_t provision_count;
    /* reentrancy */
    bool busy;
    bool advance_pending;
    bool pending_has_epoch;
    uint64_t pending_epoch;
    uint64_t epoch;
    char *missing_text;
};

struct cordis_runtime {
    cordis_app_t *app;
    const char *name;
    cordis_apply_fn apply;
    void *userdata;
    cordis_validator_fn validate;
    void *validate_ud;
    cordis_inject_entry_t *inject;
    size_t inject_count;
    cordis_fiber_t **fibers;
    size_t fiber_count;
    size_t fiber_capacity;
    bool registered;
};

typedef struct cordis_alias {
    cordis_apply_fn apply;
    void *userdata;
    cordis_component_t descriptor;
} cordis_alias_t;

typedef struct cordis_registry {
    cordis_runtime_t **runtimes;
    size_t runtime_count;
    size_t runtime_capacity;
    cordis_alias_t *aliases;
    size_t alias_count;
    size_t alias_capacity;
} cordis_registry_t;

typedef struct cordis_store_entry {
    const char *key;
    cordis_impl_t *impl;
} cordis_store_entry_t;

typedef struct cordis_realm {
    const char *name;
    uint64_t id;
    bool used;
} cordis_realm_t;

struct cordis_namespace {
    cordis_app_t *app;
    cordis_ctx_t *ctx;
    const char *prefix;
};

struct cordis_app {
    cordis_ctx_t *root;
    cordis_fiber_t *root_fiber;
    cordis_event_emitter_t global_events;
    cordis_event_emitter_t registry_events;
    cordis_registry_t registry;
    cordis_prop_def_t *props;
    size_t prop_count;
    size_t prop_capacity;
    cordis_store_entry_t *store;
    size_t store_count;
    size_t store_capacity;
    cordis_realm_t *realms;
    size_t realm_count;
    size_t realm_capacity;
    cordis_error_state_t error;
    /* allocation tracker (raw malloc/realloc, released last) */
    void **allocations;
    size_t allocation_count;
    size_t allocation_capacity;
    uint64_t next_fiber_id;
    uint64_t next_realm_id;
    uint64_t next_scope_id;
    bool freeing;
};

/* ---- memory and error helpers (context.c) ---- */
void *app_alloc(cordis_app_t *app, size_t size);
void *app_calloc(cordis_app_t *app, size_t count, size_t size);
char *app_strdup(cordis_app_t *app, const char *text);
char *app_strndup(cordis_app_t *app, const char *text, size_t length);
char *app_vformat(cordis_app_t *app, const char *fmt, va_list args);
char *app_format(cordis_app_t *app, const char *fmt, ...);
void *app_grow(cordis_app_t *app, const void *old_items, size_t old_count, size_t new_count, size_t element_size);
void app_error(cordis_app_t *app, int code, const char *fmt, ...);
void app_error_set(cordis_app_t *app, int code, const char *message);
void app_error_clear(cordis_app_t *app);
cordis_error_state_t app_error_save(const cordis_app_t *app);
void app_error_restore(cordis_app_t *app, cordis_error_state_t state);

/* ---- properties (context.c) ---- */
cordis_prop_def_t *app_find_property(cordis_app_t *app, const char *name);
cordis_prop_def_t *app_define_property(cordis_app_t *app, const char *name, cordis_prop_kind_t kind,
    cordis_ctx_t *owner, bool persistent);
cordis_ctx_t *ctx_create(cordis_app_t *app, cordis_ctx_t *parent, cordis_fiber_t *fiber);
bool ctx_own_property(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value);
bool ctx_set_own_property(cordis_ctx_t *ctx, const char *name, cordis_value_t value);

/* ---- events (events.c) ---- */
void events_init(cordis_event_emitter_t *emitter, cordis_app_t *app, cordis_ctx_t *owner, bool registry);
int events_on_owned(cordis_event_emitter_t *emitter, cordis_ctx_t *owner, const char *name,
    cordis_listener_fn listener, void *userdata, const cordis_event_options_t *options, bool once,
    cordis_disposer_t *out_disposer);
int events_emit_internal(cordis_event_emitter_t *emitter, const char *name, const cordis_value_t *args,
    size_t argc, cordis_event_filter_fn filter, void *filter_ud);
int events_forward_on(cordis_app_t *app, cordis_ctx_t *owner, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, bool once, cordis_disposer_t *out_disposer);

/* ---- fiber helpers (fiber.c) ---- */
void fiber_set_state(cordis_fiber_t *fiber, cordis_fiber_state_t state);
void fiber_report_error(cordis_fiber_t *fiber, const char *message);
int fiber_spawn(cordis_ctx_t *ctx, cordis_runtime_t *runtime, cordis_value_t raw_config,
    cordis_fiber_t **out_fiber);
void fiber_advance(cordis_fiber_t *fiber);
void fiber_advance_with_epoch(cordis_fiber_t *fiber, uint64_t epoch);
void fiber_bump(cordis_fiber_t *fiber);
int fiber_set_inject_entries(cordis_fiber_t *fiber, const cordis_inject_entry_t *entries, size_t count);
void fiber_notify(cordis_fiber_t *fiber, const char *name);
void fiber_unload(cordis_fiber_t *fiber);
void fiber_remove_effect(cordis_fiber_t *fiber, cordis_effect_t *effect);
int root_restart(cordis_app_t *app);
int fiber_validate_raw(cordis_fiber_t *fiber, cordis_value_t raw, cordis_value_t *out, char *err, size_t errcap);

/* ---- services (service.c) ---- */
int service_impl_for(cordis_ctx_t *ctx, const char *name, bool strict_ready, cordis_impl_t **out_impl);
bool service_stage(cordis_fiber_t *fiber, const char *name);
bool service_stage_all(cordis_fiber_t *fiber);
void service_commit(cordis_fiber_t *fiber);
bool service_committable(cordis_fiber_t *fiber);
cordis_impl_t *service_find_committed(cordis_fiber_t *fiber, const char *name);
int service_get_impl(cordis_ctx_t *ctx, const char *name, bool allow_missing, cordis_impl_t **out_impl,
    cordis_fiber_t **out_owner_fiber);
int service_ctx_get(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value, bool checked);
int service_ctx_set(cordis_ctx_t *ctx, const char *name, cordis_value_t value);
int service_notify_name(cordis_app_t *app, const char *name);
void service_notify_realm(cordis_app_t *app, const char *name, const char *realm, cordis_value_t value);
void service_notify_fiber_provisions(cordis_fiber_t *fiber);
void service_rebuild_missing(cordis_fiber_t *fiber);
const char *service_realm_for(cordis_ctx_t *ctx, const char *name, bool create);
cordis_isolate_entry_t *ctx_isolate_entry(cordis_ctx_t *ctx, const char *name);
cordis_realm_t *app_realm_get(cordis_app_t *app, const char *name, bool create);

/* ---- registry / components (component.c) ---- */
cordis_runtime_t *registry_find_runtime(cordis_app_t *app, cordis_apply_fn apply, void *userdata);
int registry_resolve(cordis_app_t *app, const cordis_component_t *component, cordis_component_t *out_resolved,
    cordis_runtime_t **out_runtime);
int registry_create_runtime(cordis_app_t *app, const cordis_component_t *component, cordis_runtime_t **out_runtime);
void registry_unregister_runtime(cordis_runtime_t *runtime);
void registry_emit(cordis_app_t *app, const char *name, size_t argc, ...);

#endif /* CORDIS_INTERNAL_H */
