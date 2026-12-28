#ifndef CORDIS_H
#define CORDIS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(CORDIS_BUILD_SHARED)
#  ifdef CORDIS_BUILDING
#    define CORDIS_API __declspec(dllexport)
#  else
#    define CORDIS_API __declspec(dllimport)
#  endif
#else
#  define CORDIS_API
#endif

typedef struct cordis_app cordis_app_t;
typedef struct cordis_ctx cordis_ctx_t;
typedef struct cordis_fiber cordis_fiber_t;
typedef struct cordis_event_emitter cordis_event_emitter_t;
typedef struct cordis_event cordis_event_t;
typedef struct cordis_effect cordis_effect_t;
typedef struct cordis_inject_entry cordis_inject_entry_t;
typedef struct cordis_runtime cordis_runtime_t;

/* ------------------------------------------------------------------------- */
/* Errors and values                                                          */
/* ------------------------------------------------------------------------- */

typedef enum cordis_err {
    CORDIS_OK = 0,
    CORDIS_ERR_INVALID = -1,
    CORDIS_ERR_NOT_LIVE = -2,
    CORDIS_ERR_DISPOSED = -3,
    CORDIS_ERR_VALIDATION = -4,
    CORDIS_ERR_EVENT = -5,
    CORDIS_ERR_ACCESS = -6,
    CORDIS_ERR_CONFLICT = -7,
    CORDIS_ERR_EFFECT = -8,
    CORDIS_ERR_CASCADE = -9,
    CORDIS_ERR_STATE = -10,
    CORDIS_ERR_NOT_FOUND = -11,
    CORDIS_ERR_NOMEM = -12
} cordis_err_t;

typedef enum cordis_type {
    CORDIS_NULL = 0,
    CORDIS_BOOL,
    CORDIS_INT,
    CORDIS_DOUBLE,
    CORDIS_STRING,
    CORDIS_PTR
} cordis_type_t;

typedef struct cordis_value {
    cordis_type_t type;
    union {
        int b;
        int64_t i;
        double d;
        const char *s;
        void *p;
    } as;
} cordis_value_t;

CORDIS_API cordis_value_t cordis_null(void);
CORDIS_API cordis_value_t cordis_bool(int value);
CORDIS_API cordis_value_t cordis_int(int64_t value);
CORDIS_API cordis_value_t cordis_double(double value);
CORDIS_API cordis_value_t cordis_string(const char *value);
CORDIS_API cordis_value_t cordis_ptr(void *value);
CORDIS_API bool cordis_value_is_null(cordis_value_t value);
CORDIS_API const char *cordis_type_name(cordis_type_t type);

/* ------------------------------------------------------------------------- */
/* Cleanups and disposers                                                     */
/* ------------------------------------------------------------------------- */

/* Returns NULL on success or a human-readable error string on failure. */
typedef const char *(*cordis_cleanup_fn)(void *data);

typedef struct cordis_cleanup {
    cordis_cleanup_fn fn;
    void *data;
} cordis_cleanup_t, cordis_disposer_t;

CORDIS_API const char *cordis_disposer_call(const cordis_disposer_t *disposer);
CORDIS_API void cordis_disposer_clear(cordis_disposer_t *disposer);

/* ------------------------------------------------------------------------- */
/* Events                                                                     */
/* ------------------------------------------------------------------------- */

typedef cordis_value_t (*cordis_listener_fn)(cordis_event_t *ev, void *userdata);

typedef struct cordis_event_options {
    bool prepend;
    bool global;
    const char *label;
} cordis_event_options_t;

typedef bool (*cordis_event_filter_fn)(void *userdata, cordis_ctx_t *listener_ctx);

typedef cordis_value_t (*cordis_cascade_terminal_fn)(const cordis_value_t *args, size_t argc, void *userdata);

CORDIS_API const char *cordis_event_name(const cordis_event_t *ev);
CORDIS_API size_t cordis_event_argc(const cordis_event_t *ev);
CORDIS_API cordis_value_t cordis_event_arg(const cordis_event_t *ev, size_t index);
CORDIS_API cordis_ctx_t *cordis_event_ctx(const cordis_event_t *ev);
CORDIS_API void cordis_event_fail(cordis_event_t *ev, const char *message);
CORDIS_API cordis_value_t cordis_event_next(cordis_event_t *ev);

CORDIS_API int cordis_events_on(cordis_event_emitter_t *emitter, const char *name,
    cordis_listener_fn listener, void *userdata, const cordis_event_options_t *options,
    cordis_disposer_t *out_disposer);
CORDIS_API int cordis_events_once(cordis_event_emitter_t *emitter, const char *name,
    cordis_listener_fn listener, void *userdata, const cordis_event_options_t *options,
    cordis_disposer_t *out_disposer);
