/* Equivalence tests against the TypeScript Cordis core (packages/core tests).
 *
 * The C port is synchronous and has no JS object model, so these tests mirror the
 * observable behavior of the synchronous scenarios of the TS suite (events, labels,
 * deprecated internal events, intercept metadata, registry queries, get/set
 * cascades, effects/leak) rather than copying its code 1:1.
 */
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
/* Shared helpers                                                             */
/* ------------------------------------------------------------------------- */

typedef struct list_state {
    int values[64];
    int count;
} list_state_t;

static void list_add(list_state_t *state, int value) {
    if (state->count < 64) state->values[state->count++] = value;
}

static bool fiber_has_effect_label(const cordis_fiber_t *fiber, const char *label) {
    size_t i, count = cordis_fiber_effect_count(fiber);
    for (i = 0; i < count; i++) {
        cordis_effect_t *effect = cordis_fiber_effect(fiber, i);
        const char *actual = cordis_effect_label(effect);
        if (actual && strcmp(actual, label) == 0) return true;
    }
    return false;
}

static cordis_value_t listener_noop(cordis_event_t *ev, void *userdata) {
    (void)ev; (void)userdata;
    return cordis_null();
}

static cordis_value_t listener_log(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    list_add(state, (int)cordis_event_arg(ev, 0).as.i);
    return cordis_null();
}

static int apply_noop_component(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)ctx; (void)config; (void)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static int apply_server(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata);

static int apply_replace_old(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    return apply_noop_component(ctx, config, out_cleanup, userdata);
}

static int apply_replace_new(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    return apply_noop_component(ctx, config, out_cleanup, userdata);
}

/* ------------------------------------------------------------------------- */
/* Events: snapshot semantics, prepend, once and cascade edge cases           */
/* ------------------------------------------------------------------------- */

static cordis_value_t listener_remove_target(cordis_event_t *ev, void *userdata) {
    cordis_disposer_t *target = (cordis_disposer_t *)userdata;
    (void)ev;
    if (target && target->fn) cordis_effect_dispose(target);
    return cordis_null();
}

typedef struct late_state {
    cordis_ctx_t *ctx;
    cordis_disposer_t *out;
    list_state_t log;
} late_state_t;

static cordis_value_t listener_add_late(cordis_event_t *ev, void *userdata) {
    late_state_t *state = (late_state_t *)userdata;
    (void)ev;
    if (state->out && !state->out->fn) {
        cordis_ctx_on(state->ctx, "late", listener_log, &state->log, NULL, state->out);
    }
    return cordis_null();
}

static cordis_value_t listener_id1(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    (void)ev;
    list_add(state, 1);
    return cordis_null();
}

static cordis_value_t listener_id2(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    (void)ev;
    list_add(state, 2);
    return cordis_null();
}

static cordis_value_t listener_id3(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    (void)ev;
    list_add(state, 3);
    return cordis_null();
}

static int g_once_calls = 0;
static int g_once_normal_calls = 0;
static cordis_ctx_t *g_once_ctx = NULL;

static cordis_value_t listener_once_recursive(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    g_once_calls++;
    list_add(state, (int)cordis_event_arg(ev, 0).as.i);
    if (g_once_calls == 1) {
        cordis_value_t arg = cordis_int(99);
        cordis_ctx_emit(g_once_ctx, "ping", &arg, 1);
    }
    return cordis_null();
}

static cordis_value_t listener_ping_normal(cordis_event_t *ev, void *userdata) {
    (void)ev; (void)userdata;
    g_once_normal_calls++;
    return cordis_null();
}

static cordis_value_t listener_emit_fail(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    cordis_event_fail(ev, "listener exploded");
    return cordis_null();
}

static int g_fail_after_runs = 0;
static cordis_value_t listener_after_fail(cordis_event_t *ev, void *userdata) {
    (void)ev; (void)userdata;
    g_fail_after_runs++;
    return cordis_null();
}

/* cascade helpers */
static cordis_value_t cascade_terminal_two(const cordis_value_t *args, size_t argc, void *userdata) {
    (void)args; (void)argc;
    if (userdata) (*(int *)userdata)++;
    return cordis_int(2);
}

static cordis_value_t cascade_plus_one(cordis_event_t *ev, void *userdata) {
    list_state_t *log = (list_state_t *)userdata;
    cordis_value_t inner = cordis_event_next(ev);
    if (log) list_add(log, (int)inner.as.i);
    return cordis_int(cordis_event_arg(ev, 0).as.i + inner.as.i);
}

static cordis_disposer_t g_cascade_removed;
static cordis_value_t cascade_dispose_then_next(cordis_event_t *ev, void *userdata) {
    cordis_value_t value = cordis_event_arg(ev, 0);
    (void)userdata;
    cordis_effect_dispose(&g_cascade_removed);
    return cordis_int(value.as.i + cordis_event_next(ev).as.i);
}

static cordis_value_t cascade_remaining(cordis_event_t *ev, void *userdata) {
    list_state_t *log = (list_state_t *)userdata;
    list_add(log, 1);
    return cordis_int(cordis_event_arg(ev, 0).as.i + cordis_event_next(ev).as.i);
}

static cordis_ctx_t *g_cascade_add_ctx = NULL;
static cordis_disposer_t g_cascade_added_disposer;
static int g_cascade_added_calls = 0;

static cordis_value_t cascade_added_listener(cordis_event_t *ev, void *userdata) {
    (void)ev; (void)userdata;
    g_cascade_added_calls++;
    return cordis_int(cordis_event_arg(ev, 0).as.i + cordis_event_next(ev).as.i);
}

static cordis_value_t cascade_add_during(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    if (!g_cascade_added_disposer.fn) {
        cordis_ctx_on(g_cascade_add_ctx, "defer", cascade_added_listener, NULL, NULL, &g_cascade_added_disposer);
    }
    return cordis_event_next(ev);
}

static int g_cascade_nested = 0;
static int g_cascade_once_calls = 0;
static cordis_ctx_t *g_cascade_rec_ctx = NULL;

static cordis_value_t cascade_once_recursive(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    g_cascade_once_calls++;
    return cordis_int(cordis_event_arg(ev, 0).as.i + cordis_event_next(ev).as.i);
}

static cordis_value_t cascade_recursive_first(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    if (!g_cascade_nested) {
        cordis_value_t arg = cordis_event_arg(ev, 0);
        cordis_value_t out;
        g_cascade_nested = 1;
        cordis_ctx_cascade(g_cascade_rec_ctx, "recursive", &arg, 1, cascade_terminal_two, NULL, &out);
    }
    return cordis_event_next(ev);
}

static int g_dup_terminal_calls = 0;
static cordis_value_t cascade_dup_next(cordis_event_t *ev, void *userdata) {
    cordis_value_t first;
    cordis_value_t second;
    (void)userdata;
    first = cordis_event_next(ev);
    second = cordis_event_next(ev);
    return cordis_int(first.as.i + second.as.i);
}

static cordis_event_t *g_outer_frame_ev = NULL;
static list_state_t *g_outer_frame_log = NULL;

static cordis_value_t cascade_outer_first(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    g_outer_frame_ev = ev;
    list_add(g_outer_frame_log, 1);
    return cordis_event_next(ev);
}

static cordis_value_t cascade_outer_second(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    list_add(g_outer_frame_log, 2);
    return cordis_event_next(ev);
}

static cordis_value_t outer_frame_terminal(const cordis_value_t *args, size_t argc, void *userdata) {
    (void)args; (void)argc;
    list_add((list_state_t *)userdata, 3);
    /* Reuse the continuation from the outer frame: already called -> reject. */
    return cordis_event_next(g_outer_frame_ev);
}

