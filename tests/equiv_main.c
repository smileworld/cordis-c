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

/* ------------------------------------------------------------------------- */
/* Events, second batch: prepend order, once disposal, bail, emit, names     */
/* ------------------------------------------------------------------------- */

typedef struct bail_listener_state {
    int calls;
    cordis_value_t ret;
    bool fail;
} bail_listener_state_t;

static cordis_value_t listener_bail_ret(cordis_event_t *ev, void *userdata) {
    bail_listener_state_t *state = (bail_listener_state_t *)userdata;
    state->calls++;
    if (state->fail) {
        cordis_event_fail(ev, "message");
        return cordis_null();
    }
    return state->ret;
}

typedef struct fail_msg_state {
    int calls;
    const char *message;
} fail_msg_state_t;

static cordis_value_t listener_fail_msg(cordis_event_t *ev, void *userdata) {
    fail_msg_state_t *state = (fail_msg_state_t *)userdata;
    state->calls++;
    cordis_event_fail(ev, state->message);
    return cordis_null();
}

static cordis_value_t listener_id4(cordis_event_t *ev, void *userdata) {
    list_state_t *state = (list_state_t *)userdata;
    (void)ev;
    list_add(state, 4);
    return cordis_null();
}

typedef struct cascade_chain_state {
    int calls;
    bool passthrough;
    int log_id;
    list_state_t *log;
} cascade_chain_state_t;

static cordis_value_t listener_cascade_chain(cordis_event_t *ev, void *userdata) {
    cascade_chain_state_t *state = (cascade_chain_state_t *)userdata;
    cordis_value_t value = cordis_event_arg(ev, 0);
    state->calls++;
    if (state->log) list_add(state->log, state->log_id);
    if (!state->passthrough) return value;
    return cordis_int(value.as.i + cordis_event_next(ev).as.i);
}

typedef struct cascade_terminal_log {
    int calls;
    list_state_t *log;
} cascade_terminal_log_t;

static cordis_value_t cascade_terminal_logged(const cordis_value_t *args, size_t argc, void *userdata) {
    cascade_terminal_log_t *term = (cascade_terminal_log_t *)userdata;
    (void)args; (void)argc;
    term->calls++;
    if (term->log) list_add(term->log, 99);
    return cordis_int(2);
}

static void test_events_equiv2(void) {
    /* 1. prepend order: a, prepend b, c, prepend d -> d, b, a, c; dispose b -> d, a, c */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        list_state_t order;
        cordis_disposer_t da = {0}, db = {0}, dc = {0}, dd = {0};
        cordis_event_options_t front = { true, false, NULL };
        memset(&order, 0, sizeof(order));
        CHECK_RC(cordis_ctx_on(root, "order-ev", listener_id1, &order, NULL, &da));
        CHECK_RC(cordis_ctx_on(root, "order-ev", listener_id2, &order, &front, &db));
        CHECK_RC(cordis_ctx_on(root, "order-ev", listener_id3, &order, NULL, &dc));
        CHECK_RC(cordis_ctx_on(root, "order-ev", listener_id4, &order, &front, &dd));
        CHECK_RC(cordis_ctx_emit(root, "order-ev", NULL, 0));
        CHECK_INT(order.count, 4);
        CHECK_INT(order.values[0], 4);
        CHECK_INT(order.values[1], 2);
        CHECK_INT(order.values[2], 1);
        CHECK_INT(order.values[3], 3);
        order.count = 0;
        CHECK_RC(cordis_effect_dispose(&db));
        CHECK_RC(cordis_ctx_emit(root, "order-ev", NULL, 0));
        CHECK_INT(order.count, 3);
        CHECK_INT(order.values[0], 4);
        CHECK_INT(order.values[1], 1);
        CHECK_INT(order.values[2], 3);
        order.count = 0;
        CHECK_RC(cordis_effect_dispose(&da));
        CHECK_RC(cordis_effect_dispose(&dc));
        CHECK_RC(cordis_effect_dispose(&dd));
        /* empty buckets do not leave stale hooks behind */
        CHECK_RC(cordis_ctx_emit(root, "order-ev", NULL, 0));
        CHECK_INT(order.count, 0);
        cordis_ctx_free(root);
    }

    /* 2. once(): fires once, disposing before dispatch prevents the call, repeated dispose is a no-op */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        int calls = 0;
        cordis_disposer_t d = {0}, d2 = {0};
        CHECK_RC(cordis_ctx_once(root, "once-d", listener_count_int, &calls, NULL, &d));
        CHECK_RC(cordis_ctx_emit(root, "once-d", NULL, 0));
        CHECK_INT(calls, 1);
        CHECK_RC(cordis_ctx_emit(root, "once-d", NULL, 0));
        CHECK_INT(calls, 1);
        CHECK_RC(cordis_effect_dispose(&d));
        CHECK_RC(cordis_effect_dispose(&d));
        CHECK_RC(cordis_ctx_emit(root, "once-d", NULL, 0));
        CHECK_INT(calls, 1);
        CHECK_RC(cordis_ctx_once(root, "once-d2", listener_count_int, &calls, NULL, &d2));
        CHECK_RC(cordis_effect_dispose(&d2));
        CHECK_RC(cordis_ctx_emit(root, "once-d2", NULL, 0));
        CHECK_INT(calls, 1);
        cordis_ctx_free(root);
    }

    /* 3. bail(): null does not short-circuit, false does, listener failure ends the dispatch */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        bail_listener_state_t first, second;
        cordis_disposer_t d1 = {0}, d2 = {0};
        cordis_value_t out;
        memset(&first, 0, sizeof(first));
        memset(&second, 0, sizeof(second));
        first.ret = cordis_null();
        second.ret = cordis_string("last");
        CHECK_RC(cordis_ctx_on(root, "bail-ev", listener_bail_ret, &first, NULL, &d1));
        CHECK_RC(cordis_ctx_on(root, "bail-ev", listener_bail_ret, &second, NULL, &d2));
        CHECK_RC(cordis_ctx_bail(root, "bail-ev", NULL, 0, &out));
        CHECK_INT(first.calls, 1);
        CHECK_INT(second.calls, 1);
        CHECK(out.type == CORDIS_STRING);
        CHECK_STR(out.as.s, "last");
        first.ret = cordis_bool(false);
        CHECK_RC(cordis_ctx_bail(root, "bail-ev", NULL, 0, &out));
        CHECK(out.type == CORDIS_BOOL);
        CHECK_INT(out.as.b, 0);
        CHECK_INT(first.calls, 2);
        CHECK_INT(second.calls, 1);
        first.fail = true;
        CHECK_INT(cordis_ctx_bail(root, "bail-ev", NULL, 0, &out), CORDIS_ERR_EVENT);
        CHECK_STR(cordis_ctx_error(root), "listener of event \"bail-ev\" failed: message");
        CHECK_INT(first.calls, 3);
        CHECK_INT(second.calls, 1);
        cordis_ctx_free(root);
    }

    /* 4. emit(): all listeners run and synchronous errors are aggregated */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fail_msg_state_t foo, bar;
        int normal = 0;
        cordis_value_t arg = cordis_int(1);
        memset(&foo, 0, sizeof(foo));
        memset(&bar, 0, sizeof(bar));
        foo.message = "foo";
        bar.message = "bar";
        CHECK_RC(cordis_ctx_on(root, "custom-event", listener_fail_msg, &foo, NULL, NULL));
        CHECK_RC(cordis_ctx_on(root, "custom-event", listener_count_int, &normal, NULL, NULL));
        CHECK_RC(cordis_ctx_on(root, "custom-event", listener_fail_msg, &bar, NULL, NULL));
        CHECK_INT(cordis_ctx_emit(root, "custom-event", &arg, 1), CORDIS_ERR_EVENT);
        CHECK_STR(cordis_ctx_error(root), "one or more listeners of event \"custom-event\" failed");
        CHECK_INT(foo.calls, 1);
        CHECK_INT(normal, 1);
        CHECK_INT(bar.calls, 1);
        cordis_ctx_free(root);
    }

    /* 5. prototype-like names are ordinary events */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        static const char *const names[3] = { "__proto__", "toString", "constructor" };
        size_t i;
        CHECK_RC(cordis_ctx_emit(root, "toString", NULL, 0));
        for (i = 0; i < 3; i++) {
            int calls = 0;
            cordis_disposer_t d = {0};
            CHECK_RC(cordis_ctx_on(root, names[i], listener_count_int, &calls, NULL, &d));
            CHECK_RC(cordis_ctx_emit(root, names[i], NULL, 0));
            CHECK_INT(calls, 1);
            CHECK_RC(cordis_effect_dispose(&d));
            CHECK_RC(cordis_ctx_emit(root, names[i], NULL, 0));
            CHECK_INT(calls, 1);
        }
        cordis_ctx_free(root);
    }

    /* 6. listeners of a fiber that is not live are rejected without side effects */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *pending = NULL;
        cordis_ctx_t *pctx;
        size_t before;
        inject[0].name = "never-provided-ev";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_noop_component, NULL, "pending-ev", cordis_null(), &pending));
        CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_PENDING);
        before = cordis_fiber_effect_count(cordis_ctx_fiber(root));
        CHECK_INT(before, 1); /* the child fiber itself is an effect of the parent */
        pctx = cordis_fiber_ctx(pending);
        CHECK_INT(cordis_ctx_on(pctx, "x", listener_noop, NULL, NULL, NULL), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(cordis_ctx_once(pctx, "x", listener_noop, NULL, NULL, NULL), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), (int)before);
        CHECK_RC(cordis_fiber_dispose(pending));
        CHECK_INT(cordis_ctx_on(pctx, "x", listener_noop, NULL, NULL, NULL), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), 0);
        cordis_ctx_free(root);
    }

    /* 7. cascade(): listener that skips next() short-circuits; no listeners -> terminal alone */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cascade_chain_state_t s1, s2, s3, s4;
        cascade_terminal_log_t term;
        list_state_t log;
        cordis_disposer_t d1 = {0}, d2 = {0}, d3 = {0}, d4 = {0};
        cordis_value_t arg = cordis_int(1), out;
        memset(&s1, 0, sizeof(s1));
        memset(&s2, 0, sizeof(s2));
        memset(&s3, 0, sizeof(s3));
        memset(&s4, 0, sizeof(s4));
        memset(&log, 0, sizeof(log));
        memset(&term, 0, sizeof(term));
        term.log = &log;
        s1.passthrough = true; s1.log = &log; s1.log_id = 1;
        s2.passthrough = true; s2.log = &log; s2.log_id = 2;
        s3.passthrough = false; s3.log = &log; s3.log_id = 3;
        s4.passthrough = true; s4.log = &log; s4.log_id = 4;
        CHECK_RC(cordis_ctx_on(root, "test/cascade", listener_cascade_chain, &s1, NULL, &d1));
        CHECK_RC(cordis_ctx_on(root, "test/cascade", listener_cascade_chain, &s2, NULL, &d2));
        CHECK_RC(cordis_ctx_cascade(root, "test/cascade", &arg, 1, cascade_terminal_logged, &term, &out));
        CHECK_INT(out.as.i, 4);
        CHECK_INT(s1.calls, 1);
        CHECK_INT(s2.calls, 1);
        CHECK_INT(term.calls, 1);
        CHECK_INT(log.count, 3);
        CHECK_INT(log.values[0], 1);
        CHECK_INT(log.values[1], 2);
        CHECK_INT(log.values[2], 99);
        log.count = 0;
        CHECK_RC(cordis_ctx_on(root, "test/cascade", listener_cascade_chain, &s3, NULL, &d3));
        CHECK_RC(cordis_ctx_on(root, "test/cascade", listener_cascade_chain, &s4, NULL, &d4));
        CHECK_RC(cordis_ctx_cascade(root, "test/cascade", &arg, 1, cascade_terminal_logged, &term, &out));
        CHECK_INT(out.as.i, 3);
        CHECK_INT(s1.calls, 2);
        CHECK_INT(s2.calls, 2);
        CHECK_INT(s3.calls, 1);
        CHECK_INT(s4.calls, 0);
        CHECK_INT(term.calls, 1);
        CHECK_INT(log.count, 3);
        CHECK_INT(log.values[0], 1);
        CHECK_INT(log.values[1], 2);
        CHECK_INT(log.values[2], 3);
        out = cordis_null();
        CHECK_RC(cordis_ctx_cascade(root, "test/cascade-none", &arg, 1, cascade_terminal_logged, &term, &out));
        CHECK_INT(out.as.i, 2);
        CHECK_INT(term.calls, 2);
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Fiber: dispose / restart / lifecycle / registration / leak / task         */
/* ------------------------------------------------------------------------- */

typedef struct fl_state {
    int applies;
    int cleanups;
    const char *cleanup_msg;
    cordis_fiber_t *fiber;
    bool signal_in_cleanup;
    bool signal_seen;
} fl_state_t;