CORDIS_API int cordis_events_emit(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc);
CORDIS_API int cordis_events_emit_async(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc);
CORDIS_API int cordis_events_bail(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc, cordis_value_t *out_value);
CORDIS_API int cordis_events_bail_async(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc, cordis_value_t *out_value);
CORDIS_API int cordis_events_cascade(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc, cordis_cascade_terminal_fn terminal_fn,
    void *terminal_ud, cordis_value_t *out_value);
CORDIS_API int cordis_events_emit_filtered(cordis_event_emitter_t *emitter, const char *name,
    const cordis_value_t *args, size_t argc, cordis_event_filter_fn filter, void *filter_ud);
CORDIS_API cordis_ctx_t *cordis_events_owner(const cordis_event_emitter_t *emitter);

/* ------------------------------------------------------------------------- */
/* Contexts                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct cordis_prop {
    const char *name;
    cordis_value_t value;
} cordis_prop_t;

CORDIS_API cordis_ctx_t *cordis_ctx_new(void);
CORDIS_API void cordis_ctx_free(cordis_ctx_t *ctx);
CORDIS_API cordis_ctx_t *cordis_ctx_root(const cordis_ctx_t *ctx);
CORDIS_API cordis_app_t *cordis_ctx_app(const cordis_ctx_t *ctx);
CORDIS_API cordis_fiber_t *cordis_ctx_fiber(const cordis_ctx_t *ctx);
CORDIS_API cordis_event_emitter_t *cordis_ctx_events(cordis_ctx_t *ctx);
CORDIS_API cordis_event_emitter_t *cordis_ctx_registry_events(cordis_ctx_t *ctx);

CORDIS_API cordis_ctx_t *cordis_ctx_extend(cordis_ctx_t *ctx, const cordis_prop_t *props, size_t count);
CORDIS_API cordis_ctx_t *cordis_ctx_extend1(cordis_ctx_t *ctx, const char *name, cordis_value_t value);
/* label == 0 allocates a fresh realm; a non-zero label joins that shared realm. */
CORDIS_API cordis_ctx_t *cordis_ctx_isolate(cordis_ctx_t *ctx, const char *name, uint64_t label);
CORDIS_API cordis_ctx_t *cordis_ctx_intercept(cordis_ctx_t *ctx, const char *name, cordis_value_t value);

CORDIS_API int cordis_ctx_dispose(cordis_ctx_t *ctx);
CORDIS_API int cordis_ctx_get(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value);
CORDIS_API int cordis_ctx_get_unchecked(cordis_ctx_t *ctx, const char *name, cordis_value_t *out_value);
CORDIS_API int cordis_ctx_set(cordis_ctx_t *ctx, const char *name, cordis_value_t value);

CORDIS_API const char *cordis_ctx_error(const cordis_ctx_t *ctx);
CORDIS_API int cordis_ctx_error_code(const cordis_ctx_t *ctx);
CORDIS_API int cordis_ctx_fail(cordis_ctx_t *ctx, const char *fmt, ...);

CORDIS_API int cordis_ctx_on(cordis_ctx_t *ctx, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, cordis_disposer_t *out_disposer);
CORDIS_API int cordis_ctx_once(cordis_ctx_t *ctx, const char *name, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, cordis_disposer_t *out_disposer);
CORDIS_API int cordis_ctx_emit(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc);
CORDIS_API int cordis_ctx_emit_async(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc);
CORDIS_API int cordis_ctx_bail(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_value_t *out_value);
CORDIS_API int cordis_ctx_bail_async(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_value_t *out_value);
CORDIS_API int cordis_ctx_cascade(cordis_ctx_t *ctx, const char *name, const cordis_value_t *args, size_t argc,
    cordis_cascade_terminal_fn terminal_fn, void *terminal_ud, cordis_value_t *out_value);

/* ------------------------------------------------------------------------- */
/* Effects                                                                    */
/* ------------------------------------------------------------------------- */

/* Return 0 on success; on failure call cordis_ctx_fail() and return non-zero. */
typedef int (*cordis_effect_setup_fn)(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata);

CORDIS_API int cordis_effect(cordis_ctx_t *ctx, cordis_effect_setup_fn setup, void *userdata,
    const char *label, cordis_disposer_t *out_disposer);
CORDIS_API int cordis_effect_add(cordis_effect_t *effect, cordis_cleanup_t cleanup);
CORDIS_API int cordis_effect_dispose(cordis_disposer_t *disposer);
CORDIS_API bool cordis_effect_is_disposed(const cordis_effect_t *effect);
/* Diagnostic label of an effect (effect-disposer equivalent of getEffects()). */
CORDIS_API const char *cordis_effect_label(const cordis_effect_t *effect);
/* Detach an effect disposer from its fiber's automatic disposal; the caller stays responsible. */
CORDIS_API int cordis_effect_leak(cordis_fiber_t *fiber, const cordis_disposer_t *disposer);