static void test_events_snapshot_prepend_once(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    list_state_t log;
    cordis_disposer_t d_remove = {0}, d_b = {0}, d_c = {0};
    cordis_value_t arg;

    /* 1. removed listener during dispatch is skipped */
    memset(&log, 0, sizeof(log));
    {
        cordis_event_options_t front;
        front.prepend = true;
        front.global = false;
        front.label = NULL;
        CHECK_RC(cordis_ctx_on(root, "rm", listener_log, &log, NULL, &d_b));
        CHECK_RC(cordis_ctx_on(root, "rm", listener_log, &log, NULL, &d_c));
        /* prepended remover runs first and disposes the next listener before it is reached */
        CHECK_RC(cordis_ctx_on(root, "rm", listener_remove_target, &d_b, &front, &d_remove));
    }
    /* order: remover, d_b, d_c -> d_b is removed before it runs, d_c still runs */
    arg = cordis_int(5);
    CHECK_RC(cordis_ctx_emit(root, "rm", &arg, 1));
    CHECK_INT(log.count, 1); /* d_b removed before it ran, d_c ran */
    CHECK_INT(log.values[0], 5);
    arg = cordis_int(6);
    CHECK_RC(cordis_ctx_emit(root, "rm", &arg, 1));
    CHECK_INT(log.count, 2); /* d_b stays removed, d_c ran again */
    cordis_effect_dispose(&d_b);
    cordis_effect_dispose(&d_c);

    /* 2. listeners added during dispatch start with the next dispatch */
    {
        late_state_t late;
        cordis_disposer_t d_late = {0}, d_first = {0};
        memset(&late, 0, sizeof(late));
        late.ctx = root;
        late.out = &d_late;
        CHECK_RC(cordis_ctx_on(root, "late", listener_add_late, &late, NULL, &d_first));
        arg = cordis_int(7);
        CHECK_RC(cordis_ctx_emit(root, "late", &arg, 1));
        CHECK_INT(late.log.count, 0);
        CHECK_RC(cordis_ctx_emit(root, "late", &arg, 1));
        CHECK_INT(late.log.count, 1);
        CHECK_INT(late.log.values[0], 7);
        cordis_effect_dispose(&d_first);
        cordis_effect_dispose(&d_late);
    }

    /* 3. prepend inserts before existing and later listeners */
    memset(&log, 0, sizeof(log));
    {
        cordis_event_options_t prepend;
        cordis_disposer_t d1, d2, d3;
        prepend.prepend = true;
        prepend.global = false;
        prepend.label = NULL;
        CHECK_RC(cordis_ctx_on(root, "order", listener_id1, &log, NULL, &d1));
        CHECK_RC(cordis_ctx_on(root, "order", listener_id2, &log, &prepend, &d2));
        CHECK_RC(cordis_ctx_on(root, "order", listener_id3, &log, NULL, &d3));
        CHECK_RC(cordis_ctx_emit(root, "order", NULL, 0));
        CHECK_INT(log.count, 3);
        CHECK_INT(log.values[0], 2);
        CHECK_INT(log.values[1], 1);
        CHECK_INT(log.values[2], 3);
        cordis_effect_dispose(&d1);
        cordis_effect_dispose(&d2);
        cordis_effect_dispose(&d3);
    }

    /* 4. once(): removed before invocation, recursive emit does not re-enter it */
    memset(&log, 0, sizeof(log));
    g_once_calls = 0;
    g_once_normal_calls = 0;
    g_once_ctx = root;
    {
        cordis_disposer_t d_once, d_normal;
        CHECK_RC(cordis_ctx_on(root, "ping", listener_ping_normal, NULL, NULL, &d_normal));
        CHECK_RC(cordis_ctx_once(root, "ping", listener_once_recursive, &log, NULL, &d_once));
        arg = cordis_int(1);
        CHECK_RC(cordis_ctx_emit(root, "ping", &arg, 1));
        CHECK_INT(g_once_calls, 1);
        CHECK_INT(g_once_normal_calls, 2);
        CHECK_INT(log.count, 1);
        CHECK_INT(log.values[0], 1);
        arg = cordis_int(3);
        CHECK_RC(cordis_ctx_emit(root, "ping", &arg, 1));
        CHECK_INT(g_once_calls, 1);
        CHECK_INT(g_once_normal_calls, 3);
        cordis_effect_dispose(&d_normal);
        cordis_effect_dispose(&d_once);
    }

    /* 5. emit failure message is the AggregateError message and every listener still runs */
    g_fail_after_runs = 0;
    {
        cordis_disposer_t d1, d2;
        CHECK_RC(cordis_ctx_on(root, "fail", listener_emit_fail, NULL, NULL, &d1));
        CHECK_RC(cordis_ctx_on(root, "fail", listener_after_fail, NULL, NULL, &d2));
        CHECK_INT(cordis_ctx_emit(root, "fail", NULL, 0), CORDIS_ERR_EVENT);
        CHECK_INT(g_fail_after_runs, 1);
        CHECK_STR(cordis_ctx_error(root), "one or more listeners of event \"fail\" failed");
        cordis_effect_dispose(&d1);
        cordis_effect_dispose(&d2);
    }

    cordis_ctx_free(root);
}