static const char *fl_cleanup(void *data) {
    fl_state_t *state = (fl_state_t *)data;
    state->cleanups++;
    if (state->fiber) {
        state->signal_in_cleanup = cordis_fiber_signal(state->fiber);
        state->signal_seen = true;
    }
    return state->cleanup_msg;
}

static int apply_fl(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    fl_state_t *state = (fl_state_t *)userdata;
    (void)ctx; (void)config;
    state->applies++;
    out_cleanup->fn = fl_cleanup;
    out_cleanup->data = state;
    return 0;
}

typedef struct fl_fail_state {
    int applies;
    bool fail;
    int cleanups;
} fl_fail_state_t;

static const char *fl_fail_cleanup(void *data) {
    ((fl_fail_state_t *)data)->cleanups++;
    return NULL;
}

static int apply_fl_fail(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    fl_fail_state_t *state = (fl_fail_state_t *)userdata;
    (void)config;
    state->applies++;
    if (state->fail) return cordis_ctx_fail(ctx, "boom");
    out_cleanup->fn = fl_fail_cleanup;
    out_cleanup->data = state;
    return 0;
}

typedef struct fl_error_log {
    int count;
    cordis_fiber_t *fiber;
    char message[128];
} fl_error_log_t;

static cordis_value_t on_fl_error(cordis_event_t *ev, void *userdata) {
    fl_error_log_t *log = (fl_error_log_t *)userdata;
    cordis_value_t msg = cordis_event_arg(ev, 1);
    log->count++;
    if (log->count == 1) {
        log->fiber = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
        strncpy(log->message, msg.type == CORDIS_STRING && msg.as.s ? msg.as.s : "", sizeof(log->message) - 1);
        log->message[sizeof(log->message) - 1] = '\0';
    }
    return cordis_null();
}

typedef struct reg_ev {
    char kind[8];
    bool has_comp;
    bool in_runtime;
    char old_name[16];
    int new_state;
} reg_ev_t;

typedef struct reg_ev_log {
    reg_ev_t items[16];
    int count;
    cordis_ctx_t *root;
    const cordis_component_t *component;
    const char *fiber_name;
} reg_ev_log_t;

static bool runtime_contains_fiber(cordis_ctx_t *root, cordis_fiber_t *fiber) {
    size_t r, i, rt_count = cordis_registry_count(root);
    for (r = 0; r < rt_count; r++) {
        cordis_runtime_t *rt = cordis_registry_at(root, r);
        size_t fc = cordis_runtime_fiber_count(rt);
        for (i = 0; i < fc; i++) {
            if (cordis_runtime_fiber(rt, i) == fiber) return true;
        }
    }
    return false;
}

static bool reg_log_accept(reg_ev_log_t *log, cordis_fiber_t *fiber) {
    if (!fiber || log->count >= 16) return false;
    return strcmp(cordis_fiber_name(fiber), log->fiber_name) == 0;
}

static cordis_value_t on_reg_fiber_event(cordis_event_t *ev, void *userdata) {
    reg_ev_log_t *log = (reg_ev_log_t *)userdata;
    cordis_fiber_t *fiber = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    reg_ev_t *item;
    if (!reg_log_accept(log, fiber)) return cordis_null();
    item = &log->items[log->count++];
    memset(item, 0, sizeof(*item));
    strncpy(item->kind, "fiber", sizeof(item->kind) - 1);
    item->has_comp = cordis_registry_has(log->root, log->component);
    item->in_runtime = runtime_contains_fiber(log->root, fiber);
    item->new_state = (int)cordis_fiber_state(fiber);
    return cordis_null();
}

static cordis_value_t on_reg_status_event(cordis_event_t *ev, void *userdata) {
    reg_ev_log_t *log = (reg_ev_log_t *)userdata;
    cordis_fiber_t *fiber = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    cordis_value_t old = cordis_event_arg(ev, 1);
    reg_ev_t *item;
    if (!reg_log_accept(log, fiber)) return cordis_null();
    item = &log->items[log->count++];
    memset(item, 0, sizeof(*item));
    strncpy(item->kind, "status", sizeof(item->kind) - 1);
    item->new_state = (int)cordis_fiber_state(fiber);
    if (old.type == CORDIS_STRING && old.as.s) {
        strncpy(item->old_name, old.as.s, sizeof(item->old_name) - 1);
    }
    return cordis_null();
}

static int fl_task_body(cordis_ctx_t *ctx, void *userdata) {
    (void)ctx;
    (*(int *)userdata)++;
    return 0;
}

static void test_fiber_equiv2(void) {
    /* 1. a cleanup error is reported through registry "error" without failing disposal */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fl_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        fl_error_log_t errors;
        cordis_disposer_t d_err = {0};
        memset(&state, 0, sizeof(state));
        memset(&errors, 0, sizeof(errors));
        state.cleanup_msg = "test";
        memset(&comp, 0, sizeof(comp));
        comp.name = "fl-dispose-error";
        comp.apply = apply_fl;
        comp.userdata = &state;
        CHECK_RC(cordis_registry_on(root, "error", on_fl_error, &errors, NULL, &d_err));
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        state.fiber = fiber;
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_DISPOSED);
        CHECK_INT(state.applies, 1);
        CHECK_INT(state.cleanups, 1);
        CHECK(state.signal_seen);
        CHECK(state.signal_in_cleanup);
        CHECK_INT(errors.count, 1);
        CHECK(errors.fiber == fiber);
        CHECK_STR(errors.message, "test");
        CHECK(cordis_fiber_is_disposed(fiber));
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(state.cleanups, 1);
        CHECK_INT(errors.count, 1);
        cordis_ctx_free(root);
    }

    /* 2. restart reloads an active fiber in place and rejects a disposed one */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fl_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        uint64_t id;
        memset(&state, 0, sizeof(state));
        memset(&comp, 0, sizeof(comp));
        comp.name = "fl-restart";
        comp.apply = apply_fl;
        comp.userdata = &state;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        id = cordis_fiber_id(fiber);
        state.fiber = fiber;
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(state.applies, 2);
        CHECK_INT(state.cleanups, 1);
        CHECK(state.signal_in_cleanup);
        CHECK_INT(cordis_fiber_id(fiber), (long long)id);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_STR(cordis_fiber_name(fiber), "fl-restart");
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_restart(fiber), CORDIS_ERR_DISPOSED);
        CHECK_STR(cordis_ctx_error(root), "fiber is disposed");
        CHECK_INT(state.applies, 2);
        cordis_ctx_free(root);
    }

    /* 3. restart revives a failed fiber, or moves it to PENDING when dependencies are missing */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fl_fail_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&state, 0, sizeof(state));
        state.fail = true;
        memset(&comp, 0, sizeof(comp));
        comp.name = "fl-failed";
        comp.apply = apply_fl_fail;
        comp.userdata = &state;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_STR(cordis_fiber_failure(fiber), "boom");
        CHECK(!cordis_fiber_is_live(fiber));
        CHECK(!cordis_fiber_is_ready(fiber));
        state.fail = false;
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK(cordis_fiber_failure(fiber) == NULL);
        CHECK_INT(state.applies, 2);
        CHECK(cordis_fiber_is_live(fiber));
        CHECK(cordis_fiber_is_ready(fiber));
        cordis_ctx_free(root);
    }
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fl_fail_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        cordis_inject_entry_t inject[1];
        cordis_disposer_t d_dep = {0};
        memset(&state, 0, sizeof(state));
        state.fail = true;
        inject[0].name = "fl_dep";
        inject[0].config = cordis_null();
        memset(&comp, 0, sizeof(comp));
        comp.name = "fl-failed-dep";
        comp.apply = apply_fl_fail;
        comp.userdata = &state;
        comp.inject = inject;
        comp.inject_count = 1;
        CHECK_RC(cordis_ctx_provide1(root, "fl_dep", cordis_int(1), &d_dep));
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_INT(state.applies, 1);
        CHECK_RC(cordis_effect_dispose(&d_dep));
        state.fail = false;
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "fl_dep");
        CHECK_INT(state.applies, 1);
        CHECK(!cordis_fiber_is_live(fiber));
        CHECK(!cordis_fiber_is_ready(fiber));
        CHECK_RC(cordis_ctx_provide1(root, "fl_dep", cordis_int(2), &d_dep));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK(cordis_fiber_missing(fiber) == NULL);
        CHECK_INT(state.applies, 2);
        CHECK(cordis_fiber_is_live(fiber));
        CHECK(cordis_fiber_is_ready(fiber));
        cordis_ctx_free(root);
    }

    /* 4. pending fibers are not live; effect/listener/use/task registration is rejected */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *pending = NULL, *child = NULL;
        cordis_ctx_t *pctx;
        cordis_component_t child_comp;
        int task_calls = 0;
        size_t before;
        inject[0].name = "never-provided-fl";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_noop_component, (void *)"fl-pending", "fl-pending", cordis_null(), &pending));
        CHECK_INT(cordis_fiber_state(pending), CORDIS_FIBER_PENDING);
        before = cordis_fiber_effect_count(cordis_ctx_fiber(root));
        CHECK_INT(before, 1);
        CHECK(!cordis_fiber_is_live(pending));
        CHECK(!cordis_fiber_is_ready(pending));
        pctx = cordis_fiber_ctx(pending);
        CHECK_INT(cordis_effect(pctx, setup_noop_effect, NULL, "x", NULL), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(cordis_ctx_on(pctx, "x", listener_noop, NULL, NULL, NULL), CORDIS_ERR_NOT_LIVE);
        memset(&child_comp, 0, sizeof(child_comp));
        child_comp.name = "fl-child";
        child_comp.apply = apply_noop_component;
        child_comp.userdata = (void *)"fl-child";
        CHECK_INT(cordis_ctx_use(pctx, &child_comp, cordis_null(), &child), CORDIS_ERR_NOT_LIVE);
        CHECK(child == NULL);
        CHECK(!cordis_registry_has(root, &child_comp));
        CHECK_INT(cordis_fiber_effect_count(cordis_ctx_fiber(root)), (int)before);
        CHECK_INT(cordis_fiber_task(pending, fl_task_body, &task_calls), CORDIS_ERR_NOT_LIVE);
        CHECK_STR(cordis_ctx_error(pctx), "fiber is not live");
        CHECK_INT(task_calls, 0);
        /* an active fiber accepts effects and tasks */
        CHECK_RC(cordis_fiber_task(cordis_ctx_fiber(root), fl_task_body, &task_calls));
        CHECK_INT(task_calls, 1);
        cordis_ctx_free(root);
    }

    /* 5. registration event order: membership changes before "fiber", status transitions around them */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        reg_ev_log_t log;
        cordis_disposer_t d_fiber = {0}, d_status = {0};
        memset(&comp, 0, sizeof(comp));
        comp.name = "regorder";
        comp.apply = apply_noop_component;
        comp.userdata = (void *)"regorder";
        memset(&log, 0, sizeof(log));
        log.root = root;
        log.component = &comp;
        log.fiber_name = "regorder";
        CHECK_RC(cordis_registry_on(root, "fiber", on_reg_fiber_event, &log, NULL, &d_fiber));
        CHECK_RC(cordis_registry_on(root, "status", on_reg_status_event, &log, NULL, &d_status));
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(log.count, 6);
        if (log.count == 6) {
            CHECK_STR(log.items[0].kind, "fiber");
            CHECK(log.items[0].has_comp);
            CHECK(log.items[0].in_runtime);
            CHECK_INT(log.items[0].new_state, CORDIS_FIBER_PENDING);
            CHECK_STR(log.items[1].kind, "status");
            CHECK_STR(log.items[1].old_name, "PENDING");
            CHECK_INT(log.items[1].new_state, CORDIS_FIBER_LOADING);
            CHECK_STR(log.items[2].kind, "status");
            CHECK_STR(log.items[2].old_name, "LOADING");
            CHECK_INT(log.items[2].new_state, CORDIS_FIBER_ACTIVE);
            CHECK_STR(log.items[3].kind, "fiber");
            CHECK(!log.items[3].has_comp);
            CHECK(!log.items[3].in_runtime);
            CHECK_INT(log.items[3].new_state, CORDIS_FIBER_ACTIVE);
            CHECK_STR(log.items[4].kind, "status");
            CHECK_STR(log.items[4].old_name, "ACTIVE");
            CHECK_INT(log.items[4].new_state, CORDIS_FIBER_UNLOADING);
            CHECK_STR(log.items[5].kind, "status");
            CHECK_STR(log.items[5].old_name, "UNLOADING");
            CHECK_INT(log.items[5].new_state, CORDIS_FIBER_DISPOSED);
        }
        cordis_ctx_free(root);
    }

    /* 6. errors from registry "fiber" listeners do not interrupt registration or disposal */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        fl_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_err = {0};
        memset(&state, 0, sizeof(state));
        memset(&comp, 0, sizeof(comp));
        comp.name = "fl-reg-error";
        comp.apply = apply_fl;
        comp.userdata = &state;
        CHECK_RC(cordis_registry_on(root, "fiber", listener_emit_fail, NULL, NULL, &d_err));
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_DISPOSED);
        CHECK_INT(state.cleanups, 1);
        CHECK(!cordis_registry_has(root, &comp));
        cordis_ctx_free(root);
    }

    /* 7. leaking a disposer of another fiber fails and leaves it with its owner */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t source_comp, other_comp;
        cordis_fiber_t *source = NULL, *other = NULL;
        int calls = 0;
        cordis_disposer_t d = {0};
        memset(&source_comp, 0, sizeof(source_comp));
        source_comp.name = "fl-source";
        source_comp.apply = apply_noop_component;
        source_comp.userdata = (void *)"fl-source";
        memset(&other_comp, 0, sizeof(other_comp));
        other_comp.name = "fl-other";
        other_comp.apply = apply_noop_component;
        other_comp.userdata = (void *)"fl-other";
        CHECK_RC(cordis_ctx_use(root, &source_comp, cordis_null(), &source));
        CHECK_RC(cordis_ctx_use(root, &other_comp, cordis_null(), &other));
        CHECK_RC(cordis_ctx_on(cordis_fiber_ctx(source), "fl-leak-ev", listener_count_int, &calls, NULL, &d));
        CHECK_INT(cordis_fiber_effect_count(source), 1);
        CHECK_INT(cordis_effect_leak(other, &d), CORDIS_ERR_NOT_FOUND);
        CHECK_INT(cordis_fiber_effect_count(other), 0);
        CHECK_INT(cordis_fiber_effect_count(source), 1);
        CHECK_RC(cordis_fiber_dispose(source));
        CHECK_INT(calls, 0);
        CHECK_RC(cordis_ctx_emit(root, "fl-leak-ev", NULL, 0));
        CHECK_INT(calls, 0); /* the leaked listener still belongs to source and was disposed with it */
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Third batch helpers: effect logging used by service/effect/component tests */
/* ------------------------------------------------------------------------- */

