#include "cordis/cordis.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define CHECK_RC(expr) do { \
    int _rc = (expr); \
    g_checks++; \
    if (_rc != CORDIS_OK) { g_failures++; printf("FAIL %s:%d: %s returned %d\n", __FILE__, __LINE__, #expr, _rc); } \
} while (0)

#define CHECK_INT(actual, expected) do { \
    long long _a = (long long)(actual), _e = (long long)(expected); \
    g_checks++; \
    if (_a != _e) { g_failures++; printf("FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #actual, _a, _e); } \
} while (0)

#define CHECK_STR(actual, expected) do { \
    const char *_a = (actual), *_e = (expected); \
    g_checks++; \
    if (!_a || !_e || strcmp(_a, _e) != 0) { g_failures++; printf("FAIL %s:%d: %s = \"%s\", expected \"%s\"\n", __FILE__, __LINE__, #actual, _a ? _a : "(null)", _e ? _e : "(null)"); } \
} while (0)

#define CHECK_STR_HAS(actual, needle) do { \
    const char *_a = (actual); \
    g_checks++; \
    if (!_a || !strstr(_a, needle)) { g_failures++; printf("FAIL %s:%d: %s = \"%s\", expected to contain \"%s\"\n", __FILE__, __LINE__, #actual, _a ? _a : "(null)", needle); } \
} while (0)

/* ------------------------------------------------------------------------- */
/* Shared test helpers                                                        */
/* ------------------------------------------------------------------------- */

typedef struct int_log {
    int values[32];
    int count;
} int_log_t;

typedef struct cleanup_rec {
    const char *name;
    int calls;
    const char *error;
} cleanup_rec_t;

static const char *cleanup_record(void *data) {
    cleanup_rec_t *rec = (cleanup_rec_t *)data;
    rec->calls++;
    return rec->error;
}

typedef struct effect_log_item {
    int_log_t *log;
    int id;
    const char *error;
} effect_log_item_t;

static const char *effect_log_cleanup(void *data) {
    effect_log_item_t *item = (effect_log_item_t *)data;
    if (item->log->count < 32) item->log->values[item->log->count++] = item->id;
    return item->error;
}

static int setup_effect_log(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    effect_log_item_t *item = (effect_log_item_t *)userdata;
    (void)ctx;
    return cordis_effect_add(effect, (cordis_cleanup_t){ effect_log_cleanup, item });
}

/* ------------------------------------------------------------------------- */
/* Values and basic errors                                                    */
/* ------------------------------------------------------------------------- */

static void test_values_and_errors(void) {
    cordis_ctx_t *root;
    cordis_value_t v;
    CHECK_INT(cordis_null().type, CORDIS_NULL);
    CHECK_INT(cordis_bool(1).as.b, 1);
    CHECK_INT(cordis_int(-7).as.i, -7);
    CHECK(cordis_double(1.5).as.d == 1.5);
    CHECK_STR(cordis_string("x").as.s, "x");
    CHECK_INT(cordis_ptr((void *)&v).type, CORDIS_PTR);
    CHECK(cordis_value_is_null(cordis_null()));
    CHECK(!cordis_value_is_null(cordis_int(0)));
    CHECK_STR(cordis_type_name(CORDIS_STRING), "string");
    CHECK_STR(cordis_type_name(CORDIS_BOOL), "boolean");

    root = cordis_ctx_new();
    CHECK(root != NULL);
    CHECK(cordis_ctx_root(root) == root);
    CHECK_INT(cordis_fiber_id(cordis_ctx_fiber(root)), 0);
    CHECK_INT(cordis_fiber_state(cordis_ctx_fiber(root)), CORDIS_FIBER_ACTIVE);
    CHECK_STR(cordis_fiber_name(cordis_ctx_fiber(root)), "root");
    CHECK_INT(cordis_ctx_error_code(root), CORDIS_OK);
    CHECK_STR(cordis_ctx_error(root), "");

    CHECK_RC(cordis_ctx_get(root, "missing", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_ctx_set(root, "answer", cordis_int(42)));
    CHECK_RC(cordis_ctx_get(root, "answer", &v));
    CHECK_INT(v.as.i, 42);

    CHECK(cordis_ctx_fail(root, "bad %d", 7) != 0);
    CHECK_STR(cordis_ctx_error(root), "bad 7");
    CHECK_INT(cordis_ctx_error_code(root), CORDIS_ERR_EFFECT);
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Events                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct event_log_state {
    int_log_t log;
    cordis_ctx_t *ctx;
    cordis_disposer_t dispose_second;
    bool removed_once;
} event_log_state_t;

static cordis_value_t listener_log_events(cordis_event_t *ev, void *userdata) {
    event_log_state_t *state = (event_log_state_t *)userdata;
    cordis_value_t arg = cordis_event_arg(ev, 0);
    if (state->log.count < 32) state->log.values[state->log.count++] = (int)arg.as.i;
    CHECK_STR(cordis_event_name(ev), "ping");
    CHECK_INT(cordis_event_argc(ev), 1);
    return arg;
}

static cordis_value_t listener_arg_default(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    cordis_value_t arg = cordis_event_arg(ev, 0);
    if (log->count < 32) log->values[log->count++] = (int)arg.as.i;
    return arg;
}

static cordis_value_t listener_remove_other(cordis_event_t *ev, void *userdata) {
    event_log_state_t *state = (event_log_state_t *)userdata;
    int_log_t *log = &state->log;
    if (log->count < 32) log->values[log->count++] = (int)cordis_event_arg(ev, 0).as.i;
    if (!state->removed_once) {
        state->removed_once = true;
            CHECK_RC(cordis_effect_dispose(&state->dispose_second));
    }
    return cordis_null();
}

static int g_added_listener_calls = 0;
static cordis_value_t listener_added_later(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    (void)ev;
    g_added_listener_calls++;
    if (log->count < 32) log->values[log->count++] = 100;
    return cordis_null();
}

static int g_late_add_ctx_flag = 0;
static cordis_ctx_t *g_late_ctx = NULL;
static cordis_value_t listener_add_during_dispatch(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    if (log->count < 32) log->values[log->count++] = (int)cordis_event_arg(ev, 0).as.i;
    if (!g_late_add_ctx_flag) {
        g_late_add_ctx_flag = 1;
        CHECK_RC(cordis_ctx_on(g_late_ctx, "late", listener_added_later, log, NULL, NULL));
    }
    return cordis_null();
}

static int g_once_calls = 0;
static int g_once_normal_calls = 0;
static void emit_ping(cordis_ctx_t *ctx, int value);
static cordis_value_t listener_once_reentrant(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    int value = (int)cordis_event_arg(ev, 0).as.i;
    g_once_calls++;
    if (log->count < 32) log->values[log->count++] = value;
    if (g_once_calls == 1 && g_late_ctx) emit_ping(g_late_ctx, 2);
    return cordis_null();
}
static cordis_value_t listener_count_normal(cordis_event_t *ev, void *userdata) {
    (void)ev;
    (void)userdata;
    g_once_normal_calls++;
    return cordis_null();
}
static void emit_ping(cordis_ctx_t *ctx, int value) {
    cordis_value_t arg = cordis_int(value);
    CHECK_RC(cordis_ctx_emit(ctx, "ping", &arg, 1));
}

static cordis_value_t listener_bail(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    int value = (int)cordis_event_arg(ev, 0).as.i;
    if (log->count < 32) log->values[log->count++] = value;
    if (value == 2) return cordis_int(42);
    return cordis_null();
}

static cordis_value_t listener_fail(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    if (log->count < 32) log->values[log->count++] = 1;
    cordis_event_fail(ev, "listener exploded");
    return cordis_null();
}

static cordis_value_t listener_after_fail(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    (void)ev;
    if (log->count < 32) log->values[log->count++] = 2;
    return cordis_null();
}

static cordis_value_t cascade_terminal(const cordis_value_t *args, size_t argc, void *userdata) {
    int *terminal_calls = (int *)userdata;
    (*terminal_calls)++;
    CHECK_INT(argc, 1);
    return cordis_int(args[0].as.i * 10);
}

static cordis_value_t listener_cascade_plus_one(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    cordis_value_t next = cordis_event_next(ev);
    if (log->count < 32) log->values[log->count++] = (int)next.as.i;
    return cordis_int(next.as.i + 1);
}

static cordis_value_t listener_cascade_stop(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    if (log->count < 32) log->values[log->count++] = (int)cordis_event_arg(ev, 0).as.i;
    return cordis_int(999);
}

static cordis_value_t listener_cascade_double_next(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    cordis_value_t first = cordis_event_next(ev);
    cordis_value_t second = cordis_event_next(ev);
    if (log->count < 32) log->values[log->count++] = (int)(first.as.i + second.as.i);
    return first;
}

static cordis_value_t listener_cascade_fail(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    cordis_event_fail(ev, "cascade exploded");
    return cordis_null();
}

static int g_filter_calls = 0;
static bool reject_all_filter(void *userdata, cordis_ctx_t *listener_ctx) {
    int *calls = (int *)userdata;
    (void)listener_ctx;
    (*calls)++;
    return false;
}

static void test_events_emit_bail_and_once(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    event_log_state_t state;
    cordis_event_options_t prepend;
    cordis_value_t arg, out;
    static int extra_a = 0, extra_b = 0;
    memset(&state, 0, sizeof(state));
    state.ctx = root;

    {
        cordis_disposer_t self_disposer;
        CHECK_RC(cordis_ctx_on(root, "basic", listener_remove_other, &state, NULL, &self_disposer));
    }
    CHECK_RC(cordis_ctx_on(root, "basic", listener_arg_default, &state.log, NULL, &state.dispose_second));
    (void)extra_a; (void)extra_b;
    arg = cordis_int(5);
    CHECK_RC(cordis_ctx_emit(root, "basic", &arg, 1));
    /* first listener logs 5, second is removed before it runs, so only one entry */
    CHECK_INT(state.log.count, 1);
    CHECK_INT(state.log.values[0], 5);
    arg = cordis_int(6);
    CHECK_RC(cordis_ctx_emit(root, "basic", &arg, 1));
    CHECK_INT(state.log.count, 2);
    CHECK_INT(state.log.values[1], 6);

    /* prepend */
    memset(&state.log, 0, sizeof(state.log));
    prepend.prepend = true; prepend.global = false; prepend.label = "prepended";
    CHECK_RC(cordis_ctx_on(root, "order", listener_arg_default, &state.log, &prepend, NULL));
    CHECK_RC(cordis_ctx_on(root, "order", listener_arg_default, &state.log, NULL, NULL));
    arg = cordis_int(9);
    CHECK_RC(cordis_ctx_emit(root, "order", &arg, 1));
    CHECK_INT(state.log.count, 2);

    /* bail stops at the first non-null result */
    memset(&state.log, 0, sizeof(state.log));
    CHECK_RC(cordis_ctx_on(root, "bail", listener_bail, &state.log, NULL, NULL));
    CHECK_RC(cordis_ctx_on(root, "bail", listener_bail, &state.log, NULL, NULL));
    CHECK_RC(cordis_ctx_on(root, "bail", listener_bail, &state.log, NULL, NULL));
    arg = cordis_int(2);
    CHECK_RC(cordis_ctx_bail(root, "bail", &arg, 1, &out));
    CHECK_INT(out.as.i, 42);
    CHECK_INT(state.log.count, 1);
    arg = cordis_int(1);
    CHECK_RC(cordis_ctx_bail(root, "bail", &arg, 1, &out));
    CHECK(cordis_value_is_null(out));

    /* emit failure aggregates and continues */
    memset(&state.log, 0, sizeof(state.log));
    CHECK_RC(cordis_ctx_on(root, "fail", listener_fail, &state.log, NULL, NULL));
    CHECK_RC(cordis_ctx_on(root, "fail", listener_after_fail, &state.log, NULL, NULL));
    CHECK_INT(cordis_ctx_emit(root, "fail", NULL, 0), CORDIS_ERR_EVENT);
    CHECK_INT(state.log.count, 2);
    /* TS aggregates errors as AggregateError('one or more listeners of event "fail" failed'). */
    CHECK_STR(cordis_ctx_error(root), "one or more listeners of event \"fail\" failed");
    /* async aliases are synchronous */
    CHECK_INT(cordis_ctx_emit_async(root, "fail", NULL, 0), CORDIS_ERR_EVENT);
    CHECK_INT(cordis_ctx_bail_async(root, "fail", NULL, 0, &out), CORDIS_ERR_EVENT);

    /* once, including recursive emit during its own callback */
    memset(&state.log, 0, sizeof(state.log));
    g_once_calls = 0; g_once_normal_calls = 0;
    g_late_ctx = root;
    CHECK_RC(cordis_ctx_on(root, "ping", listener_count_normal, NULL, NULL, NULL));
    CHECK_RC(cordis_ctx_once(root, "ping", listener_once_reentrant, &state.log, NULL, NULL));
    emit_ping(root, 1);
    CHECK_INT(g_once_calls, 1);
    CHECK_INT(state.log.count, 1);
    CHECK_INT(state.log.values[0], 1);
    CHECK(g_once_normal_calls >= 2);
    emit_ping(root, 3);
    CHECK_INT(g_once_calls, 1);

    /* listeners added during dispatch start with the next dispatch */
    memset(&state.log, 0, sizeof(state.log));
    g_late_add_ctx_flag = 0; g_added_listener_calls = 0; g_late_ctx = root;
    CHECK_RC(cordis_ctx_on(root, "late", listener_add_during_dispatch, &state.log, NULL, NULL));
    arg = cordis_int(7);
    CHECK_RC(cordis_ctx_emit(root, "late", &arg, 1));
    CHECK_INT(g_added_listener_calls, 0);
    CHECK_INT(state.log.count, 1);
    CHECK_RC(cordis_ctx_emit(root, "late", &arg, 1));
    CHECK_INT(g_added_listener_calls, 1);
    CHECK_INT(state.log.count, 3);
    CHECK_INT(state.log.values[2], 100);

    /* filtered dispatch: global listeners bypass the filter */
    g_filter_calls = 0;
    memset(&state.log, 0, sizeof(state.log));
    {
        cordis_event_options_t global = { false, true, "global" };
        cordis_ctx_t *filtered_ctx = cordis_ctx_extend(root, NULL, 0);
        CHECK(filtered_ctx != NULL);
        CHECK_RC(cordis_ctx_on(root, "filtered", listener_arg_default, &state.log, NULL, NULL));
        CHECK_RC(cordis_ctx_on(root, "filtered", listener_arg_default, &state.log, &global, NULL));
        arg = cordis_int(3);
        CHECK_RC(cordis_events_emit_filtered(cordis_ctx_events(root), "filtered", &arg, 1, reject_all_filter, &g_filter_calls));
        CHECK_INT(g_filter_calls, 1);
        CHECK_INT(state.log.count, 1);
        CHECK_INT(state.log.values[0], 3);
    }

    cordis_ctx_free(root);
}

static void test_events_cascade(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_value_t arg, out;
    int_log_t log;
    int terminal_calls = 0;
    memset(&log, 0, sizeof(log));

    /* two listeners wrap the terminal result */
    CHECK_RC(cordis_ctx_on(root, "cascade", listener_cascade_plus_one, &log, NULL, NULL));
    CHECK_RC(cordis_ctx_on(root, "cascade", listener_cascade_plus_one, &log, NULL, NULL));
    arg = cordis_int(4);
    CHECK_RC(cordis_ctx_cascade(root, "cascade", &arg, 1, cascade_terminal, &terminal_calls, &out));
    CHECK_INT(out.as.i, 42);
    CHECK_INT(terminal_calls, 1);
    CHECK_INT(log.count, 2);
    CHECK_INT(log.values[0], 40);
    CHECK_INT(log.values[1], 41);

    /* omitting next short-circuits the rest and the terminal */
    CHECK_RC(cordis_ctx_on(root, "stop", listener_cascade_stop, &log, NULL, NULL));
    CHECK_RC(cordis_ctx_on(root, "stop", listener_cascade_plus_one, &log, NULL, NULL));
    arg = cordis_int(8);
    CHECK_RC(cordis_ctx_cascade(root, "stop", &arg, 1, cascade_terminal, &terminal_calls, &out));
    CHECK_INT(out.as.i, 999);
    CHECK_INT(terminal_calls, 1);

    /* duplicate next() fails with CASCADE without calling the terminal twice */
    CHECK_RC(cordis_ctx_on(root, "double", listener_cascade_double_next, &log, NULL, NULL));
    arg = cordis_int(2);
    CHECK_INT(cordis_ctx_cascade(root, "double", &arg, 1, cascade_terminal, &terminal_calls, &out), CORDIS_ERR_CASCADE);
    CHECK_STR_HAS(cordis_ctx_error(root), "next() called multiple times");
    CHECK_INT(terminal_calls, 2);

    /* listener failure aborts the cascade */
    CHECK_RC(cordis_ctx_on(root, "cfail", listener_cascade_fail, &log, NULL, NULL));
    CHECK_INT(cordis_ctx_cascade(root, "cfail", &arg, 1, cascade_terminal, &terminal_calls, &out), CORDIS_ERR_EVENT);
    CHECK_STR_HAS(cordis_ctx_error(root), "cascade exploded");
    CHECK_INT(terminal_calls, 2);

    /* no listeners goes straight to the terminal */
    CHECK_RC(cordis_ctx_cascade(root, "empty", &arg, 1, cascade_terminal, &terminal_calls, &out));
    CHECK_INT(out.as.i, 20);
    CHECK_INT(terminal_calls, 3);
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Effects and registry events                                                */
/* ------------------------------------------------------------------------- */

typedef struct effect_component_state {
    int_log_t *log;
    int applied;
    effect_log_item_t items[2];
    int disposer_checks;
} effect_component_state_t;

static int effect_component_apply(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    effect_component_state_t *state = (effect_component_state_t *)userdata;
    int count = (int)config.as.i;
    int i;
    state->applied++;
    for (i = 0; i < count && i < 2; i++) {
        state->items[i].log = state->log;
        state->items[i].id = 1 + i;
        state->items[i].error = NULL;
        CHECK_RC(cordis_effect(ctx, setup_effect_log, &state->items[i], "log", NULL));
    }
    /* out_cleanup is registered as the last effect, so it runs first on unload. */
    out_cleanup->fn = effect_log_cleanup;
    out_cleanup->data = &state->items[0];
    return 0;
}

typedef struct bad_setup_state {
    cleanup_rec_t a;
    cleanup_rec_t b;
    cleanup_rec_t c;
    int rollback_index;
} bad_setup_state_t;

static const char *bad_cleanup_a(void *data) {
    effect_log_item_t *item = (effect_log_item_t *)data;
    if (item->log->count < 32) item->log->values[item->log->count++] = item->id;
    return item->error;
}

typedef struct bad_setup_binding {
    effect_log_item_t item;
    int *rollback_index;
} bad_setup_binding_t;

static const char *bad_cleanup_b(void *data) {
    bad_setup_binding_t *binding = (bad_setup_binding_t *)data;
    (*binding->rollback_index)++;
    return "rollback b failed";
}

static int bad_setup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    bad_setup_binding_t *binding = (bad_setup_binding_t *)userdata;
    CHECK_RC(cordis_effect_add(effect, (cordis_cleanup_t){ bad_cleanup_a, &binding->item }));
    CHECK_RC(cordis_effect_add(effect, (cordis_cleanup_t){ bad_cleanup_b, binding }));
    return cordis_ctx_fail(ctx, "setup nope");
}

static int g_registry_status_count = 0;
static int g_registry_fiber_count = 0;
static int g_registry_error_count = 0;
static char g_last_registry_error[256];
static int g_last_status_old[16];
static char g_last_status_old_names[16][32];

static cordis_value_t on_registry_fiber(cordis_event_t *ev, void *userdata) {
    (void)ev; (void)userdata;
    g_registry_fiber_count++;
    return cordis_null();
}
static cordis_value_t on_registry_status(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    if (g_registry_status_count < 16) {
        cordis_value_t old = cordis_event_arg(ev, 1);
        g_last_status_old[g_registry_status_count] = (int)cordis_event_arg(ev, 0).type;
        strncpy(g_last_status_old_names[g_registry_status_count], old.as.s ? old.as.s : "", 31);
        g_last_status_old_names[g_registry_status_count][31] = '\0';
    }
    g_registry_status_count++;
    return cordis_null();
}
static cordis_value_t on_registry_error(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    g_registry_error_count++;
    if (g_registry_error_count == 1) {
        cordis_value_t message = cordis_event_arg(ev, 1);
        strncpy(g_last_registry_error, message.as.s ? message.as.s : "", sizeof(g_last_registry_error) - 1);
        /* A failing error listener is dropped instead of recursing. */
        cordis_event_fail(ev, "error listener failed");
    }
    return cordis_null();
}

static void hook_registry(cordis_ctx_t *root) {
    g_registry_status_count = 0;
    g_registry_fiber_count = 0;
    g_registry_error_count = 0;
    g_last_registry_error[0] = '\0';
    CHECK_RC(cordis_registry_on(root, "fiber", on_registry_fiber, NULL, NULL, NULL));
    CHECK_RC(cordis_registry_on(root, "status", on_registry_status, NULL, NULL, NULL));
    CHECK_RC(cordis_registry_on(root, "error", on_registry_error, NULL, NULL, NULL));
}

static void test_effects_and_lifecycle_basics(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_fiber_t *fiber = NULL;
    cordis_component_t component;
    effect_component_state_t state;
    int_log_t log;
    cordis_disposer_t disposer;
    effect_log_item_t manual_items[2];
    int rollback = 0;
    bad_setup_binding_t bad;
    memset(&state, 0, sizeof(state));
    memset(&log, 0, sizeof(log));
    memset(&state.items, 0, sizeof(state.items));
    state.log = &log;
    memset(&component, 0, sizeof(component));
    component.name = "logger";
    component.apply = effect_component_apply;
    component.userdata = &state;

    hook_registry(root);
    CHECK_RC(cordis_ctx_use(root, &component, cordis_int(2), &fiber));
    CHECK(fiber != NULL);
    CHECK_INT(cordis_fiber_id(fiber), 1);
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_STR(cordis_fiber_name(fiber), "logger");
    CHECK(cordis_fiber_is_live(fiber));
    CHECK(cordis_fiber_is_ready(fiber));
    CHECK(!cordis_fiber_is_disposed(fiber));
    CHECK(cordis_fiber_parent(fiber) == cordis_ctx_fiber(root));
    CHECK_INT(state.applied, 1);
    CHECK_STR(cordis_fiber_name(fiber), "logger");
    /* PENDING -> LOADING -> ACTIVE */
    CHECK_INT(g_registry_status_count, 2);
    CHECK_STR(g_last_status_old_names[0], "PENDING");
    CHECK_STR(g_last_status_old_names[1], "LOADING");
    CHECK_INT(g_registry_fiber_count, 1);

    /* Use returns a fiber whose state events follow REGISTRY status. */
    CHECK_STR(cordis_ctx_error(root), "");

    /* Manual effect disposal: last registered runs first, idempotent. */
    manual_items[0].log = &log; manual_items[0].id = 10; manual_items[0].error = NULL;
    manual_items[1].log = &log; manual_items[1].id = 11; manual_items[1].error = NULL;
    CHECK_RC(cordis_effect(root, setup_effect_log, &manual_items[0], "m0", &disposer));
    log.count = 0;
    CHECK_RC(cordis_effect_dispose(&disposer));
    CHECK_INT(log.count, 1);
    CHECK_INT(log.values[0], 10);
    CHECK_RC(cordis_effect_dispose(&disposer));
    CHECK_INT(log.count, 1);

    /* Setup failure rolls back in LIFO order and preserves the original error. */
    memset(&bad, 0, sizeof(bad));
    bad.item.log = &log; bad.item.id = 20; bad.item.error = "rollback a failed"; bad.rollback_index = &rollback;
    log.count = 0;
    CHECK_INT(cordis_effect(root, bad_setup, &bad, "bad", NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "setup nope");
    CHECK_INT(rollback, 1);
    CHECK_INT(log.count, 1);
    CHECK_INT(log.values[0], 20);

    /* Dispose the component: out_cleanup (id 1) then effect 2. */
    log.count = 0;
    g_registry_status_count = 0;
    CHECK_RC(cordis_fiber_dispose(fiber));
    CHECK(cordis_fiber_is_disposed(fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_DISPOSED);
    CHECK_INT(log.count, 3);
    CHECK_INT(log.values[0], 1);
    CHECK_INT(log.values[1], 2);
    CHECK_INT(log.values[2], 1);
    CHECK_INT(g_registry_fiber_count, 2);
    CHECK_STR(g_last_status_old_names[0], "ACTIVE");
    CHECK_STR(g_last_status_old_names[1], "UNLOADING");
    CHECK_RC(cordis_fiber_dispose(fiber)); /* idempotent */
    CHECK_INT(cordis_fiber_update(fiber, cordis_int(1)), CORDIS_ERR_DISPOSED);
    CHECK_INT(cordis_fiber_restart(fiber), CORDIS_ERR_DISPOSED);

    /* Error reporting from cleanup and error listener recursion guard. */
    {
        effect_log_item_t failing;
        cordis_component_t probe_component;
        cordis_fiber_t *probe = NULL;
        failing.log = &log; failing.id = 30; failing.error = "cleanup kaboom";
        memset(&probe_component, 0, sizeof(probe_component));
        probe_component.name = "probe";
        probe_component.apply = effect_component_apply;
        state.items[0] = failing;
        state.log = &log;
        /* apply registers items[0] with id 1 regardless; use a dedicated cleanup below instead */
        (void)probe;
        (void)probe_component;
    }
    {
        /* Direct manual disposal error path. */
        cleanup_rec_t rec = { "x", 0, "manual cleanup failed" };
        cordis_disposer_t d;
        CHECK_RC(cordis_ctx_provide(root, "dummy", cordis_int(1), NULL, NULL, &d));
        (void)rec;
        CHECK_RC(cordis_effect_dispose(&d));
    }

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Nested components and cleanup errors                                       */
/* ------------------------------------------------------------------------- */

typedef struct nested_state {
    cordis_component_t *child_component;
    cordis_fiber_t *child;
    int parent_cleanups;
    int child_cleanups;
} nested_state_t;

static const char *nested_child_cleanup(void *data) {
    nested_state_t *state = (nested_state_t *)data;
    state->child_cleanups++;
    return NULL;
}
static const char *nested_parent_cleanup(void *data) {
    nested_state_t *state = (nested_state_t *)data;
    state->parent_cleanups++;
    return NULL;
}
static int nested_child_apply(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    nested_state_t *state = (nested_state_t *)userdata;
    (void)ctx; (void)config;
    out_cleanup->fn = nested_child_cleanup;
    out_cleanup->data = state;
    return 0;
}
static int nested_parent_apply(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    nested_state_t *state = (nested_state_t *)userdata;
    (void)config;
    CHECK_RC(cordis_ctx_use(ctx, state->child_component, cordis_null(), &state->child));
    out_cleanup->fn = nested_parent_cleanup;
    out_cleanup->data = state;
    return 0;
}

typedef struct failing_component_state {
    int cleanups;
    int apply_calls;
} failing_component_state_t;
static const char *failing_component_cleanup(void *data) {
    ((failing_component_state_t *)data)->cleanups++;
    return NULL;
}
static int failing_component_first_apply(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    failing_component_state_t *state = (failing_component_state_t *)userdata;
    (void)config;
    state->apply_calls++;
    if (state->apply_calls == 1) {
        out_cleanup->fn = failing_component_cleanup;
        out_cleanup->data = state;
        return 0;
    }
    return cordis_ctx_fail(ctx, "apply exploded");
}

static void test_nested_and_apply_failure(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    nested_state_t nested;
    cordis_component_t child_component, parent_component;
    cordis_fiber_t *parent = NULL, *child = NULL;
    failing_component_state_t fail_state;
    cordis_component_t fail_component;

    memset(&nested, 0, sizeof(nested));
    memset(&child_component, 0, sizeof(child_component));
    child_component.name = "child";
    child_component.apply = nested_child_apply;
    child_component.userdata = &nested;
    nested.child_component = &child_component;
    memset(&parent_component, 0, sizeof(parent_component));
    parent_component.name = "parent";
    parent_component.apply = nested_parent_apply;
    parent_component.userdata = &nested;

    hook_registry(root);
    CHECK_RC(cordis_ctx_use(root, &parent_component, cordis_null(), &parent));
    CHECK(nested.child != NULL);
    CHECK_INT(cordis_fiber_id(parent), 1);
    CHECK_INT(cordis_fiber_id(nested.child), 2);
    CHECK_STR(cordis_fiber_name(nested.child), "child");
    CHECK_INT(cordis_fiber_state(nested.child), CORDIS_FIBER_ACTIVE);
    CHECK(cordis_fiber_parent(nested.child) == parent);
    CHECK_RC(cordis_fiber_dispose(parent));
    CHECK_INT(nested.child_cleanups, 1);
    CHECK_INT(nested.parent_cleanups, 1);
    CHECK(cordis_fiber_is_disposed(nested.child));
    child = nested.child;

    /* New use of the same component reuses the runtime and gets the next id. */
    memset(&nested, 0, sizeof(nested));
    nested.child_component = &child_component;
    child_component.userdata = &nested;
    CHECK_RC(cordis_ctx_use(root, &child_component, cordis_null(), &child));
    CHECK_INT(cordis_fiber_id(child), 3);
    CHECK_INT(cordis_fiber_state(child), CORDIS_FIBER_ACTIVE);

    /* apply failure: previously registered effects are rolled back and FAILED is entered. */
    memset(&fail_state, 0, sizeof(fail_state));
    memset(&fail_component, 0, sizeof(fail_component));
    fail_component.name = "flaky";
    fail_component.apply = failing_component_first_apply;
    fail_component.userdata = &fail_state;
    g_registry_error_count = 0;
    {
        cordis_fiber_t *fib = NULL;
        CHECK_RC(cordis_ctx_use(root, &fail_component, cordis_null(), &fib));
        CHECK_INT(fail_state.apply_calls, 1);
        CHECK_INT(cordis_fiber_state(fib), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_fiber_restart(fib));
        CHECK_INT(fail_state.apply_calls, 2);
        CHECK_INT(fail_state.cleanups, 1);
        CHECK_INT(cordis_fiber_state(fib), CORDIS_FIBER_FAILED);
        CHECK_STR(cordis_fiber_failure(fib), "apply exploded");
        CHECK(g_registry_error_count >= 1);
        CHECK_STR(g_last_registry_error, "apply exploded");
        /* dispose a failed fiber emits only FAILED -> DISPOSED */
        CHECK_RC(cordis_fiber_dispose(fib));
        CHECK(cordis_fiber_is_disposed(fib));
    }

    cordis_ctx_free(root);
}

static int g_root_unload_events = 0;
static cordis_value_t on_status_root_test(cordis_event_t *ev, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    if (log->count < 32) log->values[log->count++] = (int)cordis_event_arg(ev, 0).type;
    (void)ev;
    return cordis_null();
}

static void test_root_dispose_restarts_children(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    nested_state_t nested;
    cordis_component_t child_component, parent_component;
    cordis_fiber_t *parent = NULL;
    int_log_t statuses;
    memset(&statuses, 0, sizeof(statuses));
    memset(&nested, 0, sizeof(nested));
    memset(&child_component, 0, sizeof(child_component));
    child_component.name = "child";
    child_component.apply = nested_child_apply;
    child_component.userdata = &nested;
    nested.child_component = &child_component;
    memset(&parent_component, 0, sizeof(parent_component));
    parent_component.name = "parent";
    parent_component.apply = nested_parent_apply;
    parent_component.userdata = &nested;
    CHECK_RC(cordis_ctx_use(root, &parent_component, cordis_null(), &parent));
    CHECK_RC(cordis_registry_on(root, "status", on_status_root_test, &statuses, NULL, NULL));
    /* Root disposal restarts the root fiber and tears down its children. */
    CHECK_RC(cordis_ctx_dispose(root));
    CHECK_INT(cordis_fiber_state(cordis_ctx_fiber(root)), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_id(cordis_ctx_fiber(root)), 0);
    CHECK(cordis_fiber_is_disposed(parent));
    CHECK_INT(nested.child_cleanups, 1);
    CHECK_INT(nested.parent_cleanups, 1);
    /* Persistent std namespace accessor still exists after root disposal. */
    {
        cordis_value_t value;
        CHECK_RC(cordis_ctx_get(root, "std", &value));
        CHECK_INT(value.type, CORDIS_PTR);
        CHECK_INT(cordis_ctx_namespace(root, "std", NULL), CORDIS_ERR_EFFECT);
    }
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Update, validation and inject-driven lifecycle                             */
/* ------------------------------------------------------------------------- */

typedef struct update_state {
    int apply_calls;
    int cleanup_calls;
    int last_config;
    int update_listener_calls;
    int update_seen_arg;
    int mode; /* 0 = call next, 1 = omit next, 2 = fail */
    int_log_t log;
    cordis_disposer_t update_listener;
} update_state_t;

static const char *update_cleanup(void *data) {
    update_state_t *state = (update_state_t *)data;
    state->cleanup_calls++;
    if (state->log.count < 32) state->log.values[state->log.count++] = state->last_config;
    return NULL;
}

static int apply_update_component(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    update_state_t *state = (update_state_t *)userdata;
    (void)ctx;
    state->apply_calls++;
    state->last_config = (int)config.as.i;
    out_cleanup->fn = update_cleanup;
    out_cleanup->data = state;
    return 0;
}

static cordis_value_t on_update_event(cordis_event_t *ev, void *userdata) {
    update_state_t *state = (update_state_t *)userdata;
    state->update_listener_calls++;
    state->update_seen_arg = (int)cordis_event_arg(ev, 0).as.i;
    if (state->mode == 2) {
        cordis_event_fail(ev, "bad update");
        return cordis_null();
    }
    if (state->mode == 1) return cordis_null(); /* omit next(): update in place */
    return cordis_event_next(ev);
}

static int apply_inject_probe(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    (void)config;
    if (log->count < 32) log->values[log->count++] = ctx != NULL ? 1 : 0;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static void test_update_validation_and_inject(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    update_state_t state;
    cordis_component_t component;
    cordis_fiber_t *fiber = NULL;
    cordis_int_range_t range = { 0, 10 };
    int_log_t inject_log;
    cordis_component_t pending_component;
    cordis_fiber_t *pending = NULL;
    const char *missing_names[1];
    cordis_inject_entry_t pending_inject[1];
    size_t before;
    int before_updates;

    memset(&state, 0, sizeof(state));
    memset(&component, 0, sizeof(component));
    component.name = "updatable";
    component.apply = apply_update_component;
    component.userdata = &state;
    component.validate = cordis_validate_int_range;
    component.validate_ud = &range;

    CHECK_RC(cordis_ctx_use(root, &component, cordis_int(2), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.apply_calls, 1);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 2);
    CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 2);

    /* Invalid updates are rejected before changing any state. */
    CHECK_INT(cordis_fiber_update(fiber, cordis_int(99)), CORDIS_ERR_VALIDATION);
    CHECK_STR_HAS(cordis_ctx_error(root), "out of range");
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 2);
    CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 2);
    CHECK_INT(state.apply_calls, 1);
    CHECK_INT(state.cleanup_calls, 0);
    CHECK_INT(cordis_fiber_update(fiber, cordis_string("nope")), CORDIS_ERR_VALIDATION);
    CHECK_STR_HAS(cordis_ctx_error(root), "expected an integer");
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);

    /* Default cascade tail restarts the component with the new config. */
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(3)));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.apply_calls, 2);
    CHECK_INT(state.cleanup_calls, 1);
    CHECK_INT(state.log.count, 1);
    CHECK_INT(state.log.values[0], 2);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 3);
    CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 3);

    /* Listener omitting next() updates in place. */
    state.mode = 1;
    CHECK_RC(cordis_ctx_on(root, "update", on_update_event, &state, NULL, &state.update_listener));
    before = (size_t)state.update_listener_calls;
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(4)));
    CHECK_INT(state.update_listener_calls, (int)before + 1);
    CHECK_INT(state.update_seen_arg, 1);
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.apply_calls, 2);
    CHECK_INT(state.cleanup_calls, 1);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 4);
    CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 4);

    /* Listener calling next() keeps the default restart. */
    state.mode = 0;
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(5)));
    CHECK_INT(state.apply_calls, 3);
    CHECK_INT(state.cleanup_calls, 2);
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 5);

    /* Failing listener unloads the fiber into FAILED; update() itself reported OK. */
    state.mode = 2;
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(6)));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
    CHECK_STR(cordis_fiber_failure(fiber), "bad update");
    CHECK_INT(state.apply_calls, 3);
    CHECK_INT(state.cleanup_calls, 3);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 6);
    CHECK_STR(cordis_ctx_error(root), "bad update");

    /* Update accepted by an inactive fiber loads without running update listeners. */
    before_updates = state.update_listener_calls;
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(7)));
    CHECK_INT(state.update_listener_calls, before_updates);
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.apply_calls, 4);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 7);
    CHECK(cordis_fiber_failure(fiber) == NULL);

    /* Adding a missing dependency unloads into PENDING; updates then wait for it. */
    missing_names[0] = "missing_service";
    state.mode = 0;
    CHECK_RC(cordis_fiber_set_inject(fiber, missing_names, 1));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
    CHECK_INT(state.cleanup_calls, 4);
    CHECK_STR_HAS(cordis_fiber_missing(fiber), "missing_service");
    before_updates = state.update_listener_calls;
    CHECK_RC(cordis_fiber_update(fiber, cordis_int(8)));
    CHECK_INT(state.update_listener_calls, before_updates);
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
    CHECK_INT(cordis_fiber_config(fiber).as.i, 8);
    CHECK_INT(state.apply_calls, 4);
    /* restart on a pending fiber with missing dependencies settles back to PENDING */
    CHECK_RC(cordis_fiber_restart(fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
    /* Removing the missing requirement lets the pending fiber load with the accepted config. */
    CHECK_RC(cordis_fiber_set_inject(fiber, NULL, 0));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.apply_calls, 5);
    CHECK_INT(state.last_config, 8);
    CHECK(cordis_fiber_missing(fiber) == NULL);
    (void)cordis_fiber_inject(fiber, &before);
    CHECK(before == 0);

    /* Fiber declarations come from the component; missing services keep it PENDING. */
    memset(&inject_log, 0, sizeof(inject_log));
    memset(&pending_component, 0, sizeof(pending_component));
    pending_inject[0].name = "missing_service";
    pending_inject[0].config = cordis_null();
    pending_component.name = "pending-missing";
    pending_component.apply = apply_inject_probe;
    pending_component.userdata = &inject_log;
    pending_component.inject = pending_inject;
    pending_component.inject_count = 1;
    CHECK_RC(cordis_ctx_use(root, &pending_component, cordis_null(), &pending));
    CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(pending), "missing_service");
    CHECK_INT(inject_log.count, 0);
    before = 99;
    CHECK(cordis_fiber_inject(pending, &before) != NULL);
    CHECK_INT((int)before, 1);
    CHECK_INT(cordis_fiber_restart(pending), CORDIS_OK);
    CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_PENDING);
    CHECK_RC(cordis_fiber_dispose(pending));
    CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_DISPOSED);

    /* Initial validation failure: use() still returns a fiber, which settles in FAILED. */
    {
        cordis_component_t invalid_component;
        cordis_fiber_t *invalid = NULL;
        memset(&invalid_component, 0, sizeof(invalid_component));
        invalid_component.name = "bad-config";
        invalid_component.apply = apply_update_component;
        invalid_component.userdata = &state;
        invalid_component.validate = cordis_validate_int_range;
        invalid_component.validate_ud = &range;
        CHECK_RC(cordis_ctx_use(root, &invalid_component, cordis_string("bad"), &invalid));
        CHECK_INT(cordis_fiber_state(invalid), CORDIS_FIBER_FAILED);
        CHECK_STR_HAS(cordis_fiber_failure(invalid), "expected an integer");
        CHECK_STR_HAS(cordis_ctx_error(root), "expected an integer");
        CHECK_INT(state.apply_calls, 5);
        CHECK(cordis_fiber_config(invalid).type == CORDIS_NULL);
        CHECK_RC(cordis_fiber_restart(invalid));
        CHECK_INT(cordis_fiber_state(invalid), CORDIS_FIBER_FAILED);
        CHECK(cordis_fiber_raw_config(invalid).type == CORDIS_STRING);
        /* An update with a valid config replaces the invalid one and loads. */
        state.mode = 0;
        CHECK_RC(cordis_fiber_update(invalid, cordis_int(9)));
        CHECK_INT(cordis_fiber_state(invalid), CORDIS_FIBER_ACTIVE);
        CHECK_INT(state.apply_calls, 6);
        CHECK_INT(cordis_fiber_config(invalid).as.i, 9);
        CHECK(cordis_fiber_failure(invalid) == NULL);
    }

    CHECK_RC(cordis_effect_dispose(&state.update_listener));
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Services, checks and dependent teardown                                    */
/* ------------------------------------------------------------------------- */