/* ------------------------------------------------------------------------- */
/* Fibers                                                                     */
/* ------------------------------------------------------------------------- */

typedef enum cordis_fiber_state {
    CORDIS_FIBER_PENDING = 0,
    CORDIS_FIBER_VALIDATING,
    CORDIS_FIBER_LOADING,
    CORDIS_FIBER_ACTIVE,
    CORDIS_FIBER_UPDATING,
    CORDIS_FIBER_UNLOADING,
    CORDIS_FIBER_FAILED,
    CORDIS_FIBER_DISPOSED
} cordis_fiber_state_t;

CORDIS_API uint64_t cordis_fiber_id(const cordis_fiber_t *fiber);
CORDIS_API const char *cordis_fiber_name(const cordis_fiber_t *fiber);
CORDIS_API cordis_fiber_state_t cordis_fiber_state(const cordis_fiber_t *fiber);
CORDIS_API const char *cordis_fiber_state_name(cordis_fiber_state_t state);
CORDIS_API bool cordis_fiber_is_live(const cordis_fiber_t *fiber);
CORDIS_API bool cordis_fiber_is_ready(const cordis_fiber_t *fiber);
CORDIS_API bool cordis_fiber_is_disposed(const cordis_fiber_t *fiber);
CORDIS_API cordis_fiber_t *cordis_fiber_parent(const cordis_fiber_t *fiber);
CORDIS_API cordis_ctx_t *cordis_fiber_ctx(const cordis_fiber_t *fiber);
CORDIS_API const char *cordis_fiber_failure(const cordis_fiber_t *fiber);
CORDIS_API const char *cordis_fiber_missing(const cordis_fiber_t *fiber);
CORDIS_API cordis_value_t cordis_fiber_config(const cordis_fiber_t *fiber);
CORDIS_API cordis_value_t cordis_fiber_raw_config(const cordis_fiber_t *fiber);
CORDIS_API const cordis_inject_entry_t *cordis_fiber_inject(const cordis_fiber_t *fiber, size_t *out_count);
/* Effects currently registered on the fiber, in registration order (getEffects()). */
CORDIS_API size_t cordis_fiber_effect_count(const cordis_fiber_t *fiber);
CORDIS_API cordis_effect_t *cordis_fiber_effect(const cordis_fiber_t *fiber, size_t index);
CORDIS_API cordis_runtime_t *cordis_fiber_runtime(const cordis_fiber_t *fiber);

CORDIS_API int cordis_fiber_update(cordis_fiber_t *fiber, cordis_value_t raw_config);
CORDIS_API int cordis_fiber_set_inject(cordis_fiber_t *fiber, const char *const *names, size_t count);
CORDIS_API int cordis_fiber_dispose(cordis_fiber_t *fiber);
CORDIS_API int cordis_fiber_restart(cordis_fiber_t *fiber);
CORDIS_API bool cordis_fiber_signal(const cordis_fiber_t *fiber);
CORDIS_API int cordis_fiber_task(cordis_fiber_t *fiber, int (*task)(cordis_ctx_t *ctx, void *userdata), void *userdata);

/* ------------------------------------------------------------------------- */
/* Components                                                                 */
/* ------------------------------------------------------------------------- */

/* Return 0 on success. On failure call cordis_ctx_fail() and return non-zero. */
typedef int (*cordis_apply_fn)(cordis_ctx_t *ctx, cordis_value_t config,
    cordis_cleanup_t *out_cleanup, void *userdata);

/* Validate raw config into *out. Return 0 on success; write a message to errbuf and return non-zero on failure. */
typedef int (*cordis_validator_fn)(cordis_value_t raw, cordis_value_t *out,
    char *errbuf, size_t errcap, void *userdata);

struct cordis_inject_entry {
    const char *name;
    cordis_value_t config;
};

typedef struct cordis_component {
    const char *name;
    cordis_apply_fn apply;
    void *userdata;
    cordis_validator_fn validate;
    void *validate_ud;
    const cordis_inject_entry_t *inject;
    size_t inject_count;
} cordis_component_t;

/* Built-in validators. Extra user data is the relevant config; pass NULL for defaults. */
CORDIS_API int cordis_validate_int_range(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata);
CORDIS_API int cordis_validate_string(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata);
CORDIS_API int cordis_validate_pointer(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata);
CORDIS_API int cordis_validate_non_null(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata);

typedef struct cordis_int_range {
    int64_t min;
    int64_t max;
} cordis_int_range_t;

CORDIS_API int cordis_ctx_use(cordis_ctx_t *ctx, const cordis_component_t *component,
    cordis_value_t config, cordis_fiber_t **out_fiber);