typedef struct eff_item {
    list_state_t *log;
    int id;
    const char *error;
} eff_item_t;

static const char *eff_cleanup_fn(void *data) {
    eff_item_t *item = (eff_item_t *)data;
    if (item->log) list_add(item->log, item->id);
    return item->error;
}

static int setup_eff_log(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    (void)ctx;
    return cordis_effect_add(effect, (cordis_cleanup_t){ eff_cleanup_fn, userdata });
}

/* ------------------------------------------------------------------------- */
/* Services, second batch: pending inject, dependent teardown, restart, update */
/* ------------------------------------------------------------------------- */

typedef struct sv_state {
    int applies;
    int cleanups;
    int provider_applies;
    int value;
    int cleanup_rc;
    int cleanup_value;
    cordis_ctx_t *ctx;
    list_state_t *order;
    eff_item_t own_item;
} sv_state_t;

static const char *sv_consumer_cleanup(void *data) {
    sv_state_t *state = (sv_state_t *)data;
    cordis_value_t v;
    int rc = cordis_ctx_get(state->ctx, "svc", &v);
    state->cleanups++;
    state->cleanup_rc = rc;
    state->cleanup_value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    if (state->order) list_add(state->order, 2); /* dependent cleanup */
    return NULL;
}

static int apply_sv_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    sv_state_t *state = (sv_state_t *)userdata;
    int rc;
    state->provider_applies++;
    state->own_item.log = state->order;
    state->own_item.id = 1;
    state->own_item.error = NULL;
    /* Registered before provide(), so the provider's own cleanup runs after its dependents. */
    CHECK_RC(cordis_effect(ctx, setup_eff_log, &state->own_item, "provider-own", NULL));
    rc = cordis_ctx_provide1(ctx, "svc", config, NULL);
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return rc == CORDIS_OK ? 0 : rc;
}

static int apply_sv_consumer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    sv_state_t *state = (sv_state_t *)userdata;
    cordis_value_t v;
    int rc;
    (void)config;
    state->applies++;
    state->ctx = ctx;
    rc = cordis_ctx_get(ctx, "svc", &v);
    state->value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    out_cleanup->fn = sv_consumer_cleanup;
    out_cleanup->data = state;
    return 0;
}

typedef struct sv_update_state {
    cordis_ctx_t *root;
    cordis_inject_entry_t *inject;
    sv_state_t *late;
    cordis_fiber_t *late_fiber;
    int calls;
    int listener_rc;
    int late_state_in_listener;
    int late_value_in_listener;
    int late_applies_in_listener;
} sv_update_state_t;

static cordis_value_t on_sv_update(cordis_event_t *ev, void *userdata) {
    sv_update_state_t *u = (sv_update_state_t *)userdata;
    u->calls++;
    /* While the provider is UPDATING a new dependent must already see the service. */
    u->listener_rc = cordis_ctx_inject(u->root, u->inject, 1, apply_sv_consumer, u->late, "svc-late",
        cordis_null(), &u->late_fiber);
    u->late_state_in_listener = (int)cordis_fiber_state(u->late_fiber);
    u->late_value_in_listener = u->late->value;
    u->late_applies_in_listener = u->late->applies;
    return cordis_event_next(ev);
}