static void test_events_cascade_edges(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_value_t arg, out;
    list_state_t log;

    /* 1. cascade continues past a removed listener */
    memset(&log, 0, sizeof(log));
    memset(&g_cascade_removed, 0, sizeof(g_cascade_removed));
    {
        cordis_disposer_t d_first, d_remaining;
        CHECK_RC(cordis_ctx_on(root, "c-remove", cascade_dispose_then_next, &log, NULL, &d_first));
        CHECK_RC(cordis_ctx_on(root, "c-remove", cascade_plus_one, &log, NULL, &g_cascade_removed));
        CHECK_RC(cordis_ctx_on(root, "c-remove", cascade_remaining, &log, NULL, &d_remaining));
        arg = cordis_int(1);
        CHECK_RC(cordis_ctx_cascade(root, "c-remove", &arg, 1, cascade_terminal_two, NULL, &out));
        CHECK_INT(out.as.i, 4);
        /* the removed listener never called next(), the remaining one did */
        CHECK_INT(log.count, 1);
        CHECK_INT(log.values[0], 1);
        cordis_effect_dispose(&d_first);
        cordis_effect_dispose(&d_remaining);
    }

    /* 2. cascade defers added listeners until the next dispatch */
    g_cascade_add_ctx = root;
    memset(&g_cascade_added_disposer, 0, sizeof(g_cascade_added_disposer));
    g_cascade_added_calls = 0;
    {
        cordis_disposer_t d_first;
        CHECK_RC(cordis_ctx_on(root, "defer", cascade_add_during, NULL, NULL, &d_first));
        arg = cordis_int(1);
        CHECK_RC(cordis_ctx_cascade(root, "defer", &arg, 1, cascade_terminal_two, NULL, &out));
        CHECK_INT(g_cascade_added_calls, 0);
        CHECK_INT(out.as.i, 2);
        CHECK_RC(cordis_ctx_cascade(root, "defer", &arg, 1, cascade_terminal_two, NULL, &out));
        CHECK_INT(g_cascade_added_calls, 1);
        CHECK_INT(out.as.i, 3);
        cordis_effect_dispose(&d_first);
        cordis_effect_dispose(&g_cascade_added_disposer);
    }

    /* 3. cascade continues after a recursive dispatch consumed a once listener */
    g_cascade_nested = 0;
    g_cascade_once_calls = 0;
    g_cascade_rec_ctx = root;
    {
        cordis_disposer_t d_first, d_once, d_last;
        CHECK_RC(cordis_ctx_on(root, "recursive", cascade_recursive_first, NULL, NULL, &d_first));
        CHECK_RC(cordis_ctx_once(root, "recursive", cascade_once_recursive, NULL, NULL, &d_once));
        CHECK_RC(cordis_ctx_on(root, "recursive", cascade_plus_one, NULL, NULL, &d_last));
        arg = cordis_int(1);
        CHECK_RC(cordis_ctx_cascade(root, "recursive", &arg, 1, cascade_terminal_two, NULL, &out));
        CHECK_INT(out.as.i, 3);
        /* once ran only inside the nested dispatch; the outer one skipped it */
        CHECK_INT(g_cascade_once_calls, 1);
        cordis_effect_dispose(&d_first);
        cordis_effect_dispose(&d_once);
        cordis_effect_dispose(&d_last);
    }

    /* 4. duplicate next() is rejected with the TS message */
    g_dup_terminal_calls = 0;
    {
        cordis_disposer_t d_first;
        CHECK_RC(cordis_ctx_on(root, "dup", cascade_dup_next, NULL, NULL, &d_first));
        arg = cordis_int(1);
        CHECK_INT(cordis_ctx_cascade(root, "dup", &arg, 1, cascade_terminal_two, &g_dup_terminal_calls, &out),
            CORDIS_ERR_CASCADE);
        CHECK_STR(cordis_ctx_error(root), "next() called multiple times");
        CHECK_INT(g_dup_terminal_calls, 1);
        cordis_effect_dispose(&d_first);
    }

    /* 5. continuations from outer frames are rejected once the frame has called next() */
    memset(&log, 0, sizeof(log));
    g_outer_frame_log = &log;
    g_outer_frame_ev = NULL;
    {
        cordis_disposer_t d_first, d_second;
        CHECK_RC(cordis_ctx_on(root, "outer", cascade_outer_first, NULL, NULL, &d_first));
        CHECK_RC(cordis_ctx_on(root, "outer", cascade_outer_second, NULL, NULL, &d_second));
        arg = cordis_int(1);
        CHECK_INT(cordis_ctx_cascade(root, "outer", &arg, 1, outer_frame_terminal, &log, &out),
            CORDIS_ERR_CASCADE);
        CHECK_STR(cordis_ctx_error(root), "next() called multiple times");
        CHECK_INT(log.count, 3);
        CHECK_INT(log.values[0], 1);
        CHECK_INT(log.values[1], 2);
        CHECK_INT(log.values[2], 3);
        cordis_effect_dispose(&d_first);
        cordis_effect_dispose(&d_second);
    }

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Default effect labels and deprecated internal/* forwarding                 */
/* ------------------------------------------------------------------------- */

static cordis_value_t listener_count_int(cordis_event_t *ev, void *userdata) {
    int *calls = (int *)userdata;
    (void)ev;
    (*calls)++;
    return cordis_null();
}

typedef struct update_hook_state {
    int calls;
    int arg;
} update_hook_state_t;

static cordis_value_t listener_update_forward(cordis_event_t *ev, void *userdata) {
    update_hook_state_t *state = (update_hook_state_t *)userdata;
    state->calls++;
    state->arg = (int)cordis_event_arg(ev, 0).as.i;
    return cordis_event_next(ev);
}

typedef struct names_state {
    char names[8][32];
    int count;
} names_state_t;

static cordis_value_t listener_record_name(cordis_event_t *ev, void *userdata) {
    names_state_t *state = (names_state_t *)userdata;
    cordis_value_t arg = cordis_event_arg(ev, 0);
    if (arg.type == CORDIS_STRING && arg.as.s && state->count < 8) {
        strncpy(state->names[state->count], arg.as.s, 31);
        state->names[state->count][31] = '\0';
        state->count++;
    }
    return cordis_null();
}

static void test_effect_labels(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_fiber_t *root_fiber = cordis_ctx_fiber(root);
    cordis_disposer_t d[7];
    size_t i;

    CHECK_INT(cordis_fiber_effect_count(root_fiber), 0);
    CHECK_RC(cordis_ctx_on(root, "custom-event", listener_noop, NULL, NULL, &d[0]));
    CHECK_INT(cordis_fiber_effect_count(root_fiber), 1);
    CHECK(fiber_has_effect_label(root_fiber, "ctx.on(\"custom-event\")"));
    CHECK_RC(cordis_ctx_once(root, "custom-event", listener_noop, NULL, NULL, &d[1]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx.on(\"custom-event\")"));
    CHECK_RC(cordis_registry_on(root, "status", listener_noop, NULL, NULL, &d[2]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx[Context.components].on(\"status\")"));
    CHECK_RC(cordis_registry_on(root, "service", listener_noop, NULL, NULL, &d[3]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx[Context.services].on(\"service\")"));
    CHECK_RC(cordis_ctx_on(root, "internal/update", listener_noop, NULL, NULL, &d[4]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx.fiber.on(\"update\")"));
    CHECK_RC(cordis_ctx_on(root, "internal/fiber", listener_noop, NULL, NULL, &d[5]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx[Context.components].on(\"fiber\")"));
    CHECK_RC(cordis_ctx_on(root, "internal/service", listener_noop, NULL, NULL, &d[6]));
    CHECK(fiber_has_effect_label(root_fiber, "ctx[Context.services].on(\"service\")"));
    CHECK_INT(cordis_fiber_effect_count(root_fiber), 7);
    for (i = 0; i < 7; i++) CHECK_RC(cordis_effect_dispose(&d[i]));
    CHECK_INT(cordis_fiber_effect_count(root_fiber), 0);

    /* An explicit label option still wins. */
    {
        cordis_event_options_t opts;
        opts.prepend = false;
        opts.global = false;
        opts.label = "explicit-label";
        CHECK_RC(cordis_ctx_on(root, "custom-event", listener_noop, NULL, &opts, &d[0]));
        CHECK(fiber_has_effect_label(root_fiber, "explicit-label"));
        CHECK_RC(cordis_effect_dispose(&d[0]));
    }
    cordis_ctx_free(root);
}

static void test_internal_forwarding(void) {
    /* 1. host events reach listeners registered through internal/* */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        int fiber_calls = 0, status_calls = 0, replace_calls = 0;
        update_hook_state_t update_state;
        cordis_disposer_t d_fiber, d_status, d_replace, d_update;
        cordis_component_t old_comp, new_comp, active_comp;
        cordis_fiber_t *fiber = NULL;
        cordis_value_t v;
        size_t replaced = 0;

        memset(&update_state, 0, sizeof(update_state));
        memset(&old_comp, 0, sizeof(old_comp));
        memset(&new_comp, 0, sizeof(new_comp));
        memset(&active_comp, 0, sizeof(active_comp));
        old_comp.name = "old";
        old_comp.apply = apply_replace_old;
        new_comp = old_comp;
        new_comp.name = "new";
        new_comp.apply = apply_replace_new;
        active_comp.name = "active";
        active_comp.apply = apply_noop_component;

        CHECK_RC(cordis_ctx_on(root, "internal/fiber", listener_count_int, &fiber_calls, NULL, &d_fiber));
        CHECK_RC(cordis_ctx_on(root, "internal/status", listener_count_int, &status_calls, NULL, &d_status));
        CHECK_RC(cordis_ctx_on(root, "internal/replace", listener_count_int, &replace_calls, NULL, &d_replace));
        CHECK_RC(cordis_ctx_on(root, "internal/update", listener_update_forward, &update_state, NULL, &d_update));

        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK(fiber_calls >= 1);
        CHECK(status_calls >= 1);
        CHECK_INT(replace_calls, 0);

        CHECK_RC(cordis_registry_replace(root, &old_comp, &new_comp, &replaced));
        CHECK_INT(replaced, 1);
        CHECK_INT(replace_calls, 1);

        CHECK_RC(cordis_fiber_update(fiber, cordis_int(7)));
        CHECK_INT(update_state.calls, 1);
        CHECK_INT(update_state.arg, 1);
        v = cordis_fiber_config(fiber);
        CHECK_INT(v.as.i, 7);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK(cordis_fiber_failure(fiber) == NULL);

        CHECK_RC(cordis_ctx_use(root, &active_comp, cordis_null(), NULL));
        CHECK(fiber_calls >= 2);
        CHECK(status_calls >= 2);

        CHECK_RC(cordis_effect_dispose(&d_fiber));
        CHECK_RC(cordis_effect_dispose(&d_status));
        CHECK_RC(cordis_effect_dispose(&d_replace));
        CHECK_RC(cordis_effect_dispose(&d_update));
        cordis_ctx_free(root);
    }

    /* 2. internal/service keeps the filter and the global option */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_ctx_t *iso;
        names_state_t filtered, global_names;
        cordis_event_options_t global_opt;
        cordis_disposer_t d_filtered, d_global;
        cordis_component_t svc_comp;

        memset(&filtered, 0, sizeof(filtered));
        memset(&global_names, 0, sizeof(global_names));
        memset(&svc_comp, 0, sizeof(svc_comp));
        svc_comp.name = "svc";
        svc_comp.apply = apply_server;
        svc_comp.userdata = (void *)"svc";
        global_opt.prepend = false;
        global_opt.global = true;
        global_opt.label = NULL;

        CHECK_RC(cordis_ctx_on(root, "internal/service", listener_record_name, &filtered, NULL, &d_filtered));
        CHECK_RC(cordis_ctx_on(root, "internal/service", listener_record_name, &global_names, &global_opt, &d_global));

        iso = cordis_ctx_isolate(root, "svc", 0);
        CHECK(iso != NULL);
        CHECK_RC(cordis_ctx_use(iso, &svc_comp, cordis_null(), NULL));

        /* non-global listener is filtered out by the isolated realm, global one is not */
        CHECK_INT(filtered.count, 0);
        CHECK(global_names.count >= 1);
        if (global_names.count >= 1) CHECK_STR(global_names.names[0], "svc");

        CHECK_RC(cordis_effect_dispose(&d_filtered));
        CHECK_RC(cordis_effect_dispose(&d_global));
        cordis_ctx_free(root);
    }

    /* 3. an unknown internal/* name stays a plain global event */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        int calls = 0;
        cordis_disposer_t d;
        CHECK_RC(cordis_ctx_on(root, "internal/unknown", listener_count_int, &calls, NULL, &d));
        CHECK_RC(cordis_ctx_emit(root, "internal/unknown", NULL, 0));
        CHECK_INT(calls, 1);
        CHECK_RC(cordis_events_emit(cordis_ctx_registry_events(root), "internal/unknown", NULL, 0));
        CHECK_INT(calls, 1);
        CHECK_RC(cordis_effect_dispose(&d));
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Intercept metadata resolution (intercept.spec.ts)                          */
/* ------------------------------------------------------------------------- */

typedef struct merge_buf {
    char text[256];
    int count;
} merge_buf_t;

static cordis_value_t merge_join(const cordis_value_t *values, size_t count, void *userdata) {
    merge_buf_t *buf = (merge_buf_t *)userdata;
    size_t i;
    buf->text[0] = '\0';
    buf->count = (int)count;
    for (i = 0; i < count; i++) {
        const char *s = values[i].type == CORDIS_STRING && values[i].as.s ? values[i].as.s : "";
        if (i) strcat(buf->text, "|");
        strcat(buf->text, s);
    }
    return cordis_string(buf->text);
}

/* Provider that publishes a service named by userdata. */
static int apply_server(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    const char *name = (const char *)userdata;
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    rc = cordis_ctx_provide(ctx, name, cordis_string("impl"), NULL, NULL, NULL);
    return rc == CORDIS_OK ? 0 : rc;
}

typedef struct server_ctx_state {
    cordis_ctx_t *provider_ctx;
} server_ctx_state_t;

static int apply_server_ctx(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    server_ctx_state_t *state = (server_ctx_state_t *)userdata;
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    state->provider_ctx = ctx;
    rc = cordis_ctx_provide(ctx, "foo", cordis_string("impl"), NULL, NULL, NULL);
    return rc == CORDIS_OK ? 0 : rc;
}

typedef struct probe_state {
    cordis_ctx_t *ctx;
    cordis_fiber_t *fiber;
    cordis_ctx_t *inner;
    merge_buf_t buf;
    int count_seen;
    cordis_value_t last;
    int rc;
    int mode;
    const char *inner_config;
} probe_state_t;

/* mode 0: resolve from the (possibly intercepted) ctx itself, using merge_join */
static int apply_probe_self(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    probe_state_t *state = (probe_state_t *)userdata;
    cordis_ctx_t *use = state->mode == 1
        ? cordis_ctx_intercept(ctx, "foo", cordis_string(state->inner_config ? state->inner_config : "c=3")) : ctx;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    state->ctx = ctx;
    if (state->mode == 1) state->inner = use;
    state->rc = cordis_ctx_resolve_intercept_ex(use, ctx, "foo", merge_join, &state->buf, &state->last);
    state->count_seen = state->buf.count;
    return 0;
}

static int apply_probe_child(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    probe_state_t *state = (probe_state_t *)userdata;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    state->ctx = ctx;
    state->rc = cordis_ctx_resolve_intercept_ex(ctx, ctx, "foo", merge_join, &state->buf, &state->last);
    state->count_seen = state->buf.count;
    return 0;
}

/* mode 2 (outer): spawns a child component without its own inject, and an inner injected fiber */
static int apply_probe_outer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    probe_state_t *state = (probe_state_t *)userdata;
    cordis_component_t child_comp;
    cordis_inject_entry_t inner_inject[1];
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    memset(&child_comp, 0, sizeof(child_comp));
    child_comp.name = "probe-child";
    child_comp.apply = apply_probe_child;
    child_comp.userdata = &state[1];
    rc = cordis_ctx_use(ctx, &child_comp, cordis_null(), NULL);
    if (rc != CORDIS_OK) return rc;
    inner_inject[0].name = "foo";
    inner_inject[0].config = cordis_string("b=2");
    rc = cordis_ctx_inject(ctx, inner_inject, 1, apply_probe_self, &state[2], "probe-inner", cordis_null(), NULL);
    return rc;
}

/* isolation boundary probe: isolates foo with shared label 1 before resolving */
static int apply_probe_isolated(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    probe_state_t *state = (probe_state_t *)userdata;
    cordis_ctx_t *iso;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    iso = cordis_ctx_isolate(ctx, "foo", 1);
    state->ctx = ctx;
    state->inner = iso;
    state->buf.count = -1;
    state->rc = cordis_ctx_resolve_intercept_ex(iso, iso, "foo", merge_join, &state->buf, &state->last);
    state->count_seen = state->buf.count;
    state->buf.text[0] = '\0';
    return 0;
}

/* own provision probe */
typedef struct own_provision_state {
    probe_state_t probes[3];
    cordis_disposer_t provision;
} own_provision_state_t;

static int apply_probe_own(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    own_provision_state_t *state = (own_provision_state_t *)userdata;
    cordis_ctx_t *isolated;
    cordis_ctx_t *isolated_intercepted;
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    /* 1. ctx.foo -> injected metadata {a=1} */
    state->probes[0].rc = cordis_ctx_resolve_intercept_ex(ctx, ctx, "foo", merge_join, &state->probes[0].buf,
        &state->probes[0].last);
    state->probes[0].count_seen = state->probes[0].buf.count;
    /* 2. own provision in a fresh realm -> {} (no injected metadata) */
    isolated = cordis_ctx_isolate(ctx, "foo", 0);
    rc = cordis_ctx_provide(isolated, "foo", cordis_string("own"), NULL, NULL, &state->provision);
    if (rc != CORDIS_OK) return rc;
    state->probes[1].rc = cordis_ctx_resolve_intercept_ex(isolated, isolated, "foo", merge_join,
        &state->probes[1].buf, &state->probes[1].last);
    state->probes[1].count_seen = state->probes[1].buf.count;
    /* 3. own provision + overlay {b=2} -> {b=2} only */
    isolated_intercepted = cordis_ctx_intercept(isolated, "foo", cordis_string("b=2"));
    state->probes[2].rc = cordis_ctx_resolve_intercept_ex(isolated_intercepted, isolated_intercepted, "foo",
        merge_join, &state->probes[2].buf, &state->probes[2].last);
    state->probes[2].count_seen = state->probes[2].buf.count;
    return 0;
}

static void test_intercept_equivalence(void) {
    /* 1. merge context intercepts from outer to inner */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        server_ctx_state_t server;
        cordis_component_t comp;
        cordis_ctx_t *outer, *inner;
        merge_buf_t buf;
        cordis_value_t value;

        memset(&server, 0, sizeof(server));
        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server_ctx;
        comp.userdata = &server;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        CHECK(server.provider_ctx != NULL);
        outer = cordis_ctx_intercept(root, "foo", cordis_string("a=1,b=1"));
        inner = cordis_ctx_intercept(outer, "foo", cordis_string("b=2"));
        CHECK(inner != NULL);
        memset(&buf, 0, sizeof(buf));
        CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, server.provider_ctx, "foo", merge_join, &buf, &value));
        CHECK_INT(buf.count, 2);
        CHECK_STR(buf.text, "a=1,b=1|b=2");
        /* without a merge, the innermost overlay wins */
        CHECK_RC(cordis_ctx_resolve_intercept_ex(inner, server.provider_ctx, "foo", NULL, NULL, &value));
        CHECK_INT(value.type, CORDIS_STRING);
        CHECK_STR(value.as.s, "b=2");
        cordis_ctx_free(root);
    }

    /* 2. merge injected config under context intercepts */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_ctx_t *outer;
        cordis_inject_entry_t inject[1];
        probe_state_t probe;
        cordis_fiber_t *fiber = NULL;

        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server;
        comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        outer = cordis_ctx_intercept(root, "foo", cordis_string("b=2"));
        memset(&probe, 0, sizeof(probe));
        probe.mode = 1;
        inject[0].name = "foo";
        inject[0].config = cordis_string("a=1,b=1");
        CHECK_RC(cordis_ctx_inject(outer, inject, 1, apply_probe_self, &probe, "consumer", cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(probe.rc);
        CHECK_INT(probe.count_seen, 3);
        CHECK_STR(probe.buf.text, "a=1,b=1|b=2|c=3");
        cordis_ctx_free(root);
    }

    /* 3. take injected config from the declaring fiber; nearest declaration wins */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_inject_entry_t inject[1];
        probe_state_t probes[3];
        cordis_fiber_t *fiber = NULL;

        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server;
        comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        memset(probes, 0, sizeof(probes));
        probes[0].mode = 2; /* outer spawns child and inner injected fiber */
        inject[0].name = "foo";
        inject[0].config = cordis_string("a=1");
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_probe_outer, &probes[0], "outer", cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        /* child (no declaration of its own) inherits the outer fiber's injected config */
        CHECK_RC(probes[1].rc);
        CHECK_STR(probes[1].buf.text, "a=1");
        CHECK_INT(probes[1].count_seen, 1);
        /* inner declaration wins and the outer one is not merged in */
        CHECK_RC(probes[2].rc);
        CHECK_STR(probes[2].buf.text, "b=2");
        CHECK_INT(probes[2].count_seen, 1);
        cordis_ctx_free(root);
    }

    /* 4. stop looking for injected config at an isolation boundary */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_ctx_t *iso_root;
        cordis_inject_entry_t inject[1];
        probe_state_t probe;
        cordis_fiber_t *fiber = NULL;

        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server;
        comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        /* provider in the shared realm "@shared-1" */
        iso_root = cordis_ctx_isolate(root, "foo", 1);
        CHECK(iso_root != NULL);
        CHECK_RC(cordis_ctx_use(iso_root, &comp, cordis_null(), NULL));
        memset(&probe, 0, sizeof(probe));
        inject[0].name = "foo";
        inject[0].config = cordis_string("a=1");
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_probe_isolated, &probe, "outer", cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(probe.rc);
        CHECK_INT(probe.count_seen, 0);
        CHECK_STR(probe.buf.text, "");
        cordis_ctx_free(root);
    }

    /* 5. take no injected config for own provisions */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_inject_entry_t inject[1];
        own_provision_state_t state;
        cordis_fiber_t *fiber = NULL;

        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server;
        comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        memset(&state, 0, sizeof(state));
        inject[0].name = "foo";
        inject[0].config = cordis_string("a=1");
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_probe_own, &state, "outer", cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(state.probes[0].rc);
        CHECK_STR(state.probes[0].buf.text, "a=1");
        CHECK_RC(state.probes[1].rc);
        CHECK_INT(state.probes[1].count_seen, 0);
        CHECK_RC(state.probes[2].rc);
        CHECK_STR(state.probes[2].buf.text, "b=2");
        CHECK_INT(state.probes[2].count_seen, 1);
        cordis_ctx_free(root);
    }

    /* 6. take injected config from the def site */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t foo_comp;
        cordis_inject_entry_t inject[1];
        probe_state_t bar;
        cordis_ctx_t *use_ctx;
        cordis_fiber_t *fiber = NULL;

        memset(&foo_comp, 0, sizeof(foo_comp));
        foo_comp.name = "foo";
        foo_comp.apply = apply_server;
        foo_comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &foo_comp, cordis_null(), NULL));
        memset(&bar, 0, sizeof(bar));
        inject[0].name = "foo";
        inject[0].config = cordis_string("a=2");
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_probe_self, &bar, "bar", cordis_null(), &fiber));
        CHECK(bar.ctx != NULL);
        /* bar.config() reads through its own definition-site context */
        bar.buf.count = -1;
        bar.buf.text[0] = '\0';
        bar.rc = cordis_ctx_resolve_intercept_ex(cordis_ctx_intercept(root, "foo", cordis_string("b=1")), bar.ctx,
            "foo", merge_join, &bar.buf, &bar.last);
        CHECK_RC(bar.rc);
        CHECK_STR(bar.buf.text, "a=2|b=1");
        CHECK_INT(bar.buf.count, 2);
        use_ctx = NULL;
        (void)use_ctx;
        cordis_ctx_free(root);
    }

    /* 7. custom merge sees inject, outer, inner in order */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_ctx_t *outer;
        cordis_inject_entry_t inject[1];
        probe_state_t probe;
        cordis_fiber_t *fiber = NULL;

        memset(&comp, 0, sizeof(comp));
        comp.name = "foo";
        comp.apply = apply_server;
        comp.userdata = (void *)"foo";
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), NULL));
        outer = cordis_ctx_intercept(root, "foo", cordis_string("tags=outer"));
        memset(&probe, 0, sizeof(probe));
        probe.mode = 1;
        probe.inner_config = "tags=inner";
        inject[0].name = "foo";
        inject[0].config = cordis_string("tags=inject");
        CHECK_RC(cordis_ctx_inject(outer, inject, 1, apply_probe_self, &probe, "consumer", cordis_null(), &fiber));
        CHECK_RC(probe.rc);
        CHECK_INT(probe.count_seen, 3);
        CHECK_STR(probe.buf.text, "tags=inject|tags=outer|tags=inner");
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Component registry queries (component.spec.ts ctx[Context.components])      */
/* ------------------------------------------------------------------------- */