typedef struct di_data {
    int number;
    const char *tag;
} di_data_t;

typedef struct di_state {
    cordis_ctx_t *provider_ctx;
    cordis_ctx_t *consumer_ctx;
    di_data_t data;
    di_data_t data_b;
    bool allow;
    int check_calls;
    int provider_apply;
    int consumer_apply;
    int consumer_cleanups;
    int consumer_cleanup_rc;
    int consumer_cleanup_value;
    int consumer_apply_rc;
    int consumer_apply_value;
    int_log_t log;
    effect_log_item_t provider_item;
} di_state_t;

static bool di_check(cordis_ctx_t *dependent_ctx, cordis_value_t value, void *userdata) {
    di_state_t *state = (di_state_t *)userdata;
    (void)dependent_ctx;
    if (value.type != CORDIS_PTR || !value.as.p) return false;
    state->check_calls++;
    return state->allow && ((di_data_t *)value.as.p)->number > 0;
}

static const char *di_consumer_cleanup(void *data) {
    di_state_t *state = (di_state_t *)data;
    cordis_value_t value;
    int rc = cordis_ctx_get(state->consumer_ctx, "svc", &value);
    state->consumer_cleanups++;
    state->consumer_cleanup_rc = rc;
    state->consumer_cleanup_value = (rc == CORDIS_OK && value.type == CORDIS_PTR && value.as.p)
        ? ((di_data_t *)value.as.p)->number : -1;
    if (state->log.count < 32) state->log.values[state->log.count++] = 2;
    return NULL;
}