static void test_services_equiv2(void) {
    cordis_inject_entry_t inject[1];
    inject[0].name = "svc";
    inject[0].config = cordis_null();

    /* 1. pending inject: consumer registers first, provider activates it */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        sv_state_t consumer_state, provider_state;
        cordis_component_t provider;
        cordis_fiber_t *consumer = NULL, *provider_fiber = NULL;
        memset(&consumer_state, 0, sizeof(consumer_state));
        memset(&provider_state, 0, sizeof(provider_state));
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_sv_consumer, &consumer_state, "svc-consumer",
            cordis_null(), &consumer));
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
        CHECK_INT(consumer_state.applies, 0);
        CHECK_STR(cordis_fiber_missing(consumer), "svc");
        memset(&provider, 0, sizeof(provider));
        provider.name = "svc-provider";
        provider.apply = apply_sv_provider;
        provider.userdata = &provider_state;
        CHECK_RC(cordis_ctx_use(root, &provider, cordis_int(7), &provider_fiber));
        CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(provider_state.provider_applies, 1);
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(consumer_state.applies, 1);
        CHECK_INT(consumer_state.value, 7);
        CHECK(cordis_fiber_missing(consumer) == NULL);
        CHECK_RC(cordis_fiber_dispose(provider_fiber));
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
        cordis_ctx_free(root);
    }

    /* 2. disposing the provider tears down dependents first; cleanup still reads the service */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        sv_state_t consumer_state, provider_state;
        list_state_t order;
        cordis_component_t provider;
        cordis_fiber_t *consumer = NULL, *provider_fiber = NULL;
        memset(&consumer_state, 0, sizeof(consumer_state));
        memset(&provider_state, 0, sizeof(provider_state));
        memset(&order, 0, sizeof(order));
        consumer_state.order = &order;
        provider_state.order = &order;
        memset(&provider, 0, sizeof(provider));
        provider.name = "svc-provider";
        provider.apply = apply_sv_provider;
        provider.userdata = &provider_state;
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_sv_consumer, &consumer_state, "svc-consumer",
            cordis_null(), &consumer));
        CHECK_RC(cordis_ctx_use(root, &provider, cordis_int(11), &provider_fiber));
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(consumer_state.value, 11);
        order.count = 0;
        CHECK_RC(cordis_fiber_dispose(provider_fiber));
        CHECK_INT(order.count, 2);
        CHECK_INT(order.values[0], 2); /* dependent cleanup first */
        CHECK_INT(order.values[1], 1); /* provider's own cleanup */
        CHECK_INT(consumer_state.cleanups, 1);
        CHECK_INT(consumer_state.cleanup_rc, CORDIS_OK);
        CHECK_INT(consumer_state.cleanup_value, 11);
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(consumer), "svc");
        cordis_ctx_free(root);
    }

    /* 3. provider restart unloads dependents, then reloads everything */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        sv_state_t consumer_state, provider_state;
        list_state_t order;
        cordis_component_t provider;
        cordis_fiber_t *consumer = NULL, *provider_fiber = NULL;
        memset(&consumer_state, 0, sizeof(consumer_state));
        memset(&provider_state, 0, sizeof(provider_state));
        memset(&order, 0, sizeof(order));
        consumer_state.order = &order;
        provider_state.order = &order;
        memset(&provider, 0, sizeof(provider));
        provider.name = "svc-provider";
        provider.apply = apply_sv_provider;
        provider.userdata = &provider_state;
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_sv_consumer, &consumer_state, "svc-consumer",
            cordis_null(), &consumer));
        CHECK_RC(cordis_ctx_use(root, &provider, cordis_int(21), &provider_fiber));
        CHECK_INT(consumer_state.applies, 1);
        CHECK_INT(consumer_state.value, 21);
        order.count = 0;
        CHECK_RC(cordis_fiber_restart(provider_fiber));
        CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(provider_state.provider_applies, 2);
        CHECK_INT(consumer_state.applies, 2);
        CHECK_INT(consumer_state.value, 21);
        CHECK_INT(consumer_state.cleanups, 1);
        CHECK_INT(consumer_state.cleanup_value, 21);
        CHECK_INT(order.count, 2);
        CHECK_INT(order.values[0], 2); /* dependent unloaded first */
        CHECK_INT(order.values[1], 1); /* then the provider's own cleanup */
        cordis_ctx_free(root);
    }

    /* 4. while the provider is UPDATING the service stays available to new dependents */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        sv_state_t consumer_state, provider_state, late_state;
        sv_update_state_t update;
        cordis_component_t provider;
        cordis_fiber_t *consumer = NULL, *provider_fiber = NULL;
        cordis_disposer_t d_update = {0};
        memset(&consumer_state, 0, sizeof(consumer_state));
        memset(&provider_state, 0, sizeof(provider_state));
        memset(&late_state, 0, sizeof(late_state));
        memset(&update, 0, sizeof(update));
        memset(&provider, 0, sizeof(provider));
        provider.name = "svc-provider";
        provider.apply = apply_sv_provider;
        provider.userdata = &provider_state;
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_sv_consumer, &consumer_state, "svc-consumer",
            cordis_null(), &consumer));
        CHECK_RC(cordis_ctx_use(root, &provider, cordis_int(7), &provider_fiber));
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        update.root = root;
        update.inject = inject;
        update.late = &late_state;
        CHECK_RC(cordis_ctx_on(cordis_fiber_ctx(provider_fiber), "update", on_sv_update, &update, NULL, &d_update));
        CHECK_RC(cordis_fiber_update(provider_fiber, cordis_int(7)));
        CHECK_INT(update.calls, 1);
        CHECK_INT(update.listener_rc, CORDIS_OK);
        CHECK_INT(update.late_state_in_listener, CORDIS_FIBER_ACTIVE);
        CHECK_INT(update.late_value_in_listener, 7);
        CHECK_INT(update.late_applies_in_listener, 1);
        /* After the update settles (and the provider reloads), both dependents are ACTIVE. */
        CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(update.late_fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(late_state.value, 7);
        CHECK_INT(consumer_state.value, 7);
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Isolation, second batch                                                    */
/* ------------------------------------------------------------------------- */

typedef struct iso_probe {
    const char *name;
    int calls;
    int rc;
    cordis_value_t value;
    char error[160];
} iso_probe_t;

static int apply_iso_probe(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_probe_t *p = (iso_probe_t *)userdata;
    (void)config;
    p->calls++;
    p->value = cordis_null();
    p->rc = cordis_ctx_get(ctx, p->name, &p->value);
    p->error[0] = '\0';
    if (p->rc != CORDIS_OK) {
        const char *e = cordis_ctx_error(ctx);
        if (e) {
            strncpy(p->error, e, sizeof(p->error) - 1);
            p->error[sizeof(p->error) - 1] = '\0';
        }
    }
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static cordis_component_t make_iso_probe_component(iso_probe_t *probe) {
    cordis_component_t c;
    memset(&c, 0, sizeof(c));
    c.name = "iso-probe";
    c.apply = apply_iso_probe;
    c.userdata = probe;
    return c;
}

static int iso_get_string(cordis_ctx_t *ctx, const char *name, char *out, size_t cap) {
    cordis_value_t v;
    int rc = cordis_ctx_get(ctx, name, &v);
    out[0] = '\0';
    if (rc == CORDIS_OK && v.type == CORDIS_STRING && v.as.s) {
        strncpy(out, v.as.s, cap - 1);
        out[cap - 1] = '\0';
    }
    return rc;
}

/* 1. own provision does not cross isolation boundaries */

typedef struct iso_own1_state {
    cordis_ctx_t *ctx;
    cordis_ctx_t *isolated;
    int isolated_rc;
    char isolated_value[32];
    int parent_rc;
    char parent_error[160];
    iso_probe_t inner;
    iso_probe_t outer;
} iso_own1_state_t;

static int apply_iso_own1(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_own1_state_t *st = (iso_own1_state_t *)userdata;
    cordis_value_t v;
    cordis_component_t probe;
    cordis_fiber_t *fiber = NULL;
    int rc;
    (void)config;
    st->ctx = ctx;
    st->isolated = cordis_ctx_isolate(ctx, "foo", 0);
    CHECK_RC(cordis_ctx_provide1(st->isolated, "foo", cordis_string("iso"), NULL));
    st->isolated_rc = cordis_ctx_get(st->isolated, "foo", &v);
    if (st->isolated_rc == CORDIS_OK && v.type == CORDIS_STRING && v.as.s) {
        strncpy(st->isolated_value, v.as.s, sizeof(st->isolated_value) - 1);
        st->isolated_value[sizeof(st->isolated_value) - 1] = '\0';
    }
    st->parent_rc = cordis_ctx_get(ctx, "foo", &v);
    st->parent_error[0] = '\0';
    if (st->parent_rc != CORDIS_OK) {
        const char *e = cordis_ctx_error(ctx);
        if (e) {
            strncpy(st->parent_error, e, sizeof(st->parent_error) - 1);
            st->parent_error[sizeof(st->parent_error) - 1] = '\0';
        }
    }
    st->inner.name = "foo";
    probe = make_iso_probe_component(&st->inner);
    rc = cordis_ctx_use(st->isolated, &probe, cordis_null(), &fiber);
    CHECK_RC(rc);
    st->outer.name = "foo";
    probe = make_iso_probe_component(&st->outer);
    rc = cordis_ctx_use(ctx, &probe, cordis_null(), &fiber);
    CHECK_RC(rc);
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

/* 2. the injected view is not inherited across isolation boundaries */

static int apply_iso_inject_view(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_probe_t *probes = (iso_probe_t *)userdata;
    cordis_ctx_t *fresh, *pinned;
    cordis_component_t comp;
    cordis_fiber_t *fiber = NULL;
    (void)config;
    comp = make_iso_probe_component(&probes[0]);
    CHECK_RC(cordis_ctx_use(ctx, &comp, cordis_null(), &fiber));
    fresh = cordis_ctx_isolate(ctx, "sfoo", 0);
    comp = make_iso_probe_component(&probes[1]);
    CHECK_RC(cordis_ctx_use(fresh, &comp, cordis_null(), &fiber));
    /* Pinning the shared realm still derives an isolation of its own. */
    pinned = cordis_ctx_isolate(ctx, "sfoo", 9001);
    comp = make_iso_probe_component(&probes[2]);
    CHECK_RC(cordis_ctx_use(pinned, &comp, cordis_null(), &fiber));
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

/* 3. shared label */

typedef struct iso_c_state {
    int applies;
    int cleanups;
    int value;
    int cleanup_rc;
    int cleanup_value;
    cordis_ctx_t *ctx;
} iso_c_state_t;

static const char *iso_c_cleanup(void *data) {
    iso_c_state_t *st = (iso_c_state_t *)data;
    cordis_value_t v;
    int rc = cordis_ctx_get(st->ctx, "foo", &v);
    st->cleanups++;
    st->cleanup_rc = rc;
    st->cleanup_value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    return NULL;
}

static int apply_iso_c(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_c_state_t *st = (iso_c_state_t *)userdata;
    cordis_value_t v;
    int rc;
    (void)config;
    st->applies++;
    st->ctx = ctx;
    rc = cordis_ctx_get(ctx, "foo", &v);
    st->value = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    out_cleanup->fn = iso_c_cleanup;
    out_cleanup->data = st;
    return 0;
}

/* 4. own provisions stay separate from the injected view */

typedef struct iso_own4_state {
    cordis_ctx_t *ctx;
    cordis_ctx_t *first;
    cordis_ctx_t *second;
    cordis_disposer_t d_first;
    cordis_disposer_t d_second;
    int ctx_rc, first_rc, second_rc;
    char ctx_value[32], first_value[32], second_value[32];
    iso_probe_t pf, ps;
    int after_ctx_rc, after_first_rc, after_second_rc;
    char after_ctx_value[32], after_second_value[32];
    char after_first_error[160];
    char after_first_scratch[32];
    int cleanup_calls;
    int cleanup_rc;
    char cleanup_value[32];
} iso_own4_state_t;

static const char *iso_own4_cleanup_fn(void *data) {
    iso_own4_state_t *st = (iso_own4_state_t *)data;
    st->cleanup_calls++;
    st->cleanup_rc = iso_get_string(st->ctx, "foo", st->cleanup_value, sizeof(st->cleanup_value));
    return NULL;
}

static int setup_iso_own4_cleanup(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    (void)ctx;
    return cordis_effect_add(effect, (cordis_cleanup_t){ iso_own4_cleanup_fn, userdata });
}

static int apply_iso_own4(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    iso_own4_state_t *st = (iso_own4_state_t *)userdata;
    cordis_component_t comp;
    cordis_fiber_t *fiber = NULL;
    (void)config;
    st->ctx = ctx;
    st->first = cordis_ctx_isolate(ctx, "foo", 0);
    st->second = cordis_ctx_isolate(ctx, "foo", 0);
    CHECK_RC(cordis_ctx_provide1(st->first, "foo", cordis_string("first"), &st->d_first));
    CHECK_RC(cordis_ctx_provide1(st->second, "foo", cordis_string("second"), &st->d_second));

    st->ctx_rc = iso_get_string(ctx, "foo", st->ctx_value, sizeof(st->ctx_value));
    st->first_rc = iso_get_string(st->first, "foo", st->first_value, sizeof(st->first_value));
    st->second_rc = iso_get_string(st->second, "foo", st->second_value, sizeof(st->second_value));

    st->pf.name = "foo";
    comp = make_iso_probe_component(&st->pf);
    CHECK_RC(cordis_ctx_use(st->first, &comp, cordis_null(), &fiber));
    st->ps.name = "foo";
    comp = make_iso_probe_component(&st->ps);
    CHECK_RC(cordis_ctx_use(st->second, &comp, cordis_null(), &fiber));

    CHECK_RC(cordis_effect_dispose(&st->d_first));
    st->after_ctx_rc = iso_get_string(ctx, "foo", st->after_ctx_value, sizeof(st->after_ctx_value));
    st->after_first_rc = iso_get_string(st->first, "foo", st->after_first_scratch, sizeof(st->after_first_scratch));
    st->after_first_error[0] = '\0';
    if (st->after_first_rc != CORDIS_OK) {
        const char *e = cordis_ctx_error(ctx);
        if (e) {
            strncpy(st->after_first_error, e, sizeof(st->after_first_error) - 1);
            st->after_first_error[sizeof(st->after_first_error) - 1] = '\0';
        }
    }
    st->after_second_rc = iso_get_string(st->second, "foo", st->after_second_value, sizeof(st->after_second_value));
    CHECK_RC(cordis_effect(ctx, setup_iso_own4_cleanup, st, "iso-own4-cleanup", NULL));
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static void test_isolate_equiv2(void) {
    /* 1. own provision does not cross isolation boundaries */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        iso_own1_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        cordis_value_t v;
        memset(&st, 0, sizeof(st));
        memset(&comp, 0, sizeof(comp));
        comp.name = "iso-own1";
        comp.apply = apply_iso_own1;
        comp.userdata = &st;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.isolated_rc, CORDIS_OK);
        CHECK_STR(st.isolated_value, "iso");
        CHECK_INT(st.parent_rc, CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(st.parent_error, "cannot get property \"foo\" without inject");
        CHECK_INT(st.inner.calls, 1);
        CHECK_INT(st.inner.rc, CORDIS_OK);
        CHECK(st.inner.value.type == CORDIS_STRING);
        CHECK_STR(st.inner.value.as.s, "iso");
        CHECK_INT(st.outer.calls, 1);
        CHECK_INT(st.outer.rc, CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(st.outer.error, "cannot get property \"foo\" without inject");
        /* After the component returns, the provision stays visible only inside the isolate. */
        CHECK_RC(cordis_ctx_get(st.isolated, "foo", &v));
        CHECK_STR(v.as.s, "iso");
        CHECK_INT(cordis_ctx_get(st.ctx, "foo", &v), CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(cordis_ctx_error(root), "cannot get property \"foo\" without inject");
        cordis_ctx_free(root);
    }

    /* 2. the injected view is not inherited across isolation boundaries */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        iso_probe_t probes[3];
        cordis_inject_entry_t inject[1];
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_provide = {0};
        size_t i;
        memset(probes, 0, sizeof(probes));
        for (i = 0; i < 3; i++) probes[i].name = "sfoo";
        inject[0].name = "sfoo";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_provide1(root, "sfoo", cordis_string("shared-outer"), &d_provide));
        memset(&comp, 0, sizeof(comp));
        comp.name = "iso-injected-view";
        comp.apply = apply_iso_inject_view;
        comp.userdata = probes;
        comp.inject = inject;
        comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(probes[0].calls, 1);
        CHECK_INT(probes[0].rc, CORDIS_OK);
        CHECK(probes[0].value.type == CORDIS_STRING);
        CHECK_STR(probes[0].value.as.s, "shared-outer");
        CHECK_INT(probes[1].calls, 1);
        CHECK_INT(probes[1].rc, CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(probes[1].error, "cannot get property \"sfoo\" without inject");
        CHECK_INT(probes[2].calls, 1);
        CHECK_INT(probes[2].rc, CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(probes[2].error, "cannot get property \"sfoo\" without inject");
        CHECK_RC(cordis_effect_dispose(&d_provide));
        cordis_ctx_free(root);
    }

    /* 3. a shared label joins separate isolate() calls into one realm */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_ctx_t *ctx1 = cordis_ctx_isolate(root, "foo", 9001);
        cordis_ctx_t *ctx2 = cordis_ctx_isolate(root, "foo", 9001);
        iso_c_state_t s0, s1, s2;
        cordis_inject_entry_t inject[1];
        cordis_component_t comp;
        cordis_fiber_t *f0 = NULL, *f1 = NULL, *f2 = NULL;
        cordis_disposer_t d0 = {0}, d12 = {0};
        memset(&s0, 0, sizeof(s0));
        memset(&s1, 0, sizeof(s1));
        memset(&s2, 0, sizeof(s2));
        inject[0].name = "foo";
        inject[0].config = cordis_null();
        memset(&comp, 0, sizeof(comp));
        comp.name = "iso-shared-consumer";
        comp.apply = apply_iso_c;
        comp.inject = inject;
        comp.inject_count = 1;
        comp.userdata = &s0;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &f0));
        comp.userdata = &s1;
        CHECK_RC(cordis_ctx_use(ctx1, &comp, cordis_null(), &f1));
        comp.userdata = &s2;
        CHECK_RC(cordis_ctx_use(ctx2, &comp, cordis_null(), &f2));
        CHECK_INT(cordis_fiber_state(f0), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_state(f1), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_state(f2), CORDIS_FIBER_PENDING);
        CHECK_INT(s0.applies + s1.applies + s2.applies, 0);

        /* Root provision activates only the root-realm consumer. */
        CHECK_RC(cordis_ctx_provide1(root, "foo", cordis_int(100), &d0));
        CHECK_INT(s0.applies, 1);
        CHECK_INT(s0.value, 100);
        CHECK_INT(s1.applies, 0);
        CHECK_INT(s2.applies, 0);
        CHECK_INT(cordis_fiber_state(f1), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_state(f2), CORDIS_FIBER_PENDING);

        /* One provision on either side of the shared label activates both consumers. */
        CHECK_RC(cordis_ctx_provide1(ctx1, "foo", cordis_int(200), &d12));
        CHECK_INT(s1.applies, 1);
        CHECK_INT(s1.value, 200);
        CHECK_INT(s2.applies, 1);
        CHECK_INT(s2.value, 200);
        CHECK_INT(s0.applies, 1);
        CHECK_INT(s0.value, 100);
        CHECK_INT(cordis_fiber_state(f1), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(f2), CORDIS_FIBER_ACTIVE);

        /* Withdrawing the shared provider unloads both shared consumers; root is untouched. */
        CHECK_RC(cordis_effect_dispose(&d12));
        CHECK_INT(s1.cleanups, 1);
        CHECK_INT(s1.cleanup_rc, CORDIS_OK);
        CHECK_INT(s1.cleanup_value, 200);
        CHECK_INT(s2.cleanups, 1);
        CHECK_INT(s2.cleanup_rc, CORDIS_OK);
        CHECK_INT(s2.cleanup_value, 200);
        CHECK_INT(cordis_fiber_state(f1), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_state(f2), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(f1), "foo");
        CHECK_INT(s0.applies, 1);
        CHECK_INT(s0.cleanups, 0);
        CHECK_INT(cordis_fiber_state(f0), CORDIS_FIBER_ACTIVE);

        CHECK_RC(cordis_effect_dispose(&d0));
        CHECK_INT(s0.cleanups, 1);
        CHECK_INT(s0.cleanup_rc, CORDIS_OK);
        CHECK_INT(s0.cleanup_value, 100);
        CHECK_INT(cordis_fiber_state(f0), CORDIS_FIBER_PENDING);
        cordis_ctx_free(root);
    }

    /* 4. own provisions stay separate from the injected view */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        iso_own4_state_t st;
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_outer = {0};
        memset(&st, 0, sizeof(st));
        inject[0].name = "foo";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_provide1(root, "foo", cordis_string("outer"), &d_outer));
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_iso_own4, &st, "iso-own4", cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.ctx_rc, CORDIS_OK);
        CHECK_STR(st.ctx_value, "outer");
        CHECK_INT(st.first_rc, CORDIS_OK);
        CHECK_STR(st.first_value, "first");
        CHECK_INT(st.second_rc, CORDIS_OK);
        CHECK_STR(st.second_value, "second");
        CHECK_INT(st.pf.calls, 1);
        CHECK_INT(st.pf.rc, CORDIS_OK);
        CHECK_STR(st.pf.value.as.s, "first");
        CHECK_INT(st.ps.calls, 1);
        CHECK_INT(st.ps.rc, CORDIS_OK);
        CHECK_STR(st.ps.value.as.s, "second");
        /* Withdrawing first's own provision exposes the isolation boundary, not the injected view. */
        CHECK_INT(st.after_ctx_rc, CORDIS_OK);
        CHECK_STR(st.after_ctx_value, "outer");
        CHECK_INT(st.after_first_rc, CORDIS_ERR_ACCESS);
        CHECK_STR_HAS(st.after_first_error, "cannot get property \"foo\" without inject");
        CHECK_INT(st.after_second_rc, CORDIS_OK);
        CHECK_STR(st.after_second_value, "second");
        /* Cleanup registered on the fiber still reads the injected view while unloading. */
        CHECK_INT(st.cleanup_calls, 0);
        CHECK_RC(cordis_ctx_dispose(root));
        CHECK_INT(st.cleanup_calls, 1);
        CHECK_INT(st.cleanup_rc, CORDIS_OK);
        CHECK_STR(st.cleanup_value, "outer");
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Registry replace, second batch                                            */
/* ------------------------------------------------------------------------- */

typedef struct rp_state {
    int applies;
    int cleanups;
    int last_config;
    int fail;
    const char *fail_msg;
    const char *provide_name;
    cordis_value_t provide_value;
} rp_state_t;

static const char *rp_cleanup(void *data) {
    rp_state_t *st = (rp_state_t *)data;
    st->cleanups++;
    return NULL;
}

static int apply_rp(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    rp_state_t *st = (rp_state_t *)userdata;
    st->applies++;
    if (config.type == CORDIS_INT) st->last_config = (int)config.as.i;
    else if (config.type == CORDIS_STRING && config.as.s && config.as.s[0]) st->last_config = config.as.s[0];
    else st->last_config = -1;
    if (st->fail) return cordis_ctx_fail(ctx, "%s", st->fail_msg ? st->fail_msg : "failed");
    if (st->provide_name) {
        int rc = cordis_ctx_provide1(ctx, st->provide_name, st->provide_value, NULL);
        if (rc != CORDIS_OK) return rc;
    }
    out_cleanup->fn = rp_cleanup;
    out_cleanup->data = st;
    return 0;
}

static cordis_component_t make_rp_component(const char *name, rp_state_t *state) {
    cordis_component_t c;
    memset(&c, 0, sizeof(c));
    c.name = name;
    c.apply = apply_rp;
    c.userdata = state;
    return c;
}

typedef struct rp_events {
    int count;
    cordis_fiber_t *fibers[8];
    cordis_runtime_t *runtimes[8];
    int states[8];
    char missing[8][64];
} rp_events_t;

static cordis_value_t on_rp_replace(cordis_event_t *ev, void *userdata) {
    rp_events_t *e = (rp_events_t *)userdata;
    cordis_fiber_t *f = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    if (f && e->count < 8) {
        const char *missing = cordis_fiber_missing(f);
        e->fibers[e->count] = f;
        e->runtimes[e->count] = cordis_fiber_runtime(f);
        e->states[e->count] = (int)cordis_fiber_state(f);
        e->missing[e->count][0] = '\0';
        if (missing) {
            strncpy(e->missing[e->count], missing, sizeof(e->missing[e->count]) - 1);
            e->missing[e->count][sizeof(e->missing[e->count]) - 1] = '\0';
        }
    }
    e->count++;
    return cordis_null();
}

typedef struct rp_consumer_state {
    int applies;
    int cleanups;
    int count;
    char values[8][32];
    cordis_ctx_t *ctx;
} rp_consumer_state_t;

static const char *rp_consumer_cleanup(void *data) {
    rp_consumer_state_t *st = (rp_consumer_state_t *)data;
    st->cleanups++;
    return NULL;
}

static int apply_rp_consumer(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    rp_consumer_state_t *st = (rp_consumer_state_t *)userdata;
    cordis_value_t v;
    int rc;
    (void)config;
    st->applies++;
    st->ctx = ctx;
    rc = cordis_ctx_get(ctx, "replaced", &v);
    if (st->count < 8) {
        const char *text = (rc == CORDIS_OK && v.type == CORDIS_STRING && v.as.s) ? v.as.s : "";
        strncpy(st->values[st->count], text, sizeof(st->values[st->count]) - 1);
        st->values[st->count][sizeof(st->values[st->count]) - 1] = '\0';
        st->count++;
    }
    out_cleanup->fn = rp_consumer_cleanup;
    out_cleanup->data = st;
    return 0;
}

/* service access during a replacement: the old execution still resolves its parent's view */

typedef struct rp_foo_state {
    int applies;
    int cleanups;
    int count;
    int values[8];
    cordis_ctx_t *ctx;
} rp_foo_state_t;

static void rp_foo_log(cordis_ctx_t *ctx, rp_foo_state_t *st) {
    cordis_value_t v;
    int rc = cordis_ctx_get(ctx, "foo", &v);
    if (st->count < 8) {
        st->values[st->count++] = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -100 + rc;
    }
}

static const char *rp_foo_cleanup(void *data) {
    rp_foo_state_t *st = (rp_foo_state_t *)data;
    st->cleanups++;
    if (st->ctx) rp_foo_log(st->ctx, st);
    return NULL;
}

static int apply_rp_foo(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    rp_foo_state_t *st = (rp_foo_state_t *)userdata;
    (void)config;
    st->applies++;
    st->ctx = ctx;
    rp_foo_log(ctx, st);
    out_cleanup->fn = rp_foo_cleanup;
    out_cleanup->data = st;
    return 0;
}

typedef struct rp_inject_cb {
    cordis_component_t *old_comp;
    cordis_fiber_t *child;
    int use_rc;
} rp_inject_cb_t;

static int apply_rp_inject_cb(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    rp_inject_cb_t *cb = (rp_inject_cb_t *)userdata;
    (void)config;
    cb->use_rc = cordis_ctx_use(ctx, cb->old_comp, cordis_null(), &cb->child);
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return cb->use_rc == CORDIS_OK ? 0 : cb->use_rc;
}

static void test_replace_equiv2(void) {
    /* 1. swaps the implementation behind a fiber in place and keeps its identity */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 99;
        uint64_t id;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_int(5), &fiber));
        id = cordis_fiber_id(fiber);
        CHECK_INT(old_state.applies, 1);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(old_state.cleanups, 1);
        CHECK_INT(next_state.applies, 1);
        CHECK_INT(next_state.last_config, 5);
        CHECK_INT(cordis_fiber_id(fiber), (long long)id);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK(cordis_fiber_runtime(fiber) == cordis_registry_get(root, &next_comp));
        CHECK(cordis_registry_get(root, &old_comp) == cordis_registry_get(root, &next_comp));
        CHECK_INT((int)cordis_registry_count(root), 1);
        CHECK(cordis_registry_has(root, &next_comp));
        cordis_ctx_free(root);
    }

    /* 2. replace events fire for each moved fiber, with the new runtime and previous state */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *a = NULL, *b = NULL;
        rp_events_t events;
        cordis_disposer_t d_ev = {0};
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        memset(&events, 0, sizeof(events));
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &a));
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_int(6), &b));
        CHECK_RC(cordis_registry_on(root, "replace", on_rp_replace, &events, NULL, &d_ev));
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 2);
        CHECK_INT(events.count, 2);
        if (events.count == 2) {
            cordis_runtime_t *rt = cordis_registry_get(root, &next_comp);
            CHECK(events.fibers[0] == a);
            CHECK(events.fibers[1] == b);
            CHECK(events.runtimes[0] == rt);
            CHECK(events.runtimes[1] == rt);
            CHECK_INT(events.states[0], CORDIS_FIBER_ACTIVE);
            CHECK_INT(events.states[1], CORDIS_FIBER_ACTIVE);
        }
        cordis_ctx_free(root);
    }

    /* 3. replace events see the new dependencies and the previous state */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t old_inject[1], next_inject[2];
        cordis_fiber_t *fiber = NULL;
        rp_events_t events;
        cordis_disposer_t d_avail = {0}, d_ev = {0};
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        memset(&events, 0, sizeof(events));
        old_inject[0].name = "missing";
        old_inject[0].config = cordis_null();
        next_inject[0].name = "available";
        next_inject[0].config = cordis_null();
        next_inject[1].name = "other";
        next_inject[1].config = cordis_null();
        CHECK_RC(cordis_ctx_provide1(root, "available", cordis_int(1), &d_avail));
        old_comp = make_rp_component("rp-old", &old_state);
        old_comp.inject = old_inject;
        old_comp.inject_count = 1;
        next_comp = make_rp_component("rp-next", &next_state);
        next_comp.inject = next_inject;
        next_comp.inject_count = 2;
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "missing");
        CHECK_RC(cordis_registry_on(root, "replace", on_rp_replace, &events, NULL, &d_ev));
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(events.count, 1);
        if (events.count == 1) {
            CHECK_INT(events.states[0], CORDIS_FIBER_PENDING);
            CHECK_STR(events.missing[0], "other");
        }
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "other");
        cordis_ctx_free(root);
    }

    /* 4. replace listener errors do not interrupt replacement */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_registry_on(root, "replace", listener_emit_fail, NULL, NULL, NULL));
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 5. replacement takes the dependencies of the new component */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t next_inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_dep = {0};
        size_t replaced = 0, inject_count = 0;
        const cordis_inject_entry_t *entries;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        next_inject[0].name = "dep";
        next_inject[0].config = cordis_null();
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        next_comp.inject = next_inject;
        next_comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        entries = cordis_fiber_inject(fiber, &inject_count);
        CHECK_INT((int)inject_count, 1);
        if (entries && inject_count == 1) CHECK_STR(entries[0].name, "dep");
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "dep");
        CHECK_INT(next_state.applies, 0);
        CHECK_RC(cordis_ctx_provide1(root, "dep", cordis_int(1), &d_dep));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 6. a pending fiber activates when the replacement drops the missing dependency */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t old_inject[1];
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_inject[0].name = "missing";
        old_inject[0].config = cordis_null();
        old_comp = make_rp_component("rp-old", &old_state);
        old_comp.inject = old_inject;
        old_comp.inject_count = 1;
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 7. a pending fiber activates when the replacement injects an available service */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t old_inject[1], next_inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_avail = {0};
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_inject[0].name = "missing";
        old_inject[0].config = cordis_null();
        next_inject[0].name = "available";
        next_inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_provide1(root, "available", cordis_int(1), &d_avail));
        old_comp = make_rp_component("rp-old", &old_state);
        old_comp.inject = old_inject;
        old_comp.inject_count = 1;
        next_comp = make_rp_component("rp-next", &next_state);
        next_comp.inject = next_inject;
        next_comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 8. replacement stops depending on a dependency it drops; provider restart leaves it alone */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t provider_state, old_state, next_state;
        cordis_component_t provider_comp, old_comp, next_comp;
        cordis_inject_entry_t old_inject[1];
        cordis_fiber_t *provider_fiber = NULL, *fiber = NULL;
        size_t replaced = 0;
        memset(&provider_state, 0, sizeof(provider_state));
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        provider_state.provide_name = "dep";
        provider_state.provide_value = cordis_int(1);
        provider_comp = make_rp_component("rp-provider", &provider_state);
        old_inject[0].name = "dep";
        old_inject[0].config = cordis_null();
        old_comp = make_rp_component("rp-old", &old_state);
        old_comp.inject = old_inject;
        old_comp.inject_count = 1;
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &provider_comp, cordis_null(), &provider_fiber));
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        CHECK_RC(cordis_fiber_restart(provider_fiber));
        CHECK_INT(cordis_fiber_state(provider_fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        CHECK_INT(next_state.cleanups, 0);
        cordis_ctx_free(root);
    }

    /* 9. a consumer of a replaced service reloads */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        rp_consumer_state_t consumer_state;
        cordis_component_t old_comp, next_comp, consumer_comp;
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *consumer = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        memset(&consumer_state, 0, sizeof(consumer_state));
        old_state.provide_name = "replaced";
        old_state.provide_value = cordis_string("old");
        next_state.provide_name = "replaced";
        next_state.provide_value = cordis_string("next");
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        inject[0].name = "replaced";
        inject[0].config = cordis_null();
        memset(&consumer_comp, 0, sizeof(consumer_comp));
        consumer_comp.name = "rp-consumer";
        consumer_comp.apply = apply_rp_consumer;
        consumer_comp.userdata = &consumer_state;
        consumer_comp.inject = inject;
        consumer_comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), NULL));
        CHECK_RC(cordis_ctx_use(root, &consumer_comp, cordis_null(), &consumer));
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(consumer_state.count, 1);
        CHECK_STR(consumer_state.values[0], "old");
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(cordis_fiber_state(consumer), CORDIS_FIBER_ACTIVE);
        CHECK_INT(consumer_state.applies, 2);
        CHECK_INT(consumer_state.cleanups, 1);
        CHECK_INT(consumer_state.count, 2);
        CHECK_STR(consumer_state.values[0], "old");
        CHECK_STR(consumer_state.values[1], "next");
        cordis_ctx_free(root);
    }

    /* 10. replacement merges fibers into an already registered component without restarting them */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *a = NULL, *b = NULL;
        uint64_t b_id;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_string("a"), &a));
        CHECK_RC(cordis_ctx_use(root, &next_comp, cordis_string("b"), &b));
        b_id = cordis_fiber_id(b);
        CHECK_INT(next_state.applies, 1);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT((int)cordis_registry_count(root), 1);
        CHECK(cordis_fiber_runtime(a) == cordis_fiber_runtime(b));
        CHECK(cordis_fiber_runtime(a) == cordis_registry_get(root, &next_comp));
        CHECK_INT(next_state.applies, 2);
        CHECK_INT(next_state.last_config, 'a');
        CHECK_INT(next_state.cleanups, 0);
        CHECK_INT(cordis_fiber_id(b), (long long)b_id);
        CHECK_INT(cordis_fiber_state(a), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(b), CORDIS_FIBER_ACTIVE);
        CHECK(cordis_fiber_config(a).type == CORDIS_STRING);
        CHECK_STR(cordis_fiber_config(a).as.s, "a");
        CHECK_STR(cordis_fiber_name(a), "rp-next");
        cordis_ctx_free(root);
    }

    /* 11. replacement restarts a failed fiber */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_state.fail = 1;
        old_state.fail_msg = "failed";
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 12. replacement moves a failed fiber to PENDING when its dependencies are missing */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_dep = {0};
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_state.fail = 1;
        old_state.fail_msg = "failed";
        inject[0].name = "dep";
        inject[0].config = cordis_null();
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        next_comp.inject = inject;
        next_comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "dep");
        CHECK_INT(next_state.applies, 0);
        CHECK_RC(cordis_ctx_provide1(root, "dep", cordis_int(1), &d_dep));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 13. replacement leaves the fiber FAILED when the new component fails to apply */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        next_state.fail = 1;
        next_state.fail_msg = "failed";
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_INT(next_state.applies, 1);
        CHECK_STR_HAS(cordis_fiber_failure(fiber), "failed");
        cordis_ctx_free(root);
    }

    /* 14. an unregistered old component becomes an alias of the new one */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_dep = {0};
        size_t replaced = 99;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        inject[0].name = "dep";
        inject[0].config = cordis_null();
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        next_comp.inject = inject;
        next_comp.inject_count = 1;
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_INT((int)replaced, 0);
        CHECK_INT((int)cordis_registry_count(root), 0);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_INT(old_state.applies, 0);
        CHECK_INT(next_state.applies, 0);
        CHECK(cordis_fiber_runtime(fiber) == cordis_registry_get(root, &next_comp));
        CHECK(cordis_registry_get(root, &old_comp) == cordis_registry_get(root, &next_comp));
        CHECK_INT((int)cordis_registry_count(root), 1);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "dep");
        CHECK_RC(cordis_ctx_provide1(root, "dep", cordis_int(1), &d_dep));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(old_state.applies, 0);
        CHECK_INT(next_state.applies, 1);
        cordis_ctx_free(root);
    }

    /* 15. the new component is unregistered when its last fiber is disposed */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t old_state, next_state;
        cordis_component_t old_comp, next_comp;
        cordis_fiber_t *fiber = NULL;
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&next_state, 0, sizeof(next_state));
        old_comp = make_rp_component("rp-old", &old_state);
        next_comp = make_rp_component("rp-next", &next_state);
        CHECK_RC(cordis_ctx_use(root, &old_comp, cordis_null(), &fiber));
        CHECK_RC(cordis_registry_replace(root, &old_comp, &next_comp, &replaced));
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT((int)cordis_registry_count(root), 0);
        CHECK(!cordis_registry_has(root, &next_comp));
        cordis_ctx_free(root);
    }

    /* 16. the old execution resolves the parent's injected view while it unloads */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_foo_state_t old_state, new_state;
        cordis_component_t old_comp, new_comp;
        cordis_inject_entry_t inject[1];
        rp_inject_cb_t cb;
        cordis_fiber_t *parent_fiber = NULL;
        cordis_disposer_t d_foo = {0};
        size_t replaced = 0;
        memset(&old_state, 0, sizeof(old_state));
        memset(&new_state, 0, sizeof(new_state));
        memset(&cb, 0, sizeof(cb));
        inject[0].name = "foo";
        inject[0].config = cordis_null();
        CHECK_RC(cordis_ctx_provide1(root, "foo", cordis_int(42), &d_foo));
        memset(&old_comp, 0, sizeof(old_comp));
        old_comp.name = "rp-foo-old";
        old_comp.apply = apply_rp_foo;
        old_comp.userdata = &old_state;
        memset(&new_comp, 0, sizeof(new_comp));
        new_comp.name = "rp-foo-new";
        new_comp.apply = apply_rp_foo;
        new_comp.userdata = &new_state;
        new_comp.inject = inject;
        new_comp.inject_count = 1;
        cb.old_comp = &old_comp;
        CHECK_RC(cordis_ctx_inject(root, inject, 1, apply_rp_inject_cb, &cb, "rp-foo-parent", cordis_null(), &parent_fiber));
        CHECK_INT(cb.use_rc, CORDIS_OK);
        CHECK_INT(cordis_fiber_state(cb.child), CORDIS_FIBER_ACTIVE);
        CHECK_INT(old_state.applies, 1);
        CHECK_INT(old_state.count, 1);
        CHECK_INT(old_state.values[0], 42);
        CHECK_RC(cordis_registry_replace(root, &old_comp, &new_comp, &replaced));
        CHECK_INT((int)replaced, 1);
        CHECK_INT(cordis_fiber_state(cb.child), CORDIS_FIBER_ACTIVE);
        CHECK_INT(old_state.cleanups, 1);
        CHECK_INT(new_state.applies, 1);
        /* [old apply, old cleanup, new apply] all read the service */
        CHECK_INT(old_state.count, 2);
        CHECK_INT(old_state.values[0], 42);
        CHECK_INT(old_state.values[1], 42);
        CHECK_INT(new_state.count, 1);
        CHECK_INT(new_state.values[0], 42);
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Effects, second batch: LIFO, manual disposal, cleanup errors, rollback    */
/* ------------------------------------------------------------------------- */