typedef struct nested_state {
    cordis_component_t child;
    cordis_fiber_t *child_fiber;
} nested_state_t;

static int apply_nested_parent(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    nested_state_t *state = (nested_state_t *)userdata;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    if (cordis_ctx_use(ctx, &state->child, cordis_null(), &state->child_fiber) != CORDIS_OK) {
        return cordis_ctx_fail(ctx, "nested use failed");
    }
    return 0;
}

static void test_registry_queries(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_component_t a, b, c;
    nested_state_t nested;
    cordis_fiber_t *fa1 = NULL, *fa2 = NULL, *fn = NULL, *fb = NULL;
    cordis_runtime_t *ra, *rb, *rc_runtime;

    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    memset(&c, 0, sizeof(c));
    memset(&nested, 0, sizeof(nested));
    a.name = "A"; a.apply = apply_noop_component; a.userdata = (void *)"A";
    b.name = "B"; b.apply = apply_noop_component; b.userdata = (void *)"B";
    c.name = "C"; c.apply = apply_noop_component; c.userdata = (void *)"C";
    nested.child = c;

    CHECK_INT(cordis_registry_count(root), 0);
    CHECK(!cordis_registry_has(root, &a));
    CHECK(cordis_registry_get(root, &a) == NULL);
    CHECK(cordis_registry_at(root, 0) == NULL);

    CHECK_RC(cordis_ctx_use(root, &a, cordis_null(), &fa1));
    CHECK_RC(cordis_ctx_use(root, &a, cordis_null(), &fa2));
    ra = cordis_registry_get(root, &a);
    CHECK(ra != NULL);
    CHECK(cordis_registry_has(root, &a));
    CHECK(!cordis_registry_has(root, &b));
    CHECK_INT(cordis_registry_count(root), 1);
    CHECK_STR(cordis_runtime_name(ra), "A");
    CHECK_INT(cordis_runtime_fiber_count(ra), 2);
    CHECK(cordis_runtime_fiber(ra, 0) == fa1);
    CHECK(cordis_runtime_fiber(ra, 1) == fa2);
    CHECK(cordis_runtime_fiber(ra, 2) == NULL);
    CHECK(cordis_fiber_runtime(fa1) == ra);
    CHECK(cordis_registry_at(root, 0) == ra);
    CHECK(cordis_registry_at(root, 1) == NULL);

    CHECK_RC(cordis_ctx_use(root, &b, cordis_null(), &fb));
    CHECK_INT(cordis_registry_count(root), 2);
    rb = cordis_registry_at(root, 1);
    CHECK(rb != NULL);
    CHECK_STR(cordis_runtime_name(rb), "B");
    CHECK(cordis_runtime_fiber(rb, 0) == fb);

    /* nested components register while loaded and unregister on disposal */
    {
        cordis_component_t parent;
        memset(&parent, 0, sizeof(parent));
        parent.name = "Parent";
        parent.apply = apply_nested_parent;
        parent.userdata = &nested;
        CHECK_RC(cordis_ctx_use(root, &parent, cordis_null(), &fn));
        CHECK_INT(cordis_registry_count(root), 4); /* A, B, Parent, C */
        rc_runtime = cordis_registry_get(root, &c);
        CHECK(rc_runtime != NULL);
        CHECK_INT(cordis_runtime_fiber_count(rc_runtime), 1);
        CHECK(nested.child_fiber != NULL);
        CHECK(cordis_runtime_fiber(rc_runtime, 0) == nested.child_fiber);

        CHECK_RC(cordis_fiber_dispose(nested.child_fiber));
        CHECK(!cordis_registry_has(root, &c));
        CHECK_INT(cordis_registry_count(root), 3);
        CHECK_RC(cordis_fiber_dispose(nested.child_fiber)); /* subsequent dispose is a no-op */
        CHECK_INT(cordis_registry_count(root), 3);
    }

    /* disposing a fiber of a multi-fiber runtime keeps the runtime until the last one goes */
    CHECK_RC(cordis_fiber_dispose(fa1));
    CHECK(cordis_registry_has(root, &a));
    CHECK_INT(cordis_runtime_fiber_count(ra), 1);
    CHECK(cordis_runtime_fiber(ra, 0) == fa2);
    CHECK_RC(cordis_fiber_dispose(fa2));
    CHECK(!cordis_registry_has(root, &a));
    CHECK_INT(cordis_registry_count(root), 2); /* B and Parent */
    CHECK(cordis_registry_at(root, 0) == rb);

    /* invalid arguments are rejected quietly */
    CHECK(cordis_registry_get(NULL, &a) == NULL);
    CHECK(cordis_registry_get(root, NULL) == NULL);
    CHECK(cordis_registry_at(NULL, 0) == NULL);
    CHECK(!cordis_registry_has(NULL, &a));
    CHECK_INT(cordis_registry_count(NULL), 0);
    CHECK(cordis_runtime_name(NULL) == NULL);
    CHECK_INT(cordis_runtime_fiber_count(NULL), 0);
    CHECK(cordis_runtime_fiber(NULL, 0) == NULL);

    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Service registry get/set cascade (reflect.ts handler traps)                */
/* ------------------------------------------------------------------------- */

typedef struct get_hook_state {
    int calls;
    int mode;
    cordis_ctx_t *last_ctx;
    char last_name[32];
} get_hook_state_t;

static cordis_value_t on_internal_get(cordis_event_t *ev, void *userdata) {
    get_hook_state_t *state = (get_hook_state_t *)userdata;
    cordis_value_t ctxarg = cordis_event_arg(ev, 0);
    cordis_value_t namearg = cordis_event_arg(ev, 1);
    state->calls++;
    state->last_ctx = ctxarg.type == CORDIS_PTR ? (cordis_ctx_t *)ctxarg.as.p : NULL;
    if (namearg.type == CORDIS_STRING && namearg.as.s) {
        strncpy(state->last_name, namearg.as.s, sizeof(state->last_name) - 1);
        state->last_name[sizeof(state->last_name) - 1] = '\0';
    }
    switch (state->mode) {
        case 1:
            return cordis_int(777);
        case 2: {
            cordis_value_t inner = cordis_event_next(ev);
            return cordis_int(inner.type == CORDIS_INT ? inner.as.i + 1 : -1);
        }
        case 3:
            cordis_event_fail(ev, "get failed");
            return cordis_null();
        default:
            return cordis_event_next(ev);
    }
}

typedef struct set_hook_state {
    int calls;
    int mode;
    cordis_ctx_t *last_ctx;
    char last_name[32];
    int last_value;
} set_hook_state_t;

static cordis_value_t on_internal_set(cordis_event_t *ev, void *userdata) {
    set_hook_state_t *state = (set_hook_state_t *)userdata;
    cordis_value_t ctxarg = cordis_event_arg(ev, 0);
    cordis_value_t namearg = cordis_event_arg(ev, 1);
    cordis_value_t valarg = cordis_event_arg(ev, 2);
    state->calls++;
    state->last_ctx = ctxarg.type == CORDIS_PTR ? (cordis_ctx_t *)ctxarg.as.p : NULL;
    if (namearg.type == CORDIS_STRING && namearg.as.s) {
        strncpy(state->last_name, namearg.as.s, sizeof(state->last_name) - 1);
        state->last_name[sizeof(state->last_name) - 1] = '\0';
    }
    state->last_value = valarg.type == CORDIS_INT ? (int)valarg.as.i : -1;
    switch (state->mode) {
        case 1:
            return cordis_bool(1);
        case 2:
            return cordis_bool(0);
        case 3:
            cordis_event_fail(ev, "set failed");
            return cordis_null();
        default:
            return cordis_event_next(ev);
    }
}

typedef struct gs_state {
    cordis_ctx_t *provider_ctx;
    cordis_ctx_t *consumer_ctx;
    int getter_calls;
    int setter_calls;
    int setter_value;
} gs_state_t;

static int apply_gs_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    gs_state_t *state = (gs_state_t *)userdata;
    int rc;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    state->provider_ctx = ctx;
    rc = cordis_ctx_provide(ctx, "gs", cordis_int(10), NULL, NULL, NULL);
    return rc == CORDIS_OK ? 0 : rc;
}