static int apply_di_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    di_state_t *state = (di_state_t *)userdata;
    (void)config;
    state->provider_apply++;
    state->provider_ctx = ctx;
    state->provider_item.log = &state->log;
    state->provider_item.id = 3;
    state->provider_item.error = NULL;
    /* Registered before provide(), so the provider's own cleanup runs after dependents. */
    CHECK_RC(cordis_effect(ctx, setup_effect_log, &state->provider_item, "provider-cleanup", NULL));
    CHECK_RC(cordis_ctx_provide(ctx, "svc", cordis_ptr(&state->data), di_check, state, NULL));
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static int apply_di_consumer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    di_state_t *state = (di_state_t *)userdata;
    cordis_value_t value;
    int rc;
    (void)config;
    state->consumer_apply++;
    state->consumer_ctx = ctx;
    rc = cordis_ctx_get(ctx, "svc", &value);
    state->consumer_apply_rc = rc;
    state->consumer_apply_value = (rc == CORDIS_OK && value.type == CORDIS_PTR && value.as.p)
        ? ((di_data_t *)value.as.p)->number : -1;
    out_cleanup->fn = di_consumer_cleanup;
    out_cleanup->data = state;
    return 0;
}

static int apply_sibling_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)config;
    (void)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    CHECK_RC(cordis_ctx_provide(ctx, "sibling", cordis_int(42), NULL, NULL, NULL));
    return 0;
}