typedef struct eff_comp_state {
    eff_item_t items[3];
    cordis_disposer_t manual;
    int count;
    list_state_t log;
} eff_comp_state_t;

static int apply_eff_three(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    eff_comp_state_t *st = (eff_comp_state_t *)userdata;
    int i, count = (int)config.as.i;
    for (i = 0; i < count && i < 3; i++) {
        st->items[i].log = &st->log;
        st->items[i].id = i + 1;
        st->items[i].error = NULL;
        CHECK_RC(cordis_effect(ctx, setup_eff_log, &st->items[i], "log", NULL));
        st->count++;
    }
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static int apply_eff_manual(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup,
    void *userdata) {
    eff_comp_state_t *st = (eff_comp_state_t *)userdata;
    (void)config;
    st->items[0].log = &st->log;
    st->items[0].id = 1;
    st->items[0].error = NULL;
    st->items[1].log = &st->log;
    st->items[1].id = 2;
    st->items[1].error = NULL;
    CHECK_RC(cordis_effect(ctx, setup_eff_log, &st->items[0], "manual", &st->manual));
    CHECK_RC(cordis_effect(ctx, setup_eff_log, &st->items[1], "auto", NULL));
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return 0;
}

static int setup_eff_two_cleanups(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    eff_item_t *items = (eff_item_t *)userdata;
    int rc;
    (void)ctx;
    rc = cordis_effect_add(effect, (cordis_cleanup_t){ eff_cleanup_fn, &items[0] });
    if (rc != CORDIS_OK) return rc;
    return cordis_effect_add(effect, (cordis_cleanup_t){ eff_cleanup_fn, &items[1] });
}

typedef struct eff_fail_setup_state {
    eff_item_t items[2];
    list_state_t log;
    int setup_calls;
} eff_fail_setup_state_t;

static int setup_eff_fail(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    eff_fail_setup_state_t *st = (eff_fail_setup_state_t *)userdata;
    st->setup_calls++;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ eff_cleanup_fn, &st->items[0] }) != CORDIS_OK) return CORDIS_ERR_EFFECT;
    if (cordis_effect_add(effect, (cordis_cleanup_t){ eff_cleanup_fn, &st->items[1] }) != CORDIS_OK) return CORDIS_ERR_EFFECT;
    return cordis_ctx_fail(ctx, "setup boom");
}