static int apply_gs_consumer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    gs_state_t *state = (gs_state_t *)userdata;
    (void)config;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    state->consumer_ctx = ctx;
    return 0;
}

static int gs_acc_get(cordis_ctx_t *ctx, cordis_value_t *out_value, void *userdata) {
    gs_state_t *state = (gs_state_t *)userdata;
    (void)ctx;
    state->getter_calls++;
    *out_value = cordis_int(123);
    return 0;
}

static int gs_acc_set(cordis_ctx_t *ctx, cordis_value_t value, void *userdata) {
    gs_state_t *state = (gs_state_t *)userdata;
    (void)ctx;
    state->setter_calls++;
    state->setter_value = value.type == CORDIS_INT ? (int)value.as.i : -1;
    return 0;
}

static void test_get_set_cascade(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    gs_state_t state;
    cordis_component_t provider, consumer;
    cordis_inject_entry_t consumer_inject[1];
    get_hook_state_t get_hook;
    set_hook_state_t set_hook;
    cordis_disposer_t d_get, d_set, d_acc;
    cordis_fiber_t *provider_fiber = NULL, *consumer_fiber = NULL;
    cordis_value_t v;
    cordis_ctx_t *ext;
    cordis_prop_t own_prop;

    memset(&state, 0, sizeof(state));
    memset(&get_hook, 0, sizeof(get_hook));
    memset(&set_hook, 0, sizeof(set_hook));
    memset(&provider, 0, sizeof(provider));
    memset(&consumer, 0, sizeof(consumer));
    provider.name = "gs-provider";
    provider.apply = apply_gs_provider;
    provider.userdata = &state;
    consumer.name = "gs-consumer";
    consumer.apply = apply_gs_consumer;
    consumer.userdata = &state;
    consumer_inject[0].name = "gs";
    consumer_inject[0].config = cordis_null();
    consumer.inject = consumer_inject;
    consumer.inject_count = 1;

    CHECK_RC(cordis_ctx_use(root, &provider, cordis_null(), &provider_fiber));
    CHECK_RC(cordis_ctx_use(root, &consumer, cordis_null(), &consumer_fiber));
    CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_state(consumer_fiber), CORDIS_FIBER_ACTIVE);
    CHECK(state.provider_ctx != NULL);
    CHECK(state.consumer_ctx != NULL);
    CHECK(state.provider_ctx != state.consumer_ctx);

    /* register the get/set hooks through the deprecated internal/* names */
    CHECK_RC(cordis_ctx_on(state.consumer_ctx, "internal/get", on_internal_get, &get_hook, NULL, &d_get));
    CHECK(fiber_has_effect_label(consumer_fiber, "ctx[Context.services].on(\"get\")"));
    CHECK_RC(cordis_ctx_on(state.provider_ctx, "internal/set", on_internal_set, &set_hook, NULL, &d_set));
    CHECK(fiber_has_effect_label(provider_fiber, "ctx[Context.services].on(\"set\")"));

    /* get: pass-through */
    get_hook.mode = 0;
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "gs", &v));
    CHECK_INT(v.type, CORDIS_INT);
    CHECK_INT(v.as.i, 10);
    CHECK_INT(get_hook.calls, 1);
    CHECK(get_hook.last_ctx == state.consumer_ctx);
    CHECK_STR(get_hook.last_name, "gs");

    /* get: short-circuit without next() */
    get_hook.mode = 1;
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "gs", &v));
    CHECK_INT(v.as.i, 777);
    CHECK_INT(get_hook.calls, 2);
    /* get: wrap next() */
    get_hook.mode = 2;
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "gs", &v));
    CHECK_INT(v.as.i, 11);
    CHECK_INT(get_hook.calls, 3);

    /* unchecked get bypasses the cascade */
    CHECK_RC(cordis_ctx_get_unchecked(state.consumer_ctx, "gs", &v));
    CHECK_INT(v.as.i, 10);
    CHECK_INT(get_hook.calls, 3);
    /* root context (no runtime) bypasses the cascade */
    CHECK_RC(cordis_ctx_get(root, "gs", &v));
    CHECK_INT(v.as.i, 10);
    CHECK_INT(get_hook.calls, 3);
    /* own properties bypass the cascade */
    own_prop.name = "gs";
    own_prop.value = cordis_int(55);
    ext = cordis_ctx_extend(state.consumer_ctx, &own_prop, 1);
    CHECK(ext != NULL);
    CHECK_RC(cordis_ctx_get(ext, "gs", &v));
    CHECK_INT(v.as.i, 55);
    CHECK_INT(get_hook.calls, 3);
    /* accessors bypass the cascade */
    CHECK_RC(cordis_ctx_accessor(root, "acc", gs_acc_get, gs_acc_set, &state, &d_acc));
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "acc", &v));
    CHECK_INT(v.as.i, 123);
    CHECK_INT(state.getter_calls, 1);
    CHECK_INT(get_hook.calls, 3);

    /* get listener failure aborts the access */
    get_hook.mode = 3;
    CHECK_INT(cordis_ctx_get(state.consumer_ctx, "gs", &v), CORDIS_ERR_EVENT);
    CHECK_STR(cordis_ctx_error(root), "get failed");
    CHECK_INT(get_hook.calls, 4);
    /* undeclared properties also enter the get cascade (terminal rejects them) */
    get_hook.mode = 0;
    CHECK_INT(cordis_ctx_get(state.consumer_ctx, "nope", &v), CORDIS_ERR_ACCESS);
    CHECK_STR(cordis_ctx_error(root), "cannot get property \"nope\" without inject");
    CHECK_INT(get_hook.calls, 5);
    CHECK_STR(get_hook.last_name, "nope");
    get_hook.mode = 1;
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "nope", &v));
    CHECK_INT(v.as.i, 777);
    CHECK_INT(get_hook.calls, 6);
    get_hook.mode = 0;

    /* set: pass-through updates the provided value */
    CHECK_RC(cordis_ctx_set(state.provider_ctx, "gs", cordis_int(20)));
    CHECK_INT(set_hook.calls, 1);
    CHECK(set_hook.last_ctx == state.provider_ctx);
    CHECK_STR(set_hook.last_name, "gs");
    CHECK_INT(set_hook.last_value, 20);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);
    /* set: short-circuit true keeps the value */
    set_hook.mode = 1;
    CHECK_RC(cordis_ctx_set(state.provider_ctx, "gs", cordis_int(30)));
    CHECK_INT(set_hook.calls, 2);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);
    /* set: short-circuit false rejects the assignment */
    set_hook.mode = 2;
    CHECK_INT(cordis_ctx_set(state.provider_ctx, "gs", cordis_int(40)), CORDIS_ERR_ACCESS);
    CHECK_STR(cordis_ctx_error(root), "cannot set property \"gs\"");
    CHECK_INT(set_hook.calls, 3);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);

    /* set: terminal failure (another fiber's access) propagates with its message */
    set_hook.mode = 0;
    CHECK_INT(cordis_ctx_set(state.consumer_ctx, "gs", cordis_int(99)), CORDIS_ERR_ACCESS);
    CHECK_STR(cordis_ctx_error(root), "cannot set property \"gs\" in multiple fibers");
    CHECK_INT(set_hook.calls, 4);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);
    /* root context does not enter the set cascade */
    CHECK_INT(cordis_ctx_set(root, "gs", cordis_int(50)), CORDIS_ERR_ACCESS);
    CHECK_STR(cordis_ctx_error(root), "cannot set property \"gs\" in multiple fibers");
    CHECK_INT(set_hook.calls, 4);
    /* accessors and undeclared properties do not enter the set cascade */
    CHECK_RC(cordis_ctx_set(state.consumer_ctx, "acc", cordis_int(44)));
    CHECK_INT(state.setter_calls, 1);
    CHECK_INT(state.setter_value, 44);
    CHECK_INT(set_hook.calls, 4);
    CHECK_INT(cordis_ctx_set(state.consumer_ctx, "nope", cordis_int(1)), CORDIS_ERR_ACCESS);
    CHECK_STR(cordis_ctx_error(root), "cannot set property \"nope\" without provide");
    CHECK_INT(set_hook.calls, 4);
    /* own properties bypass the set cascade */
    CHECK_RC(cordis_ctx_set(ext, "gs", cordis_int(88)));
    CHECK_INT(set_hook.calls, 4);
    CHECK_RC(cordis_ctx_get(ext, "gs", &v));
    CHECK_INT(v.as.i, 88);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);

    /* set listener failure aborts the assignment */
    set_hook.mode = 3;
    CHECK_INT(cordis_ctx_set(state.provider_ctx, "gs", cordis_int(60)), CORDIS_ERR_EVENT);
    CHECK_STR(cordis_ctx_error(root), "set failed");
    CHECK_INT(set_hook.calls, 5);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 20);

    /* disposing the set hook restores the plain path */
    set_hook.mode = 0;
    CHECK_RC(cordis_effect_dispose(&d_set));
    CHECK_RC(cordis_ctx_set(state.provider_ctx, "gs", cordis_int(70)));
    CHECK_INT(set_hook.calls, 5);
    CHECK_RC(cordis_ctx_get_unchecked(state.provider_ctx, "gs", &v));
    CHECK_INT(v.as.i, 70);
    CHECK_RC(cordis_effect_dispose(&d_get));
    CHECK_RC(cordis_ctx_get(state.consumer_ctx, "gs", &v));
    CHECK_INT(v.as.i, 70);
    CHECK_INT(get_hook.calls, 6);

    CHECK_RC(cordis_effect_dispose(&d_acc));
    cordis_ctx_free(root);
}