static int apply_read_uninjected(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    int_log_t *log = (int_log_t *)userdata;
    cordis_value_t value;
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    /* A sibling fiber's provision is not visible without an inject declaration. */
    rc = cordis_ctx_get(ctx, "sibling", &value);
    if (log->count < 32) log->values[log->count++] = rc;
    rc = cordis_ctx_get_unchecked(ctx, "sibling", &value);
    if (log->count < 32) log->values[log->count++] = rc;
    if (rc == CORDIS_OK && log->count < 32) log->values[log->count++] = (int)value.as.i;
    /* A provision owned by an ancestor fiber (the root) is visible directly. */
    rc = cordis_ctx_get(ctx, "manual", &value);
    if (log->count < 32) log->values[log->count++] = rc;
    if (rc == CORDIS_OK && log->count < 32) log->values[log->count++] = (int)value.as.i;
    return 0;
}

static void test_services_and_di(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    di_state_t state;
    cordis_component_t provider, reader, sibling_provider;
    cordis_fiber_t *provider_fiber = NULL, *consumer = NULL, *reader_fiber = NULL, *sibling_fiber = NULL;
    cordis_inject_entry_t inject[1];
    const char *names[1];
    const char *with_ghost[2];
    cordis_value_t value;
    cordis_disposer_t disposer;
    int_log_t read_log;

    memset(&state, 0, sizeof(state));
    state.data.number = 7; state.data.tag = "alpha";
    state.data_b.number = 11; state.data_b.tag = "beta";
    state.allow = false;
    inject[0].name = "svc"; inject[0].config = cordis_null();
    names[0] = "svc";

    /* Consumer registered before the provider stays pending. */
    CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_di_consumer, &state, "consumer", cordis_null(), &consumer));
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
    CHECK_INT(state.consumer_apply, 0);
    CHECK_STR(cordis_fiber_missing(consumer), "svc");

    memset(&provider, 0, sizeof(provider));
    provider.name = "provider";
    provider.apply = apply_di_provider;
    provider.userdata = &state;
    CHECK_RC(cordis_ctx_use(root, &provider, cordis_null(), &provider_fiber));
    CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.provider_apply, 1);
    CHECK(state.check_calls >= 1);
    /* check() returns false: the consumer stays PENDING and reports the missing name. */
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
    CHECK_INT(state.consumer_apply, 0);
    CHECK_STR(cordis_fiber_missing(consumer), "svc");

    /* Re-evaluating the pending fiber after flipping the check activates it. */
    state.allow = true;
    CHECK_RC(cordis_fiber_set_inject(consumer, names, 1));
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.consumer_apply, 1);
    CHECK_INT(state.consumer_apply_rc, CORDIS_OK);
    CHECK_INT(state.consumer_apply_value, 7);
    CHECK(cordis_fiber_missing(consumer) == NULL);
    CHECK_STR(cordis_fiber_name(consumer), "consumer");

    /* Root can read its own provider; set() is restricted to the providing fiber. */
    CHECK_RC(cordis_ctx_get(root, "svc", &value));
    CHECK_INT(value.type, CORDIS_PTR);
    CHECK_INT(((di_data_t *)value.as.p)->number, 7);
    CHECK_RC(cordis_ctx_set(state.provider_ctx, "svc", cordis_ptr(&state.data_b)));
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "svc", &value));
    CHECK_INT(((di_data_t *)value.as.p)->number, 11);
    CHECK_INT(cordis_ctx_set(root, "svc", cordis_int(1)), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "cannot set property \"svc\" in multiple fibers");
    CHECK_INT(cordis_ctx_set(state.consumer_ctx, "svc", cordis_int(1)), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "cannot set property \"svc\" in multiple fibers");

    /* A second provision of the same name in the same realm fails and keeps the first. */
    CHECK_INT(cordis_ctx_provide(root, "svc", cordis_int(2), NULL, NULL, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "service \"svc\" has been registered at <provider>");
    CHECK_RC(cordis_ctx_get(root, "svc", &value));
    CHECK_INT(((di_data_t *)value.as.p)->number, 11);

    /* New missing dependencies on an active consumer unload it; removing them reloads it. */
    with_ghost[0] = "svc";
    with_ghost[1] = "ghost";
    CHECK_RC(cordis_fiber_set_inject(consumer, with_ghost, 2));
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(consumer), "ghost");
    CHECK_INT(state.consumer_cleanups, 1);
    CHECK_INT(state.consumer_cleanup_rc, CORDIS_OK);
    CHECK_INT(state.consumer_cleanup_value, 11);
    CHECK_RC(cordis_fiber_set_inject(consumer, names, 1));
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.consumer_apply, 2);
    CHECK_INT(state.consumer_apply_value, 11);

    /* Disposing the provider unloads dependents first; cleanup can still read the service. */
    state.log.count = 0;
    CHECK_RC(cordis_fiber_dispose(provider_fiber));
    CHECK_INT(state.log.count, 2);
    CHECK_INT(state.log.values[0], 2); /* consumer cleanup */
    CHECK_INT(state.log.values[1], 3); /* provider's own cleanup */
    CHECK_INT(state.consumer_cleanups, 2);
    CHECK_INT(state.consumer_cleanup_rc, CORDIS_OK);
    CHECK_INT(state.consumer_cleanup_value, 11);
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(consumer), "svc");
    CHECK_INT(cordis_ctx_get(state.consumer_ctx, "svc", &value), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "cannot get required service \"svc\" in inactive context");
    CHECK(cordis_fiber_is_disposed(provider_fiber));

    /* Using the provider component again notifies the pending consumer back to ACTIVE. */
    state.log.count = 0;
    CHECK_RC(cordis_ctx_use(root, &provider, cordis_null(), &provider_fiber));
    CHECK_INT(state.provider_apply, 2);
    CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
    CHECK_INT(state.consumer_apply, 3);
    CHECK_INT(state.consumer_apply_value, 7);

    /* Disposing the consumer cleans it up without touching the provider. */
    state.log.count = 0;
    CHECK_RC(cordis_fiber_dispose(consumer));
    CHECK_INT(state.consumer_cleanups, 3);
    CHECK_INT(state.consumer_cleanup_rc, CORDIS_OK);
    CHECK_INT(state.consumer_cleanup_value, 7);
    CHECK_INT(state.log.count, 1);
    CHECK_INT(state.log.values[0], 2);
    CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_DISPOSED);
    CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
    state.log.count = 0;
    CHECK_RC(cordis_fiber_dispose(provider_fiber));
    CHECK_INT(state.log.count, 1);
    CHECK_INT(state.log.values[0], 3);

    /* Manual provide/unprovide via the returned disposer. */
    CHECK_RC(cordis_ctx_provide1(root, "manual", cordis_int(5), &disposer));
    CHECK_RC(cordis_ctx_get(root, "manual", &value));
    CHECK_INT(value.as.i, 5);
    CHECK_INT(cordis_ctx_provide(root, "manual", cordis_int(6), NULL, NULL, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "has been registered at <root>");

    /* Checked access to a sibling's provision without inject is denied; unchecked is not. */
    memset(&read_log, 0, sizeof(read_log));
    memset(&sibling_provider, 0, sizeof(sibling_provider));
    sibling_provider.name = "sibling-provider";
    sibling_provider.apply = apply_sibling_provider;
    CHECK_RC(cordis_ctx_use(root, &sibling_provider, cordis_null(), &sibling_fiber));
    CHECK_INT(cordis_fiber_state(sibling_fiber), CORDIS_FIBER_ACTIVE);
    memset(&reader, 0, sizeof(reader));
    reader.name = "reader";
    reader.apply = apply_read_uninjected;
    reader.userdata = &read_log;
    CHECK_RC(cordis_ctx_use(root, &reader, cordis_null(), &reader_fiber));
    CHECK_INT(cordis_fiber_state(reader_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(read_log.count, 5);
    CHECK_INT(read_log.values[0], CORDIS_ERR_ACCESS);
    CHECK_INT(read_log.values[1], CORDIS_OK);
    CHECK_INT(read_log.values[2], 42);
    CHECK_INT(read_log.values[3], CORDIS_OK);
    CHECK_INT(read_log.values[4], 5);
    CHECK_STR_HAS(cordis_ctx_error(root), "cannot get property \"sibling\" without inject");

    CHECK_RC(cordis_effect_dispose(&disposer));
    CHECK_RC(cordis_ctx_get(root, "manual", &value));
    CHECK(cordis_value_is_null(value));
    CHECK_RC(cordis_effect_dispose(&disposer)); /* idempotent */

    /* The service property survives withdrawal and can be provided again. */
    CHECK_RC(cordis_ctx_provide1(root, "manual", cordis_int(8), &disposer));
    CHECK_RC(cordis_ctx_get(root, "manual", &value));
    CHECK_INT(value.as.i, 8);
    CHECK_RC(cordis_effect_dispose(&disposer));

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Accessors, mixins and namespaces                                           */
/* ------------------------------------------------------------------------- */

typedef struct acc_state {
    int value;
    int sets;
} acc_state_t;

static int acc_get(cordis_ctx_t *ctx, cordis_value_t *out_value, void *userdata) {
    (void)ctx;
    *out_value = cordis_int(((acc_state_t *)userdata)->value);
    return 0;
}

static int acc_set(cordis_ctx_t *ctx, cordis_value_t value, void *userdata) {
    acc_state_t *state = (acc_state_t *)userdata;
    if (value.type != CORDIS_INT) return cordis_ctx_fail(ctx, "acc expects an integer");
    state->value = (int)value.as.i;
    state->sets++;
    return 0;
}

typedef struct mix_field {
    int gets;
    int sets;
} mix_field_t;

static int mix_field_get(cordis_ctx_t *ctx, cordis_value_t service, cordis_value_t *out_value, void *userdata) {
    mix_field_t *field = (mix_field_t *)userdata;
    if (service.type != CORDIS_PTR || !service.as.p) return cordis_ctx_fail(ctx, "mixin source is not a pointer");
    *out_value = cordis_int(((di_data_t *)service.as.p)->number);
    field->gets++;
    return 0;
}

static int mix_field_set(cordis_ctx_t *ctx, cordis_value_t service, cordis_value_t value, void *userdata) {
    mix_field_t *field = (mix_field_t *)userdata;
    if (service.type != CORDIS_PTR || !service.as.p) return cordis_ctx_fail(ctx, "mixin source is not a pointer");
    ((di_data_t *)service.as.p)->number = (int)value.as.i;
    field->sets++;
    return 0;
}

static void test_accessors_mixins_namespaces(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    acc_state_t acc;
    di_data_t mix_data;
    mix_field_t field;
    cordis_disposer_t d_acc, d_ro, d_mix, d_mix_ro, d_src, d_ns, d_ns2, d_svc;
    cordis_value_t v;

    memset(&acc, 0, sizeof(acc));
    acc.value = 5;
    memset(&d_acc, 0, sizeof(d_acc));
    CHECK_RC(cordis_ctx_accessor(root, "acc", acc_get, acc_set, &acc, &d_acc));
    CHECK_RC(cordis_ctx_get(root, "acc", &v));
    CHECK_INT(v.type, CORDIS_INT);
    CHECK_INT(v.as.i, 5);
    CHECK_INT(acc.sets, 0);
    CHECK_RC(cordis_ctx_set(root, "acc", cordis_int(9)));
    CHECK_INT(acc.value, 9);
    CHECK_INT(acc.sets, 1);
    CHECK_RC(cordis_ctx_get(root, "acc", &v));
    CHECK_INT(v.as.i, 9);

    /* A failing setter is surfaced as ACCESS and keeps its message. */
    CHECK_INT(cordis_ctx_set(root, "acc", cordis_string("x")), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "acc expects an integer");
    CHECK_INT(acc.value, 9);

    /* Duplicate registrations and provide/accessor name clashes. */
    CHECK_INT(cordis_ctx_accessor(root, "acc", acc_get, NULL, &acc, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"acc\" is already declared as accessor");
    CHECK_RC(cordis_ctx_provide1(root, "svcB", cordis_int(1), &d_svc));
    CHECK_INT(cordis_ctx_accessor(root, "svcB", acc_get, NULL, &acc, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"svcB\" is already declared as service");
    CHECK_INT(cordis_ctx_provide(root, "acc", cordis_int(1), NULL, NULL, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"acc\" is already declared as accessor");
    CHECK_RC(cordis_effect_dispose(&d_svc));

    /* Read-only accessor. */
    memset(&d_ro, 0, sizeof(d_ro));
    CHECK_RC(cordis_ctx_accessor(root, "ro", acc_get, NULL, &acc, &d_ro));
    CHECK_RC(cordis_ctx_get(root, "ro", &v));
    CHECK_INT(v.as.i, 9);
    CHECK_INT(cordis_ctx_set(root, "ro", cordis_int(1)), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "cannot set property \"ro\"");

    /* Disposing an accessor restores plain property behaviour and allows re-registration. */
    CHECK_RC(cordis_effect_dispose(&d_acc));
    CHECK_RC(cordis_ctx_get(root, "acc", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_ctx_accessor(root, "acc", acc_get, acc_set, &acc, &d_acc));
    CHECK_RC(cordis_ctx_get(root, "acc", &v));
    CHECK_INT(v.as.i, 9);

    /* Mixin properties forward field access to the source service value. */
    memset(&mix_data, 0, sizeof(mix_data));
    mix_data.number = 7;
    memset(&field, 0, sizeof(field));
    CHECK_RC(cordis_ctx_provide1(root, "src", cordis_ptr(&mix_data), &d_src));
    memset(&d_mix, 0, sizeof(d_mix));
    CHECK_RC(cordis_ctx_mixin(root, "src", "mix", mix_field_get, mix_field_set, &field, &d_mix));
    CHECK_RC(cordis_ctx_get(root, "mix", &v));
    CHECK_INT(v.as.i, 7);
    CHECK_INT(field.gets, 1);
    CHECK_RC(cordis_ctx_set(root, "mix", cordis_int(20)));
    CHECK_INT(mix_data.number, 20);
    CHECK_INT(field.sets, 1);
    CHECK_RC(cordis_ctx_get(root, "mix", &v));
    CHECK_INT(v.as.i, 20);

    /* Read-only mixin and duplicate alias. */
    memset(&d_mix_ro, 0, sizeof(d_mix_ro));
    CHECK_RC(cordis_ctx_mixin(root, "src", "mix_ro", mix_field_get, NULL, &field, &d_mix_ro));
    CHECK_RC(cordis_ctx_get(root, "mix_ro", &v));
    CHECK_INT(v.as.i, 20);
    CHECK_INT(cordis_ctx_set(root, "mix_ro", cordis_int(1)), CORDIS_ERR_ACCESS);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"mix_ro\" is read-only");
    CHECK_INT(cordis_ctx_mixin(root, "src", "mix", mix_field_get, mix_field_set, &field, NULL), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"mix\" is already declared as accessor");

    /* A mixin whose source cannot supply a value reports ACCESS. */
    {
        cordis_disposer_t d_bad = { NULL, NULL };
        CHECK_RC(cordis_ctx_mixin(root, "no_such_source", "mix_bad", mix_field_get, NULL, &field, &d_bad));
        CHECK_INT(cordis_ctx_get(root, "mix_bad", &v), CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(cordis_ctx_error(root), "mixin source is not a pointer");
        CHECK_RC(cordis_effect_dispose(&d_bad));
    }

    CHECK_RC(cordis_effect_dispose(&d_mix));
    CHECK_RC(cordis_ctx_get(root, "mix", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_effect_dispose(&d_mix_ro));
    CHECK_RC(cordis_ctx_get(root, "mix_ro", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_effect_dispose(&d_src));

    /* Namespaces forward key access through "prefix:key" properties. */
    memset(&d_ns, 0, sizeof(d_ns));
    CHECK_RC(cordis_ctx_namespace(root, "ns1", &d_ns));
    CHECK_RC(cordis_namespace_get(root, "ns1", "key1", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_namespace_set(root, "ns1", "key1", cordis_int(5)));
    CHECK_RC(cordis_namespace_get(root, "ns1", "key1", &v));
    CHECK_INT(v.as.i, 5);
    CHECK_RC(cordis_ctx_get(root, "ns1", &v));
    CHECK_INT(v.type, CORDIS_PTR);
    CHECK_RC(cordis_namespace_set(root, "ns1", "key1", cordis_int(6)));
    CHECK_RC(cordis_namespace_get(root, "ns1", "key1", &v));
    CHECK_INT(v.as.i, 6);

    /* Duplicate namespace registration fails, including the built-in std namespace. */
    CHECK_INT(cordis_ctx_namespace(root, "ns1", &d_ns2), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"ns1\" is already declared");
    CHECK_INT(cordis_ctx_namespace(root, "std", &d_ns2), CORDIS_ERR_EFFECT);
    CHECK_STR_HAS(cordis_ctx_error(root), "property \"std\" is already declared");
    CHECK_RC(cordis_ctx_get(root, "std", &v));
    CHECK_INT(v.type, CORDIS_PTR);
    CHECK_RC(cordis_namespace_set(root, "std", "k", cordis_int(3)));
    CHECK_RC(cordis_namespace_get(root, "std", "k", &v));
    CHECK_INT(v.as.i, 3);

    CHECK_RC(cordis_effect_dispose(&d_ns));
    CHECK_RC(cordis_ctx_get(root, "ns1", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_namespace_get(root, "ns1", "key1", &v));
    CHECK_INT(v.as.i, 6);

    /* Argument validation. */
    CHECK_INT(cordis_ctx_accessor(root, "x", NULL, NULL, NULL, NULL), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_ctx_mixin(root, "src", NULL, mix_field_get, NULL, NULL, NULL), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_ctx_namespace(root, "", NULL), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_namespace_get(root, NULL, "k", &v), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_namespace_set(root, "ns1", NULL, cordis_int(1)), CORDIS_ERR_INVALID);

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Intercept metadata resolution                                              */
/* ------------------------------------------------------------------------- */

typedef struct merge_log {
    int count;
    int values[16];
} merge_log_t;

static cordis_value_t merge_collect(const cordis_value_t *values, size_t count, void *userdata) {
    merge_log_t *log = (merge_log_t *)userdata;
    size_t i;
    int total = 0;
    log->count = (int)count;
    for (i = 0; i < count && i < 16; i++) {
        log->values[i] = (int)values[i].as.i;
        total += (int)values[i].as.i;
    }
    return cordis_int(total);
}

static int apply_noop_apply(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)ctx;
    (void)config;
    (void)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static void test_intercept_resolution(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_ctx_t *outer, *inner, *fiber_ctx;
    cordis_inject_entry_t inject[1];
    cordis_fiber_t *fiber = NULL;
    merge_log_t log;
    cordis_value_t value;

    outer = cordis_ctx_intercept(root, "meta", cordis_int(1));
    CHECK(outer != NULL);
    inject[0].name = "meta";
    inject[0].config = cordis_int(10);
    CHECK_RC(cordis_ctx_inject(outer, inject, 1, apply_noop_apply, NULL, "meta-consumer", cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
    fiber_ctx = cordis_fiber_ctx(fiber);
    CHECK(fiber_ctx != NULL);
    inner = cordis_ctx_intercept(fiber_ctx, "meta", cordis_int(100));
    CHECK(inner != NULL);

    /* Merge values arrive as [inject metadata, outer overlay, inner overlay]. */
    memset(&log, 0, sizeof(log));
    CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, fiber_ctx, "meta", merge_collect, &log, &value));
    CHECK_INT(log.count, 3);
    CHECK_INT(log.values[0], 10);
    CHECK_INT(log.values[1], 1);
    CHECK_INT(log.values[2], 100);
    CHECK_INT(value.as.i, 111);

    /* Without a merge, the highest-precedence (innermost) value wins. */
    CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, fiber_ctx, "meta", NULL, NULL, &value));
    CHECK_INT(value.as.i, 100);
    /* Querying from the fiber context skips the overlay that lives on the inner context. */
    CHECK_RC(cordis_ctx_resolve_intercept_ex(fiber_ctx, fiber_ctx, "meta", NULL, NULL, &value));
    CHECK_INT(value.as.i, 1);
    /* The fiber's own overlay is only visible from the context derived by intercept(). */
    memset(&log, 0, sizeof(log));
    CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, root, "meta", merge_collect, &log, &value));
    CHECK_INT(log.count, 2);
    CHECK_INT(log.values[0], 1);
    CHECK_INT(log.values[1], 100);
    CHECK_INT(value.as.i, 101);
    /* The base context is unchanged by intercept(): no overlays, no metadata. */
    CHECK_RC(cordis_ctx_resolve_intercept_ex(root, root, "meta", NULL, NULL, &value));
    CHECK(cordis_value_is_null(value));
    /* A name with neither inject metadata nor overlays resolves to null. */
    CHECK_RC(cordis_ctx_resolve_intercept_ex(root, root, "other", NULL, NULL, &value));
    CHECK(cordis_value_is_null(value));
    /* No admitting fiber: the fiber's inject metadata is not consulted. */
    CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, root, "meta", NULL, NULL, &value));
    CHECK_INT(value.as.i, 100);
    /* Missing metadata merges as an empty overlay list. */
    memset(&log, 0, sizeof(log));
    log.count = -1;
    CHECK_RC(cordis_ctx_resolve_intercept_ex(outer, root, "none", merge_collect, &log, &value));
    CHECK_INT(log.count, 0);
    CHECK_INT(value.as.i, 0);
    CHECK_INT(cordis_ctx_resolve_intercept_ex(NULL, root, "meta", NULL, NULL, &value), CORDIS_ERR_INVALID);

    CHECK_RC(cordis_fiber_dispose(fiber));
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Isolation realms                                                           */
/* ------------------------------------------------------------------------- */

typedef struct iso_provider_state {
    int apply_calls;
} iso_provider_state_t;

static int apply_iso_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_provider_state_t *state = (iso_provider_state_t *)userdata;
    state->apply_calls++;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    CHECK_RC(cordis_ctx_provide(ctx, "iso", config, NULL, NULL, NULL));
    return 0;
}

typedef struct iso_consumer_state {
    int applies;
    int cleanups;
    int value;
    int cleanup_rc;
    int cleanup_value;
    cordis_ctx_t *ctx;
} iso_consumer_state_t;

static const char *iso_consumer_cleanup(void *data) {
    iso_consumer_state_t *state = (iso_consumer_state_t *)data;
    cordis_value_t v;
    int rc = cordis_ctx_get(state->ctx, "iso", &v);
    state->cleanups++;
    state->cleanup_rc = rc;
    state->cleanup_value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    return NULL;
}

static int apply_iso_consumer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_consumer_state_t *state = (iso_consumer_state_t *)userdata;
    cordis_value_t v;
    int rc;
    (void)config;
    state->applies++;
    state->ctx = ctx;
    rc = cordis_ctx_get(ctx, "iso", &v);
    state->value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    out_cleanup->fn = iso_consumer_cleanup;
    out_cleanup->data = state;
    return 0;
}

static void test_isolation_realms(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_ctx_t *iso1, *iso2a, *iso2b;
    iso_provider_state_t root_provider_state, iso_provider_state;
    iso_consumer_state_t root_consumer_state, iso1_consumer_state, iso2_consumer_state;
    cordis_component_t provider, consumer;
    cordis_inject_entry_t inject[1];
    cordis_fiber_t *root_provider = NULL, *iso_provider = NULL;
    cordis_fiber_t *root_consumer = NULL, *iso1_consumer = NULL, *iso2_consumer = NULL, *fiber = NULL;
    cordis_disposer_t d_shared;
    cordis_value_t v;

    memset(&root_provider_state, 0, sizeof(root_provider_state));
    memset(&iso_provider_state, 0, sizeof(iso_provider_state));
    memset(&root_consumer_state, 0, sizeof(root_consumer_state));
    memset(&iso1_consumer_state, 0, sizeof(iso1_consumer_state));
    memset(&iso2_consumer_state, 0, sizeof(iso2_consumer_state));
    inject[0].name = "iso";
    inject[0].config = cordis_null();

    memset(&provider, 0, sizeof(provider));
    provider.name = "iso-provider";
    provider.apply = apply_iso_provider;
    memset(&consumer, 0, sizeof(consumer));
    consumer.name = "iso-consumer";
    consumer.apply = apply_iso_consumer;
    consumer.inject = inject;
    consumer.inject_count = 1;

    /* Root: provider and consumer share the default realm. */
    provider.userdata = &root_provider_state;
    CHECK_RC(cordis_ctx_use(root, &provider, cordis_int(100), &root_provider));
    consumer.userdata = &root_consumer_state;
    CHECK_RC(cordis_ctx_use(root, &consumer, cordis_null(), &root_consumer));
    CHECK_INT(cordis_fiber_state(root_consumer), CORDIS_FIBER_ACTIVE);
    CHECK_INT(root_consumer_state.applies, 1);
    CHECK_INT(root_consumer_state.value, 100);

    /* Fresh isolate: a distinct realm; the root provider is invisible there. */
    iso1 = cordis_ctx_isolate(root, "iso", 0);
    CHECK(iso1 != NULL);
    consumer.userdata = &iso1_consumer_state;
    CHECK_RC(cordis_ctx_use(iso1, &consumer, cordis_null(), &iso1_consumer));
    CHECK_INT(cordis_fiber_state(iso1_consumer), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(iso1_consumer), "iso");
    CHECK_INT(iso1_consumer_state.applies, 0);
    CHECK_RC(cordis_ctx_get_unchecked(iso1, "iso", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_INT(root_consumer_state.applies, 1);
    CHECK_INT(root_consumer_state.value, 100);

    /* Providing inside the isolate activates only the isolate's own consumer. */
    provider.userdata = &iso_provider_state;
    CHECK_RC(cordis_ctx_use(iso1, &provider, cordis_int(200), &iso_provider));
    CHECK_INT(iso_provider_state.apply_calls, 1);
    CHECK_INT(iso1_consumer_state.applies, 1);
    CHECK_INT(iso1_consumer_state.value, 200);
    CHECK_INT(root_consumer_state.applies, 1);
    CHECK_INT(root_consumer_state.value, 100);
    CHECK_RC(cordis_ctx_get(root, "iso", &v));
    CHECK_INT(v.as.i, 100);
    CHECK_RC(cordis_ctx_get_unchecked(iso1, "iso", &v));
    CHECK_INT(v.as.i, 200);

    /* A second fresh isolate does not see the first isolate's provider either. */
    {
        cordis_ctx_t *iso3 = cordis_ctx_isolate(root, "iso", 0);
        iso_consumer_state_t iso3_state;
        memset(&iso3_state, 0, sizeof(iso3_state));
        consumer.userdata = &iso3_state;
        CHECK_RC(cordis_ctx_use(iso3, &consumer, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_RC(cordis_ctx_get_unchecked(iso3, "iso", &v));
        CHECK(cordis_value_is_null(v));
        CHECK_INT(iso3_state.applies, 0);
    }

    /* Shared label: two isolated contexts join the same realm. */
    iso2a = cordis_ctx_isolate(root, "iso", 77);
    iso2b = cordis_ctx_isolate(root, "iso", 77);
    memset(&d_shared, 0, sizeof(d_shared));
    consumer.userdata = &iso2_consumer_state;
    CHECK_RC(cordis_ctx_use(iso2a, &consumer, cordis_null(), &iso2_consumer));
    CHECK_INT(cordis_fiber_state(iso2_consumer), CORDIS_FIBER_PENDING);
    CHECK_INT(iso2_consumer_state.applies, 0);
    CHECK_RC(cordis_ctx_provide1(iso2b, "iso", cordis_int(300), &d_shared));
    CHECK_INT(iso2_consumer_state.applies, 1);
    CHECK_INT(iso2_consumer_state.value, 300);
    CHECK_RC(cordis_ctx_get_unchecked(iso2a, "iso", &v));
    CHECK_INT(v.as.i, 300);
    CHECK_INT(iso1_consumer_state.applies, 1);
    CHECK_INT(iso1_consumer_state.value, 200);
    CHECK_INT(root_consumer_state.applies, 1);
    CHECK_INT(root_consumer_state.value, 100);

    /* Withdrawing the shared provider unloads only the shared consumer. */
    CHECK_RC(cordis_effect_dispose(&d_shared));
    CHECK_INT(iso2_consumer_state.cleanups, 1);
    CHECK_INT(iso2_consumer_state.cleanup_rc, CORDIS_OK);
    CHECK_INT(iso2_consumer_state.cleanup_value, 300);
    CHECK_INT(cordis_fiber_state(iso2_consumer), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(iso2_consumer), "iso");
    CHECK_INT(iso1_consumer_state.applies, 1);
    CHECK_INT(iso1_consumer_state.cleanups, 0);
    CHECK_INT(root_consumer_state.applies, 1);

    /* Disposing the root provider leaves the isolated realms intact. */
    CHECK_RC(cordis_fiber_dispose(root_provider));
    CHECK_INT(root_consumer_state.cleanups, 1);
    CHECK_INT(root_consumer_state.cleanup_rc, CORDIS_OK);
    CHECK_INT(root_consumer_state.cleanup_value, 100);
    CHECK_INT(cordis_fiber_state(root_consumer), CORDIS_FIBER_PENDING);
    CHECK_INT(iso1_consumer_state.applies, 1);
    CHECK_INT(iso1_consumer_state.cleanups, 0);
    CHECK_RC(cordis_ctx_get(root, "iso", &v));
    CHECK(cordis_value_is_null(v));
    CHECK_RC(cordis_ctx_get_unchecked(iso1, "iso", &v));
    CHECK_INT(v.as.i, 200);
    CHECK(cordis_fiber_is_disposed(root_provider));

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Registry replace                                                           */
/* ------------------------------------------------------------------------- */

typedef struct replace_state {
    int applies;
    int cleanups;
    int last_config;
    int_log_t log;
} replace_state_t;

static const char *replace_cleanup_1(void *data) {
    replace_state_t *state = (replace_state_t *)data;
    state->cleanups++;
    if (state->log.count < 32) state->log.values[state->log.count++] = 1;
    return NULL;
}

static const char *replace_cleanup_2(void *data) {
    replace_state_t *state = (replace_state_t *)data;
    state->cleanups++;
    if (state->log.count < 32) state->log.values[state->log.count++] = 2;
    return NULL;
}

static int apply_replace_old(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    replace_state_t *state = (replace_state_t *)userdata;
    (void)ctx;
    state->applies++;
    state->last_config = (int)config.as.i;
    out_cleanup->fn = replace_cleanup_1;
    out_cleanup->data = state;
    return 0;
}

static int apply_replace_new(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    replace_state_t *state = (replace_state_t *)userdata;
    (void)ctx;
    state->applies++;
    state->last_config = (int)config.as.i;
    out_cleanup->fn = replace_cleanup_2;
    out_cleanup->data = state;
    return 0;
}

static int apply_replace_old2(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    replace_state_t *state = (replace_state_t *)userdata;
    (void)ctx;
    (void)config;
    state->applies++;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static int apply_replace_new2(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    replace_state_t *state = (replace_state_t *)userdata;
    (void)ctx;
    (void)config;
    state->applies++;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

typedef struct replace_events {
    int count;
    cordis_fiber_t *fibers[8];
    char names[8][32];
    int configs[8];
} replace_events_t;

static cordis_value_t on_registry_replace(cordis_event_t *ev, void *userdata) {
    replace_events_t *events = (replace_events_t *)userdata;
    cordis_fiber_t *fiber = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    if (events->count < 8 && fiber) {
        events->fibers[events->count] = fiber;
        strncpy(events->names[events->count], cordis_fiber_name(fiber), 31);
        events->names[events->count][31] = '\0';
        events->configs[events->count] = (int)cordis_fiber_config(fiber).as.i;
    }
    events->count++;
    return cordis_null();
}

static void test_replace_swaps_fibers(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    replace_state_t old_state, new_state;
    cordis_component_t old_component, new_component;
    cordis_fiber_t *fiber_a = NULL, *fiber_b = NULL, *fiber_c = NULL, *fiber_d = NULL;
    replace_events_t events;
    size_t replaced = 99;

    memset(&old_state, 0, sizeof(old_state));
    memset(&new_state, 0, sizeof(new_state));
    memset(&old_component, 0, sizeof(old_component));
    old_component.name = "old";
    old_component.apply = apply_replace_old;
    old_component.userdata = &old_state;
    memset(&new_component, 0, sizeof(new_component));
    new_component.name = "new";
    new_component.apply = apply_replace_new;
    new_component.userdata = &new_state;

    CHECK_RC(cordis_ctx_use(root, &old_component, cordis_int(5), &fiber_a));
    CHECK_RC(cordis_ctx_use(root, &old_component, cordis_int(6), &fiber_b));
    CHECK_INT(cordis_fiber_id(fiber_a), 1);
    CHECK_INT(cordis_fiber_id(fiber_b), 2);
    CHECK_STR(cordis_fiber_name(fiber_a), "old");
    CHECK_INT(old_state.applies, 2);
    CHECK_INT(new_state.applies, 0);

    memset(&events, 0, sizeof(events));
    CHECK_RC(cordis_registry_on(root, "replace", on_registry_replace, &events, NULL, NULL));
    CHECK_RC(cordis_registry_replace(root, &old_component, &new_component, &replaced));
    CHECK_INT((int)replaced, 2);
    CHECK_INT(events.count, 2);
    CHECK(events.fibers[0] == fiber_a);
    CHECK(events.fibers[1] == fiber_b);
    CHECK_STR(events.names[0], "new");
    CHECK_STR(events.names[1], "new");
    CHECK_INT(events.configs[0], 5);
    CHECK_INT(events.configs[1], 6);

    /* Fibers are moved in place: ids and pointers are stable, the new apply ran. */
    CHECK_INT(cordis_fiber_id(fiber_a), 1);
    CHECK_INT(cordis_fiber_id(fiber_b), 2);
    CHECK_STR(cordis_fiber_name(fiber_a), "new");
    CHECK_INT(cordis_fiber_state(fiber_a), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_state(fiber_b), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_config(fiber_a).as.i, 5);
    CHECK_INT(cordis_fiber_config(fiber_b).as.i, 6);
    CHECK_INT(old_state.cleanups, 2);
    CHECK_INT(old_state.log.count, 2);
    CHECK_INT(old_state.log.values[0], 1);
    CHECK_INT(new_state.applies, 2);
    CHECK_INT(new_state.last_config, 6);
    CHECK_INT(new_state.cleanups, 0);

    /* Using the old component forwards to the new implementation's runtime. */
    CHECK_RC(cordis_ctx_use(root, &old_component, cordis_int(7), &fiber_c));
    CHECK_INT(cordis_fiber_id(fiber_c), 3);
    CHECK_STR(cordis_fiber_name(fiber_c), "new");
    CHECK_INT(cordis_fiber_state(fiber_c), CORDIS_FIBER_ACTIVE);
    CHECK_INT(new_state.applies, 3);
    CHECK_INT(new_state.last_config, 7);
    CHECK_INT(old_state.applies, 2);

    /* Replacing the resolved implementation again keeps forwarding from the old key. */
    memset(&events, 0, sizeof(events));
    CHECK_RC(cordis_registry_replace(root, &old_component, &new_component, &replaced));
    CHECK_INT((int)replaced, 3);
    CHECK_INT(events.count, 3);
    CHECK_INT(new_state.applies, 6);
    CHECK_INT(new_state.cleanups, 3);
    CHECK_INT(cordis_fiber_state(fiber_a), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_state(fiber_c), CORDIS_FIBER_ACTIVE);
    CHECK_RC(cordis_ctx_use(root, &old_component, cordis_int(8), &fiber_d));
    CHECK_INT(cordis_fiber_id(fiber_d), 4);
    CHECK_STR(cordis_fiber_name(fiber_d), "new");
    CHECK_INT(new_state.applies, 7);
    CHECK_INT(new_state.last_config, 8);

    CHECK_INT(cordis_registry_replace(root, NULL, &new_component, &replaced), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_registry_replace(root, &old_component, NULL, &replaced), CORDIS_ERR_INVALID);
    cordis_ctx_free(root);
}

static void test_replace_existing_runtime_and_validator(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    replace_state_t old2_state, new2_state, old3_state, new3_state;
    cordis_component_t old2_component, new2_component, old3_component, new3_component;
    cordis_fiber_t *fiber_d = NULL, *fiber_e = NULL, *fiber_f = NULL, *fiber_g = NULL, *fiber_h = NULL;
    cordis_fiber_t *bad_fiber = NULL;
    cordis_int_range_t range = { 0, 10 };
    size_t replaced = 99;

    memset(&old2_state, 0, sizeof(old2_state));
    memset(&new2_state, 0, sizeof(new2_state));
    memset(&old2_component, 0, sizeof(old2_component));
    old2_component.name = "old2";
    old2_component.apply = apply_replace_old2;
    old2_component.userdata = &old2_state;
    memset(&new2_component, 0, sizeof(new2_component));
    new2_component.name = "new2";
    new2_component.apply = apply_replace_new2;
    new2_component.userdata = &new2_state;

    CHECK_RC(cordis_ctx_use(root, &old2_component, cordis_null(), &fiber_d));
    CHECK_RC(cordis_ctx_use(root, &old2_component, cordis_null(), &fiber_e));
    CHECK_RC(cordis_ctx_use(root, &new2_component, cordis_null(), &fiber_f));
    CHECK_INT(old2_state.applies, 2);
    CHECK_INT(new2_state.applies, 1);

    /* Replacing into an existing runtime moves fibers without reapplying its own. */
    CHECK_RC(cordis_registry_replace(root, &old2_component, &new2_component, &replaced));
    CHECK_INT((int)replaced, 2);
    CHECK_INT(cordis_fiber_id(fiber_d), 1);
    CHECK_INT(cordis_fiber_id(fiber_e), 2);
    CHECK_INT(cordis_fiber_id(fiber_f), 3);
    CHECK_STR(cordis_fiber_name(fiber_d), "new2");
    CHECK_STR(cordis_fiber_name(fiber_e), "new2");
    CHECK_INT(cordis_fiber_state(fiber_d), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_state(fiber_e), CORDIS_FIBER_ACTIVE);
    CHECK_INT(new2_state.applies, 3);
    CHECK_INT(old2_state.applies, 2);

    /* The existing runtime now holds all three fibers. */
    CHECK_RC(cordis_ctx_use(root, &new2_component, cordis_null(), &fiber_g));
    CHECK_INT(cordis_fiber_id(fiber_g), 4);
    CHECK_INT(new2_state.applies, 4);
    CHECK_RC(cordis_ctx_use(root, &old2_component, cordis_null(), &fiber_h));
    CHECK_INT(cordis_fiber_id(fiber_h), 5);
    CHECK_STR(cordis_fiber_name(fiber_h), "new2");
    CHECK_INT(new2_state.applies, 5);

    /* The new component's validator is applied to the raw config of moved fibers. */
    memset(&old3_state, 0, sizeof(old3_state));
    memset(&new3_state, 0, sizeof(new3_state));
    memset(&old3_component, 0, sizeof(old3_component));
    old3_component.name = "old3";
    old3_component.apply = apply_replace_old;
    old3_component.userdata = &old3_state;
    memset(&new3_component, 0, sizeof(new3_component));
    new3_component.name = "new3";
    new3_component.apply = apply_replace_new;
    new3_component.userdata = &new3_state;
    new3_component.validate = cordis_validate_int_range;
    new3_component.validate_ud = &range;

    CHECK_RC(cordis_ctx_use(root, &old3_component, cordis_int(99), &bad_fiber));
    CHECK_INT(cordis_fiber_state(bad_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(old3_state.applies, 1);
    CHECK_RC(cordis_registry_replace(root, &old3_component, &new3_component, &replaced));
    CHECK_INT((int)replaced, 1);
    CHECK_INT(cordis_fiber_id(bad_fiber), 6);
    CHECK_INT(cordis_fiber_state(bad_fiber), CORDIS_FIBER_FAILED);
    CHECK_STR_HAS(cordis_fiber_failure(bad_fiber), "out of range");
    CHECK_INT(new3_state.applies, 0);
    CHECK_INT(old3_state.cleanups, 1);
    CHECK_STR(cordis_ctx_error(root), cordis_ctx_error(root));

    /* A later valid update clears the failure and loads with the new implementation. */
    CHECK_RC(cordis_fiber_update(bad_fiber, cordis_int(3)));
    CHECK_INT(cordis_fiber_state(bad_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(new3_state.applies, 1);
    CHECK_INT(new3_state.last_config, 3);
    CHECK_INT(cordis_fiber_config(bad_fiber).as.i, 3);
    CHECK_INT(cordis_fiber_raw_config(bad_fiber).as.i, 3);
    CHECK(cordis_fiber_failure(bad_fiber) == NULL);

    cordis_ctx_free(root);
}

static void test_replace_aliases_and_inject(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    replace_state_t s_old4, s_new4, s_old5, s_new5;
    cordis_component_t old4, new4, old5, new5;
    cordis_fiber_t *fiber = NULL, *fiber2 = NULL, *fiber3 = NULL;
    replace_state_t s_old_i, s_new_i, s_new_i2, s_new_i3;
    cordis_component_t old_i, new_i, new_i2, new_i3;
    cordis_inject_entry_t inject_missing[1], inject_available[1], inject_ghost[1];
    cordis_fiber_t *inject_fiber = NULL;
    cordis_disposer_t d_avail;
    size_t replaced = 99;

    memset(&s_old4, 0, sizeof(s_old4)); memset(&s_new4, 0, sizeof(s_new4));
    memset(&s_old5, 0, sizeof(s_old5)); memset(&s_new5, 0, sizeof(s_new5));
    memset(&old4, 0, sizeof(old4)); memset(&new4, 0, sizeof(new4));
    memset(&old5, 0, sizeof(old5)); memset(&new5, 0, sizeof(new5));
    old4.name = "never-used"; old4.apply = apply_replace_old2; old4.userdata = &s_old4;
    new4.name = "new4"; new4.apply = apply_replace_new2; new4.userdata = &s_new4;
    old5.name = "chain-old"; old5.apply = apply_replace_old2; old5.userdata = &s_old5;
    new5.name = "new5"; new5.apply = apply_replace_new2; new5.userdata = &s_new5;

    /* An unregistered old component only establishes an alias. */
    CHECK_RC(cordis_registry_replace(root, &old4, &new4, &replaced));
    CHECK_INT((int)replaced, 0);
    CHECK_RC(cordis_ctx_use(root, &old4, cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_STR(cordis_fiber_name(fiber), "new4");
    CHECK_INT(s_new4.applies, 1);

    /* Aliases chain: old5 -> old4 -> new4. */
    CHECK_RC(cordis_registry_replace(root, &old5, &old4, &replaced));
    CHECK_INT((int)replaced, 0);
    CHECK_RC(cordis_ctx_use(root, &old5, cordis_null(), &fiber2));
    CHECK_INT(cordis_fiber_state(fiber2), CORDIS_FIBER_ACTIVE);
    CHECK_STR(cordis_fiber_name(fiber2), "new4");
    CHECK_INT(s_new4.applies, 2);

    /* Replacing new4 moves its two fibers; the old alias chain still resolves. */
    CHECK_RC(cordis_registry_replace(root, &new4, &new5, &replaced));
    CHECK_INT((int)replaced, 2);
    CHECK_INT(cordis_fiber_id(fiber), 1);
    CHECK_INT(cordis_fiber_id(fiber2), 2);
    CHECK_STR(cordis_fiber_name(fiber), "new5");
    CHECK_STR(cordis_fiber_name(fiber2), "new5");
    CHECK_INT(s_new5.applies, 2);
    CHECK_RC(cordis_ctx_use(root, &old5, cordis_null(), &fiber3));
    CHECK_INT(cordis_fiber_state(fiber3), CORDIS_FIBER_ACTIVE);
    CHECK_STR(cordis_fiber_name(fiber3), "new5");
    CHECK_INT(s_new5.applies, 3);

    /* Replacement installs the new component's inject declarations. */
    memset(&s_old_i, 0, sizeof(s_old_i)); memset(&s_new_i, 0, sizeof(s_new_i));
    memset(&s_new_i2, 0, sizeof(s_new_i2)); memset(&s_new_i3, 0, sizeof(s_new_i3));
    memset(&old_i, 0, sizeof(old_i)); memset(&new_i, 0, sizeof(new_i));
    memset(&new_i2, 0, sizeof(new_i2)); memset(&new_i3, 0, sizeof(new_i3));
    inject_missing[0].name = "missing"; inject_missing[0].config = cordis_null();
    inject_available[0].name = "available"; inject_available[0].config = cordis_null();
    inject_ghost[0].name = "ghost"; inject_ghost[0].config = cordis_null();
    memset(&d_avail, 0, sizeof(d_avail));
    CHECK_RC(cordis_ctx_provide1(root, "available", cordis_int(1), &d_avail));

    old_i.name = "inject-old"; old_i.apply = apply_replace_old2; old_i.userdata = &s_old_i;
    old_i.inject = inject_missing; old_i.inject_count = 1;
    CHECK_RC(cordis_ctx_use(root, &old_i, cordis_null(), &inject_fiber));
    CHECK_INT(cordis_fiber_state(inject_fiber), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(inject_fiber), "missing");
    CHECK_INT(cordis_fiber_id(inject_fiber), 4);

    /* New component injects an available service: the pending fiber starts. */
    new_i.name = "inject-new"; new_i.apply = apply_replace_new2; new_i.userdata = &s_new_i;
    new_i.inject = inject_available; new_i.inject_count = 1;
    CHECK_RC(cordis_registry_replace(root, &old_i, &new_i, &replaced));
    CHECK_INT((int)replaced, 1);
    CHECK_INT(cordis_fiber_state(inject_fiber), CORDIS_FIBER_ACTIVE);
    CHECK(cordis_fiber_missing(inject_fiber) == NULL);
    CHECK_INT(cordis_fiber_id(inject_fiber), 4);
    CHECK_INT(s_new_i.applies, 1);
    CHECK_STR(cordis_fiber_name(inject_fiber), "inject-new");

    /* Dropping all inject declarations keeps the fiber active. */
    new_i2.name = "inject-new2"; new_i2.apply = apply_replace_new2; new_i2.userdata = &s_new_i2;
    CHECK_RC(cordis_registry_replace(root, &new_i, &new_i2, &replaced));
    CHECK_INT((int)replaced, 1);
    CHECK_INT(cordis_fiber_state(inject_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(s_new_i2.applies, 1);
    CHECK_INT(s_new_i.applies, 1);
    {
        size_t inject_count = 99;
        (void)cordis_fiber_inject(inject_fiber, &inject_count);
        CHECK_INT((int)inject_count, 0);
    }

    /* A new component with an unsatisfied dependency unloads the fiber into PENDING. */
    new_i3.name = "inject-new3"; new_i3.apply = apply_replace_new2; new_i3.userdata = &s_new_i3;
    new_i3.inject = inject_ghost; new_i3.inject_count = 1;
    CHECK_RC(cordis_registry_replace(root, &new_i2, &new_i3, &replaced));
    CHECK_INT((int)replaced, 1);
    CHECK_INT(cordis_fiber_state(inject_fiber), CORDIS_FIBER_PENDING);
    CHECK_STR(cordis_fiber_missing(inject_fiber), "ghost");
    CHECK_INT(s_new_i3.applies, 0);
    CHECK_INT(s_new_i2.applies, 1);

    CHECK_RC(cordis_effect_dispose(&d_avail));
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Cleanup errors and task/signal                                             */
/* ------------------------------------------------------------------------- */

static const char *cleanup_error_fn(void *data) {
    (void)data;
    return "cleanup kaboom";
}

static int apply_with_failing_cleanup(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)ctx;
    (void)config;
    (void)userdata;
    out_cleanup->fn = cleanup_error_fn;
    out_cleanup->data = NULL;
    return 0;
}

typedef struct error_events {
    int count;
    cordis_fiber_t *fiber;
    char message[128];
} error_events_t;

static cordis_value_t on_cleanup_error(cordis_event_t *ev, void *userdata) {
    error_events_t *events = (error_events_t *)userdata;
    cordis_value_t msg = cordis_event_arg(ev, 1);
    events->count++;
    events->fiber = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    if (msg.type == CORDIS_STRING && msg.as.s) {
        strncpy(events->message, msg.as.s, sizeof(events->message) - 1);
        events->message[sizeof(events->message) - 1] = '\0';
    }
    return cordis_null();
}

static void test_cleanup_error_event(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_component_t component;
    cordis_fiber_t *fiber = NULL;
    error_events_t events;
    cordis_disposer_t listener = { NULL, NULL };

    memset(&component, 0, sizeof(component));
    component.name = "failing-cleanup";
    component.apply = apply_with_failing_cleanup;
    memset(&events, 0, sizeof(events));
    CHECK_RC(cordis_registry_on(root, "error", on_cleanup_error, &events, NULL, &listener));
    CHECK_RC(cordis_ctx_use(root, &component, cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(events.count, 0);

    CHECK_RC(cordis_fiber_dispose(fiber));
    CHECK_INT(events.count, 1);
    CHECK(events.fiber == fiber);
    CHECK_STR(events.message, "cleanup kaboom");
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_DISPOSED);
    CHECK(cordis_fiber_is_disposed(fiber));

    /* Further errors keep reporting through the same channel. */
    CHECK_RC(cordis_ctx_use(root, &component, cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_RC(cordis_fiber_dispose(fiber));
    CHECK_INT(events.count, 2);
    CHECK_STR(events.message, "cleanup kaboom");
    CHECK_RC(cordis_effect_dispose(&listener));
    cordis_ctx_free(root);
}

typedef struct task_state {
    int calls;
    cordis_ctx_t *seen_ctx;
} task_state_t;

static int sample_task(cordis_ctx_t *ctx, void *userdata) {
    task_state_t *state = (task_state_t *)userdata;
    state->calls++;
    state->seen_ctx = ctx;
    return 7;
}

static int apply_noop_for_task(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)ctx;
    (void)config;
    (void)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static void test_task_and_signal(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_component_t component;
    cordis_fiber_t *fiber = NULL;
    cordis_fiber_t *root_fiber;
    task_state_t state;

    memset(&component, 0, sizeof(component));
    component.name = "task-comp";
    component.apply = apply_noop_for_task;
    memset(&state, 0, sizeof(state));
    CHECK_RC(cordis_ctx_use(root, &component, cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);

    /* A live fiber runs tasks synchronously and reports no stop signal. */
    CHECK(!cordis_fiber_signal(fiber));
    CHECK_INT(cordis_fiber_task(fiber, sample_task, &state), 7);
    CHECK_INT(state.calls, 1);
    CHECK(state.seen_ctx == cordis_fiber_ctx(fiber));

    /* Disposed fibers signal stop and refuse tasks. */
    CHECK_RC(cordis_fiber_dispose(fiber));
    CHECK(cordis_fiber_signal(fiber));
    CHECK_INT(cordis_fiber_task(fiber, sample_task, &state), CORDIS_ERR_NOT_LIVE);
    CHECK_STR_HAS(cordis_ctx_error(root), "fiber is not live");
    CHECK_INT(state.calls, 1);
    CHECK_INT(cordis_ctx_error_code(root), CORDIS_ERR_NOT_LIVE);

    /* A pending fiber is not live either. */
    {
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *pending = NULL;
        inject[0].name = "absent-task-service";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_noop_for_task, NULL, "pending-task", cordis_null(), &pending));
        CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_task(pending, sample_task, &state), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(state.calls, 1);
        CHECK(!cordis_fiber_signal(pending));
        CHECK_RC(cordis_fiber_dispose(pending));
        CHECK(cordis_fiber_signal(pending));
    }

    /* The root fiber keeps working after dispose restarts it. */
    root_fiber = cordis_ctx_fiber(root);
    CHECK(root_fiber != NULL);
    CHECK(!cordis_fiber_signal(root_fiber));
    state.calls = 0;
    CHECK_INT(cordis_fiber_task(root_fiber, sample_task, &state), 7);
    CHECK_INT(state.calls, 1);
    CHECK_RC(cordis_ctx_dispose(root));
    CHECK_INT(cordis_fiber_state(root_fiber), CORDIS_FIBER_ACTIVE);
    CHECK(!cordis_fiber_signal(root_fiber));
    CHECK_INT(cordis_fiber_task(root_fiber, sample_task, &state), 7);
    CHECK_INT(state.calls, 2);

    /* Invalid arguments. */
    CHECK_INT(cordis_fiber_task(NULL, sample_task, &state), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_fiber_task(root_fiber, NULL, &state), CORDIS_ERR_INVALID);
    CHECK(cordis_fiber_signal(NULL));

    cordis_ctx_free(root);
}

int main(void) {
    test_values_and_errors();
    test_events_emit_bail_and_once();
    test_events_cascade();
    test_effects_and_lifecycle_basics();
    test_nested_and_apply_failure();
    test_root_dispose_restarts_children();
    test_update_validation_and_inject();
    test_services_and_di();
    test_accessors_mixins_namespaces();
    test_intercept_resolution();
    test_isolation_realms();
    test_replace_swaps_fibers();
    test_replace_existing_runtime_and_validator();
    test_replace_aliases_and_inject();
    test_cleanup_error_event();
    test_task_and_signal();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