static void test_effect_equiv2(void) {
    /* 1. fiber disposal runs effects in LIFO order */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        eff_comp_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_rp_component("eff-three", NULL);
        comp.apply = apply_eff_three;
        comp.userdata = &st;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(3), &fiber));
        CHECK_INT(st.count, 3);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(st.log.count, 3);
        CHECK_INT(st.log.values[0], 3);
        CHECK_INT(st.log.values[1], 2);
        CHECK_INT(st.log.values[2], 1);
        cordis_ctx_free(root);
    }

    /* 2. a manually disposed effect is detached and not disposed again with its fiber */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        eff_comp_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_rp_component("eff-manual", NULL);
        comp.apply = apply_eff_manual;
        comp.userdata = &st;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 2);
        CHECK_RC(cordis_effect_dispose(&st.manual));
        CHECK_INT(st.log.count, 1);
        CHECK_INT(st.log.values[0], 1);
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 1);
        CHECK_RC(cordis_effect_dispose(&st.manual)); /* idempotent */
        CHECK_INT(st.log.count, 1);
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(st.log.count, 2);
        CHECK_INT(st.log.values[0], 1);
        CHECK_INT(st.log.values[1], 2);
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 0);
        cordis_ctx_free(root);
    }

    /* 3. a failing cleanup still removes the effect, drains later cleanups, and reports the error */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        eff_item_t items[2];
        list_state_t log;
        cordis_disposer_t d = {0};
        cordis_fiber_t *fiber = cordis_ctx_fiber(root);
        memset(items, 0, sizeof(items));
        memset(&log, 0, sizeof(log));
        items[0].log = &log;
        items[0].id = 1;
        items[0].error = NULL;
        items[1].log = &log;
        items[1].id = 2;
        items[1].error = "second fails";
        CHECK_RC(cordis_effect(root, setup_eff_two_cleanups, items, "two", &d));
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 1);
        CHECK_INT(cordis_effect_dispose(&d), CORDIS_ERR_EFFECT);
        CHECK_STR_HAS(cordis_ctx_error(root), "second fails");
        /* reverse order: the second cleanup (which fails) runs first, the first still runs */
        CHECK_INT(log.count, 2);
        CHECK_INT(log.values[0], 2);
        CHECK_INT(log.values[1], 1);
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 0);
        /* a disposed effect is removed from the list: disposing again is a no-op */
        CHECK_RC(cordis_effect_dispose(&d));
        CHECK_INT(log.count, 2);
        cordis_ctx_free(root);
    }

    /* 4. a failing setup rolls back its cleanups in reverse order and keeps the setup error */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        eff_fail_setup_state_t st;
        cordis_disposer_t d;
        cordis_fiber_t *fiber = cordis_ctx_fiber(root);
        memset(&st, 0, sizeof(st));
        memset(&d, 0, sizeof(d));
        d.fn = (cordis_cleanup_fn)rp_cleanup; /* sentinel non-NULL to check it gets cleared */
        d.data = &st;
        st.items[0].log = &st.log;
        st.items[0].id = 1;
        st.items[0].error = NULL;
        st.items[1].log = &st.log;
        st.items[1].id = 2;
        st.items[1].error = "rollback failed";
        CHECK_INT(cordis_effect(root, setup_eff_fail, &st, "fail-setup", &d), CORDIS_ERR_EFFECT);
        CHECK_INT(st.setup_calls, 1);
        CHECK_STR(cordis_ctx_error(root), "setup boom");
        CHECK_INT(st.log.count, 2);
        CHECK_INT(st.log.values[0], 2);
        CHECK_INT(st.log.values[1], 1);
        CHECK(d.fn == NULL);
        CHECK(d.data == NULL);
        CHECK_INT((int)cordis_fiber_effect_count(fiber), 0);
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Components, second batch: invalid components and ctx.plugin()             */
/* ------------------------------------------------------------------------- */