/* ------------------------------------------------------------------------- */
/* Effects: labels, enumeration, leak                                         */
/* ------------------------------------------------------------------------- */

static int setup_noop_effect(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    (void)ctx; (void)effect; (void)userdata;
    return 0;
}

static int apply_two_effects(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    (void)config; (void)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    if (cordis_ctx_on(ctx, "in-comp", listener_noop, NULL, NULL, NULL) != CORDIS_OK) {
        return cordis_ctx_fail(ctx, "on failed");
    }
    if (cordis_effect(ctx, setup_noop_effect, NULL, "custom-effect", NULL) != CORDIS_OK) {
        return cordis_ctx_fail(ctx, "effect failed");
    }
    return 0;
}

static void test_effects_and_leak(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_component_t comp;
    cordis_fiber_t *fiber = NULL;
    cordis_ctx_t *consumer;
    int calls = 0;
    cordis_disposer_t d;

    memset(&comp, 0, sizeof(comp));
    comp.name = "duo";
    comp.apply = apply_two_effects;
    CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
    CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
    CHECK_INT(cordis_fiber_effect_count(fiber), 2);
    CHECK(fiber_has_effect_label(fiber, "ctx.on(\"in-comp\")"));
    CHECK(fiber_has_effect_label(fiber, "custom-effect"));
    CHECK(cordis_effect_label(cordis_fiber_effect(fiber, 0)) != NULL);
    CHECK(cordis_fiber_effect(fiber, 2) == NULL);
    CHECK(cordis_effect_label(NULL) == NULL);
    CHECK_INT(cordis_fiber_effect_count(NULL), 0);

    /* root fiber getEffects reflects the ctx.use() effect of the child */
    CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), 1);
    CHECK(fiber_has_effect_label(cordis_ctx_fiber(root), "ctx.use()"));
    /* fiber identity is kept when disposing children through the root */
    {
        uint64_t id = cordis_fiber_id(fiber);
        CHECK_RC(cordis_ctx_dispose(root));
        CHECK_INT(cordis_fiber_id(fiber), id);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_DISPOSED);
        CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), 0);
        CHECK_INT(cordis_fiber_effect_count(fiber), 0);
        CHECK_INT(cordis_fiber_id(cordis_ctx_fiber(root)), 0);
        CHECK_INT(cordis_fiber_state(cordis_ctx_fiber(root)), CORDIS_FIBER_ACTIVE);
    }

    /* leak detaches an effect from automatic disposal */
    consumer = cordis_ctx_extend(root, NULL, 0);
    CHECK(consumer != NULL);
    CHECK_RC(cordis_ctx_on(consumer, "leak-ev", listener_count_int, &calls, NULL, &d));
    CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), 1);
    CHECK_RC(cordis_effect_leak(cordis_ctx_fiber(root), &d));
    CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), 0);
    CHECK_INT(cordis_effect_leak(cordis_ctx_fiber(root), &d), CORDIS_ERR_NOT_FOUND);
    CHECK_INT(cordis_effect_leak(NULL, &d), CORDIS_ERR_INVALID);
    CHECK_INT(cordis_effect_leak(cordis_ctx_fiber(root), NULL), CORDIS_ERR_INVALID);

    CHECK_RC(cordis_ctx_dispose(root));
    CHECK_RC(cordis_ctx_emit(root, "leak-ev", NULL, 0));
    CHECK_INT(calls, 1);
    CHECK_RC(cordis_effect_dispose(&d));
    CHECK_RC(cordis_ctx_emit(root, "leak-ev", NULL, 0));
    CHECK_INT(calls, 1);

    cordis_ctx_free(root);
}

int main(void) {
    test_events_snapshot_prepend_once();
    test_events_cascade_edges();
    test_effect_labels();
    test_internal_forwarding();
    test_intercept_equivalence();
    test_registry_queries();
    test_get_set_cascade();
    test_effects_and_leak();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