CORDIS_API int cordis_ctx_plugin(cordis_ctx_t *ctx, const cordis_component_t *component,
    cordis_value_t config, cordis_fiber_t **out_fiber);
CORDIS_API int cordis_ctx_inject(cordis_ctx_t *ctx, const cordis_inject_entry_t *inject, size_t inject_count,
    cordis_apply_fn apply, void *userdata, const char *name, cordis_value_t config, cordis_fiber_t **out_fiber);
CORDIS_API int cordis_registry_replace(cordis_ctx_t *ctx, const cordis_component_t *old_component,
    const cordis_component_t *new_component, size_t *out_replaced);
/* Component registry queries (equivalent to ctx[Context.components].get/has/keys/values). */
CORDIS_API cordis_runtime_t *cordis_registry_get(const cordis_ctx_t *ctx, const cordis_component_t *component);
CORDIS_API bool cordis_registry_has(const cordis_ctx_t *ctx, const cordis_component_t *component);
CORDIS_API size_t cordis_registry_count(const cordis_ctx_t *ctx);
CORDIS_API cordis_runtime_t *cordis_registry_at(const cordis_ctx_t *ctx, size_t index);
CORDIS_API const char *cordis_runtime_name(const cordis_runtime_t *runtime);
CORDIS_API size_t cordis_runtime_fiber_count(const cordis_runtime_t *runtime);
CORDIS_API cordis_fiber_t *cordis_runtime_fiber(const cordis_runtime_t *runtime, size_t index);
CORDIS_API int cordis_registry_on(cordis_ctx_t *ctx, const char *event, cordis_listener_fn listener,
    void *userdata, const cordis_event_options_t *options, cordis_disposer_t *out_disposer);

/* ------------------------------------------------------------------------- */
/* Services, reflection, isolation and namespaces                             */
/* ------------------------------------------------------------------------- */

/* Return true when the service is available to the dependent context. */
typedef bool (*cordis_service_check_fn)(cordis_ctx_t *dependent_ctx, cordis_value_t value, void *userdata);

CORDIS_API int cordis_ctx_provide(cordis_ctx_t *ctx, const char *name, cordis_value_t value,
    cordis_service_check_fn check, void *check_ud, cordis_disposer_t *out_disposer);
CORDIS_API int cordis_ctx_provide1(cordis_ctx_t *ctx, const char *name, cordis_value_t value,
    cordis_disposer_t *out_disposer);

typedef int (*cordis_accessor_get_fn)(cordis_ctx_t *ctx, cordis_value_t *out_value, void *userdata);
typedef int (*cordis_accessor_set_fn)(cordis_ctx_t *ctx, cordis_value_t value, void *userdata);

CORDIS_API int cordis_ctx_accessor(cordis_ctx_t *ctx, const char *name, cordis_accessor_get_fn get_fn,
    cordis_accessor_set_fn set_fn, void *userdata, cordis_disposer_t *out_disposer);
typedef int (*cordis_mixin_get_fn)(cordis_ctx_t *ctx, cordis_value_t service, cordis_value_t *out_value, void *userdata);
typedef int (*cordis_mixin_set_fn)(cordis_ctx_t *ctx, cordis_value_t service, cordis_value_t value, void *userdata);

CORDIS_API int cordis_ctx_mixin(cordis_ctx_t *ctx, const char *source_service, const char *alias,
    cordis_mixin_get_fn field_get, cordis_mixin_set_fn field_set, void *userdata,
    cordis_disposer_t *out_disposer);

typedef struct cordis_namespace cordis_namespace_t;

typedef int (*cordis_namespace_set_fn)(cordis_ctx_t *ctx, cordis_value_t value, void *userdata);

CORDIS_API int cordis_ctx_namespace(cordis_ctx_t *ctx, const char *prefix,
    cordis_disposer_t *out_disposer);
CORDIS_API int cordis_namespace_get(cordis_ctx_t *ctx, const char *prefix, const char *key,
    cordis_value_t *out_value);
CORDIS_API int cordis_namespace_set(cordis_ctx_t *ctx, const char *prefix, const char *key,
    cordis_value_t value);

/* Intercept metadata merging. merge receives overlays ordered outer -> inner. */
typedef cordis_value_t (*cordis_merge_fn)(const cordis_value_t *values, size_t count, void *userdata);

CORDIS_API int cordis_ctx_resolve_intercept_ex(cordis_ctx_t *use_ctx, cordis_ctx_t *def_ctx,
    const char *name, cordis_merge_fn merge, void *merge_ud, cordis_value_t *out_value);
CORDIS_API int cordis_ctx_resolve_intercept(cordis_ctx_t *ctx, const char *name,
    cordis_merge_fn merge, void *merge_ud, cordis_value_t *out_value);

#ifdef __cplusplus
}
#endif

#endif /* CORDIS_H */