static void test_component_equiv2(void) {
    /* 1. invalid components are rejected without registering a runtime */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cordis_component_t bad;
        cordis_fiber_t *fiber = NULL;
        size_t before = cordis_registry_count(root);
        memset(&bad, 0, sizeof(bad));
        bad.name = "bad";
        CHECK_INT(cordis_ctx_use(root, &bad, cordis_null(), &fiber), CORDIS_ERR_INVALID);
        CHECK(fiber == NULL);
        CHECK_STR(cordis_ctx_error(root), "invalid component, expect an apply function");
        CHECK_INT((int)cordis_registry_count(root), (int)before);
        CHECK_INT(cordis_ctx_plugin(root, &bad, cordis_null(), &fiber), CORDIS_ERR_INVALID);
        CHECK(fiber == NULL);
        CHECK_STR(cordis_ctx_error(root), "invalid component, expect an apply function");
        CHECK_INT((int)cordis_registry_count(root), (int)before);
        CHECK_INT(cordis_ctx_use(root, NULL, cordis_null(), &fiber), CORDIS_ERR_INVALID);
        CHECK(fiber == NULL);
        CHECK_STR(cordis_ctx_error(root), "invalid component");
        CHECK_INT((int)cordis_registry_count(root), (int)before);
        cordis_ctx_free(root);
    }

    /* 2. ctx.plugin() is equivalent to ctx.use() */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        rp_state_t state;
        cordis_component_t comp;
        cordis_fiber_t *f1 = NULL, *f2 = NULL;
        uint64_t id1;
        memset(&state, 0, sizeof(state));
        comp = make_rp_component("comp-plugin", &state);
        CHECK_RC(cordis_ctx_plugin(root, &comp, cordis_int(5), &f1));
        CHECK_RC(cordis_ctx_plugin(root, &comp, cordis_int(9), &f2));
        CHECK(f1 != NULL && f2 != NULL);
        CHECK_INT(state.applies, 2);
        CHECK_INT(state.last_config, 9);
        CHECK(cordis_fiber_runtime(f1) == cordis_fiber_runtime(f2));
        CHECK(cordis_fiber_runtime(f1) == cordis_registry_get(root, &comp));
        CHECK_STR(cordis_fiber_name(f1), "comp-plugin");
        CHECK_STR(cordis_fiber_name(f2), "comp-plugin");
        CHECK_INT(cordis_fiber_state(f1), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_state(f2), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_config(f1).as.i, 5);
        CHECK_INT(cordis_fiber_config(f2).as.i, 9);
        CHECK_INT((int)cordis_registry_count(root), 1);
        id1 = cordis_fiber_id(f1);
        CHECK_RC(cordis_fiber_restart(f1));
        CHECK_INT(cordis_fiber_id(f1), (long long)id1);
        CHECK_INT(state.applies, 3);
        CHECK_INT(state.cleanups, 1);
        CHECK_INT((int)cordis_registry_count(root), 1);
        cordis_ctx_free(root);
    }
}

/* ------------------------------------------------------------------------- */
/* Config validation, tasks and signals (config.spec.ts, task.spec.ts)       */
/* ------------------------------------------------------------------------- */

/* Validator: accepts non-negative ints and returns ten times the input, so
 * tests can tell the validated config apart from the raw one. */
static int val_nonneg(cordis_value_t raw, cordis_value_t *out, char *errbuf, size_t errcap, void *userdata) {
    (void)userdata;
    if (raw.type != CORDIS_INT || raw.as.i < 0) {
        if (errbuf && errcap) snprintf(errbuf, errcap, "negative value");
        return 1;
    }
    *out = cordis_int(raw.as.i * 10);
    return 0;
}

typedef struct cfg_state {
    int applies;
    int cleanups;
    int applied[8];
    int with_cleanup;
    int listening;
    int short_circuit;
    int listener_calls;
    int listener_values[8];
    int status_count;
    int statuses[16];
    int task_calls;
    int task_in_cleanup;
    int cleanup_task_rc;
    int apply_signal;
    int cleanup_signal;
    cordis_fiber_t *fiber;
    cordis_ctx_t *ctx;
} cfg_state_t;

static const char *cfg_cleanup(void *data) {
    cfg_state_t *st = (cfg_state_t *)data;
    st->cleanups++;
    return NULL;
}

static cordis_value_t on_cfg_update(cordis_event_t *ev, void *userdata) {
    cfg_state_t *st = (cfg_state_t *)userdata;
    int value = -1;
    if (st->fiber) {
        cordis_value_t cfg = cordis_fiber_config(st->fiber);
        if (cfg.type == CORDIS_INT) value = (int)cfg.as.i;
    }
    if (st->listener_calls < 8) st->listener_values[st->listener_calls] = value;
    st->listener_calls++;
    if (st->short_circuit) return cordis_int(1);
    return cordis_event_next(ev);
}

static cordis_value_t on_cfg_status(cordis_event_t *ev, void *userdata) {
    cfg_state_t *st = (cfg_state_t *)userdata;
    cordis_fiber_t *f = (cordis_fiber_t *)cordis_event_arg(ev, 0).as.p;
    if (f && st->fiber && f == st->fiber && st->status_count < 16) {
        st->statuses[st->status_count++] = (int)cordis_fiber_state(f);
    }
    return cordis_null();
}

static int apply_cfg(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    cfg_state_t *st = (cfg_state_t *)userdata;
    if (st->applies < 8) st->applied[st->applies] = (config.type == CORDIS_INT) ? (int)config.as.i : -999;
    st->applies++;
    st->fiber = cordis_ctx_fiber(ctx);
    st->ctx = ctx;
    if (st->listening) CHECK_RC(cordis_ctx_on(ctx, "update", on_cfg_update, st, NULL, NULL));
    out_cleanup->fn = st->with_cleanup ? cfg_cleanup : NULL;
    out_cleanup->data = st->with_cleanup ? st : NULL;
    return 0;
}

static cordis_component_t make_cfg_component(const char *name, cfg_state_t *st) {
    cordis_component_t c;
    memset(&c, 0, sizeof(c));
    c.name = name;
    c.apply = apply_cfg;
    c.userdata = st;
    c.validate = val_nonneg;
    return c;
}

static void test_config_equiv2(void) {
    /* 1. fails on first load and recovers only with a valid update */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL, *failed = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_cfg_component("cfg-fail", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(-1), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_INT(st.applies, 0);
        CHECK_STR(cordis_fiber_failure(fiber), "negative value");
        CHECK_STR_HAS(cordis_ctx_error(root), "negative value");
        CHECK_INT(cordis_fiber_raw_config(fiber).type, CORDIS_INT);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, -1);
        CHECK_INT(cordis_fiber_config(fiber).type, CORDIS_NULL);
        /* an invalid update keeps the fiber failed and the old raw config */
        CHECK_INT(cordis_fiber_update(fiber, cordis_int(-2)), CORDIS_ERR_VALIDATION);
        CHECK_STR(cordis_fiber_failure(fiber), "negative value");
        CHECK_STR(cordis_ctx_error(root), "negative value");
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_FAILED);
        CHECK_INT(st.applies, 0);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, -1);
        /* a valid update reloads the failed fiber with the validated config */
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(3)));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.applied[0], 30);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 30);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 3);
        CHECK(cordis_fiber_failure(fiber) == NULL || cordis_fiber_failure(fiber)[0] == '\0');
        cordis_ctx_free(root);
        (void)failed;
    }

    /* 2. a valid first load passes the validated config to apply and keeps the raw input */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_cfg_component("cfg-ok", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(2), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.applied[0], 20);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 20);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 2);
        cordis_ctx_free(root);
    }

    /* 3. an invalid update on an active fiber is rejected before listeners or transitions run */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_status = {0};
        memset(&st, 0, sizeof(st));
        st.listening = 1;
        comp = make_cfg_component("cfg-active", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(0), &fiber));
        CHECK_RC(cordis_registry_on(root, "status", on_cfg_status, &st, NULL, &d_status));
        CHECK_INT(cordis_fiber_update(fiber, cordis_int(-1)), CORDIS_ERR_VALIDATION);
        CHECK_STR(cordis_ctx_error(root), "negative value");
        CHECK_INT(st.listener_calls, 0);
        CHECK_INT(st.status_count, 0);
        CHECK_INT(st.applies, 1);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 0);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 0);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(2)));
        CHECK_INT(st.listener_calls, 1);
        CHECK_INT(st.listener_values[0], 20);
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.applied[1], 20);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 20);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 2);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK(st.status_count >= 2);
        CHECK_INT(st.statuses[0], CORDIS_FIBER_UPDATING);
        CHECK_INT(st.statuses[st.status_count - 1], CORDIS_FIBER_ACTIVE);
        cordis_ctx_free(root);
    }

    /* 4. a listener that handles the update keeps the running component; restart uses the validated config */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        st.listening = 1;
        st.short_circuit = 1;
        comp = make_cfg_component("cfg-short", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(0), &fiber));
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(1)));
        CHECK_INT(st.listener_calls, 1);
        CHECK_INT(st.listener_values[0], 10);
        CHECK_INT(st.applies, 1);
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 10);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 1);
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.applied[1], 10);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 10);
        cordis_ctx_free(root);
    }

    /* 5. update listeners registered by the execution are removed when it unloads */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        st.listening = 1;
        comp = make_cfg_component("cfg-unload", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(0), &fiber));
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(1)));
        CHECK_INT(st.listener_calls, 1);
        CHECK_INT(st.listener_values[0], 10);
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.applied[1], 10);
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(st.applies, 3);
        CHECK_INT(st.applied[2], 10);
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(2)));
        CHECK_INT(st.listener_calls, 2);
        CHECK_INT(st.listener_values[1], 20);
        CHECK_INT(st.applies, 4);
        CHECK_INT(st.applied[3], 20);
        cordis_ctx_free(root);
    }

    /* 6. updates on a disposed fiber are rejected */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_cfg_component("cfg-disposed", &st);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(1), &fiber));
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_update(fiber, cordis_int(2)), CORDIS_ERR_DISPOSED);
        CHECK_STR(cordis_ctx_error(root), "fiber is disposed");
        CHECK_INT(st.applies, 1);
        cordis_ctx_free(root);
    }

    /* 7. an update is validated and committed on a pending fiber; apply waits for dependencies */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_inject_entry_t inject[1];
        cordis_fiber_t *fiber = NULL;
        cordis_disposer_t d_foo = {0};
        memset(&st, 0, sizeof(st));
        inject[0].name = "foo";
        inject[0].config = cordis_null();
        comp = make_cfg_component("cfg-pending", &st);
        comp.inject = inject;
        comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_int(0), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_RC(cordis_fiber_update(fiber, cordis_int(1)));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_INT(cordis_fiber_config(fiber).as.i, 10);
        CHECK_INT(cordis_fiber_raw_config(fiber).as.i, 1);
        CHECK_INT(st.applies, 0);
        CHECK_INT(cordis_fiber_update(fiber, cordis_int(-1)), CORDIS_ERR_VALIDATION);
        CHECK_STR(cordis_ctx_error(root), "negative value");
        CHECK_INT(cordis_fiber_config(fiber).as.i, 10);
        CHECK_INT(st.applies, 0);
        CHECK_RC(cordis_ctx_provide1(root, "foo", cordis_int(1), &d_foo));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.applied[0], 10);
        cordis_ctx_free(root);
    }
}

/* tasks and signals */

static int probe_task(cordis_ctx_t *ctx, void *userdata) {
    cfg_state_t *st = (cfg_state_t *)userdata;
    st->task_calls++;
    CHECK(ctx == cordis_fiber_ctx(st->fiber));
    return 0;
}

static int task_invalid(cordis_ctx_t *ctx, void *userdata) {
    (void)ctx;
    (void)userdata;
    return CORDIS_ERR_INVALID;
}

static int task_fail(cordis_ctx_t *ctx, void *userdata) {
    (void)userdata;
    return cordis_ctx_fail(ctx, "sync");
}

static const char *probe_cleanup(void *data) {
    cfg_state_t *st = (cfg_state_t *)data;
    st->cleanups++;
    if (st->fiber) {
        st->cleanup_signal = cordis_fiber_signal(st->fiber) ? 1 : 0;
        if (st->task_in_cleanup) {
            st->cleanup_task_rc = cordis_fiber_task(st->fiber, probe_task, st);
        }
    }
    return NULL;
}

static int apply_probe(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    cfg_state_t *st = (cfg_state_t *)userdata;
    (void)config;
    st->applies++;
    st->fiber = cordis_ctx_fiber(ctx);
    st->apply_signal = cordis_fiber_signal(st->fiber) ? 1 : 0;
    out_cleanup->fn = probe_cleanup;
    out_cleanup->data = st;
    return 0;
}

static int task_count(cordis_ctx_t *ctx, void *userdata) {
    int *count = (int *)userdata;
    (void)ctx;
    (*count)++;
    return 0;
}

static void test_task_equiv2(void) {
    /* 1. tasks run with the fiber context and pass their result and error back to the caller */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_cfg_component("task-basic", &st);
        comp.apply = apply_probe;
        comp.validate = NULL;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.apply_signal, 0);
        CHECK_RC(cordis_fiber_task(fiber, probe_task, &st));
        CHECK_INT(st.task_calls, 1);
        CHECK_INT(cordis_fiber_task(fiber, task_invalid, NULL), CORDIS_ERR_INVALID);
        CHECK_INT(cordis_fiber_task(fiber, task_fail, NULL), CORDIS_ERR_EFFECT);
        CHECK_STR(cordis_ctx_error(root), "sync");
        CHECK_INT(cordis_fiber_task(fiber, NULL, NULL), CORDIS_ERR_INVALID);
        CHECK_INT(cordis_fiber_task(NULL, probe_task, &st), CORDIS_ERR_INVALID);
        CHECK(cordis_fiber_signal(fiber) == false);
        cordis_ctx_free(root);
    }

    /* 2. tasks are rejected once the fiber is not live */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        comp = make_cfg_component("task-pending", &st);
        comp.apply = apply_probe;
        comp.validate = NULL;
        comp.inject = (cordis_inject_entry_t[]){ { "missing", { CORDIS_NULL, {0} } } };
        comp.inject_count = 1;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK(cordis_fiber_signal(fiber) == false);
        CHECK_INT(cordis_fiber_task(fiber, probe_task, &st), CORDIS_ERR_NOT_LIVE);
        CHECK_STR(cordis_ctx_error(root), "fiber is not live");
        CHECK_INT(st.task_calls, 0);
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_task(fiber, probe_task, &st), CORDIS_ERR_NOT_LIVE);
        CHECK_INT(st.task_calls, 0);
        cordis_ctx_free(root);
    }

    /* 3. the signal is true during unload and cleanup, false while loading and active */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        cfg_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        memset(&st, 0, sizeof(st));
        st.task_in_cleanup = 1;
        comp = make_cfg_component("task-signal", &st);
        comp.apply = apply_probe;
        comp.validate = NULL;
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.apply_signal, 0);
        CHECK(cordis_fiber_signal(cordis_ctx_fiber(root)) == false);
        {
            int root_tasks = 0;
            CHECK_RC(cordis_fiber_task(cordis_ctx_fiber(root), task_count, &root_tasks));
            CHECK_INT(root_tasks, 1);
        }
        /* restart: cleanup runs while unloading (signal true, tasks rejected), then apply runs again */
        CHECK_RC(cordis_fiber_restart(fiber));
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.apply_signal, 0);
        CHECK_INT(st.cleanups, 1);
        CHECK_INT(st.cleanup_signal, 1);
        CHECK_INT(st.cleanup_task_rc, CORDIS_ERR_NOT_LIVE);
        CHECK_INT(st.task_calls, 0);
        CHECK(cordis_fiber_signal(fiber) == false);
        CHECK_RC(cordis_fiber_task(fiber, probe_task, &st));
        CHECK_INT(st.task_calls, 1);
        /* dispose: cleanup still sees the aborted signal and cannot schedule tasks */
        st.task_calls = 0;
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(st.cleanups, 2);
        CHECK_INT(st.cleanup_signal, 1);
        CHECK_INT(st.cleanup_task_rc, CORDIS_ERR_NOT_LIVE);
        CHECK_INT(st.task_calls, 0);
        CHECK(cordis_fiber_signal(fiber) == true);
        cordis_ctx_free(root);
    }
}

/* cordis_fiber_set_inject (fiber.spec.ts setInject) */

typedef struct si_state {
    int applies;
    int cleanups;
    int get_a_rc[8];
    int get_a_val[8];
    int get_b_rc[8];
    int get_b_val[8];
    cordis_ctx_t *ctx;
} si_state_t;

static const char *si_cleanup(void *data) {
    si_state_t *st = (si_state_t *)data;
    st->cleanups++;
    return NULL;
}

static int apply_si(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    si_state_t *st = (si_state_t *)userdata;
    cordis_value_t v;
    int idx = st->applies < 8 ? st->applies : 7;
    int rc;
    (void)config;
    st->applies++;
    st->ctx = ctx;
    rc = cordis_ctx_get(ctx, "a", &v);
    st->get_a_rc[idx] = rc;
    st->get_a_val[idx] = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    rc = cordis_ctx_get(ctx, "b", &v);
    st->get_b_rc[idx] = rc;
    st->get_b_val[idx] = (rc == CORDIS_OK && v.type == CORDIS_INT) ? (int)v.as.i : -1;
    out_cleanup->fn = si_cleanup;
    out_cleanup->data = st;
    return 0;
}

static cordis_component_t make_si_component(const char *name, si_state_t *st, const char *const *inject, size_t inject_count) {
    cordis_component_t c;
    memset(&c, 0, sizeof(c));
    c.name = name;
    c.apply = apply_si;
    c.userdata = st;
    if (inject && inject_count) {
        cordis_inject_entry_t *entries = (cordis_inject_entry_t *)calloc(inject_count, sizeof(*entries));
        size_t i;
        for (i = 0; i < inject_count; i++) {
            entries[i].name = inject[i];
            entries[i].config = cordis_null();
        }
        c.inject = entries;
        c.inject_count = inject_count;
    }
    return c;
}

typedef struct si_provider {
    const char *name;
    int value;
} si_provider_t;

static int apply_si_provider(cordis_ctx_t *ctx, cordis_value_t config, cordis_cleanup_t *out_cleanup, void *userdata) {
    si_provider_t *p = (si_provider_t *)userdata;
    int rc;
    (void)config;
    rc = cordis_ctx_provide1(ctx, p->name, cordis_int(p->value), NULL);
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    return rc == CORDIS_OK ? 0 : rc;
}

static cordis_component_t make_si_provider(const char *name, si_provider_t *p) {
    cordis_component_t c;
    memset(&c, 0, sizeof(c));
    c.name = name;
    c.apply = apply_si_provider;
    c.userdata = p;
    return c;
}

static void test_set_inject_equiv2(void) {
    /* 1. removing the missing requirement loads a pending fiber */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        si_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        const char *names[1] = { "missing" };
        size_t inject_count = 0;
        memset(&st, 0, sizeof(st));
        comp = make_si_component("si-pending", &st, names, 1);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "missing");
        CHECK_RC(cordis_fiber_set_inject(fiber, NULL, 0));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK(cordis_fiber_inject(fiber, &inject_count) != NULL || inject_count == 0);
        CHECK_INT((int)inject_count, 0);
        CHECK(cordis_fiber_missing(fiber) == NULL || cordis_fiber_missing(fiber)[0] == '\0');
        free((void *)comp.inject);
        cordis_ctx_free(root);
    }

    /* 2. releasing a removed service does not reload the component */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        si_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        const char *names[2] = { "a", "b" };
        const char *only_b[1] = { "b" };
        si_provider_t pa = { "a", 1 }, pb = { "b", 2 };
        cordis_component_t comp_a, comp_b;
        cordis_fiber_t *provider_a = NULL, *provider_b = NULL;
        cordis_value_t v;
        memset(&st, 0, sizeof(st));
        comp_a = make_si_provider("si-prov-a", &pa);
        comp_b = make_si_provider("si-prov-b", &pb);
        CHECK_RC(cordis_ctx_use(root, &comp_a, cordis_null(), &provider_a));
        CHECK_RC(cordis_ctx_use(root, &comp_b, cordis_null(), &provider_b));
        comp = make_si_component("si-release", &st, names, 2);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.get_a_rc[0], CORDIS_OK);
        CHECK_INT(st.get_a_val[0], 1);
        CHECK_INT(st.get_b_rc[0], CORDIS_OK);
        CHECK_INT(st.get_b_val[0], 2);
        CHECK_RC(cordis_fiber_set_inject(fiber, only_b, 1));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.cleanups, 0);
        CHECK_INT(cordis_ctx_get(cordis_fiber_ctx(fiber), "b", &v), CORDIS_OK);
        CHECK_INT(v.as.i, 2);
        CHECK(cordis_ctx_get(cordis_fiber_ctx(fiber), "a", &v) != CORDIS_OK);
        CHECK(strstr(cordis_ctx_error(root), "without inject") != NULL);
        CHECK_RC(cordis_fiber_dispose(provider_a));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.cleanups, 0);
        CHECK_RC(cordis_fiber_dispose(provider_b));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "b");
        CHECK_INT(st.cleanups, 1);
        free((void *)comp.inject);
        cordis_ctx_free(root);
    }

    /* 3. adding a missing requirement unloads and waits; providing it resumes the fiber */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        si_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        const char *names[1] = { "b" };
        const char *more[2] = { "b", "missing" };
        cordis_disposer_t d_b = {0}, d_missing = {0};
        size_t inject_count = 0;
        memset(&st, 0, sizeof(st));
        CHECK_RC(cordis_ctx_provide1(root, "b", cordis_int(2), &d_b));
        comp = make_si_component("si-add-missing", &st, names, 1);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK_RC(cordis_fiber_set_inject(fiber, more, 2));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_PENDING);
        CHECK_STR(cordis_fiber_missing(fiber), "missing");
        CHECK_INT(st.applies, 1);
        CHECK_INT(st.cleanups, 1);
        CHECK(cordis_fiber_inject(fiber, &inject_count) != NULL);
        CHECK_INT((int)inject_count, 2);
        CHECK_RC(cordis_ctx_provide1(root, "missing", cordis_int(3), &d_missing));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.get_b_rc[1], CORDIS_OK);
        CHECK_INT(st.get_b_val[1], 2);
        CHECK(st.get_a_rc[1] != CORDIS_OK);
        free((void *)comp.inject);
        cordis_ctx_free(root);
    }

    /* 4. declaring an already available service reloads to acquire it */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        si_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        const char *names[1] = { "a" };
        si_provider_t pa = { "a", 7 };
        cordis_component_t comp_a;
        cordis_fiber_t *provider = NULL;
        memset(&st, 0, sizeof(st));
        comp_a = make_si_provider("si-prov-7", &pa);
        CHECK_RC(cordis_ctx_use(root, &comp_a, cordis_null(), &provider));
        comp = make_si_component("si-add-available", &st, NULL, 0);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 1);
        CHECK(st.get_a_rc[0] != CORDIS_OK);
        CHECK_RC(cordis_fiber_set_inject(fiber, names, 1));
        CHECK_INT(cordis_fiber_state(fiber), CORDIS_FIBER_ACTIVE);
        CHECK_INT(st.applies, 2);
        CHECK_INT(st.cleanups, 1);
        CHECK_INT(st.get_a_rc[1], CORDIS_OK);
        CHECK_INT(st.get_a_val[1], 7);
        cordis_ctx_free(root);
    }

    /* 5. setInject on a disposed fiber is rejected; own missed slot stays rejected */
    {
        cordis_ctx_t *root = cordis_ctx_new();
        si_state_t st;
        cordis_component_t comp;
        cordis_fiber_t *fiber = NULL;
        const char *names[1] = { "a" };
        memset(&st, 0, sizeof(st));
        comp = make_si_component("si-disposed", &st, NULL, 0);
        CHECK_RC(cordis_ctx_use(root, &comp, cordis_null(), &fiber));
        CHECK_RC(cordis_fiber_dispose(fiber));
        CHECK_INT(cordis_fiber_set_inject(fiber, names, 1), CORDIS_ERR_DISPOSED);
        CHECK_STR(cordis_ctx_error(root), "fiber is disposed");
        CHECK_INT(cordis_fiber_set_inject(NULL, names, 1), CORDIS_ERR_INVALID);
        cordis_ctx_free(root);
    }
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
    test_events_equiv2();
    test_fiber_equiv2();
    test_services_equiv2();
    test_isolate_equiv2();
    test_replace_equiv2();
    test_effect_equiv2();
    test_component_equiv2();
    test_config_equiv2();
    test_task_equiv2();
    test_set_inject_equiv2();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
