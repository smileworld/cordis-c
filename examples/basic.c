/*
 * cordis-c basic example:
 *   - a service provider and an injecting consumer
 *   - config validation and fiber update (cascade "update" event)
 *   - events: on / once / bail
 *   - effects with LIFO cleanup
 *   - withdrawing a service puts the consumer back to PENDING
 *
 * Build:  powershell -File scripts\build.ps1        (outputs build\basic.exe)
 *   or:   cc -std=c11 -Iinclude examples/basic.c src/*.c -o basic
 */
#include <cordis/cordis.h>

#include <stdio.h>
#include <string.h>

#define RUN(expr)                                                               \
    do {                                                                        \
        int rc_ = (expr);                                                       \
        if (rc_ != CORDIS_OK) {                                                 \
            fprintf(stderr, "error: %s failed (%d): %s\n", #expr, rc_,           \
                cordis_ctx_error(root));                                        \
            cordis_ctx_free(root);                                              \
            return 1;                                                           \
        }                                                                       \
    } while (0)

/* ------------------------------------------------------------------------- */
/* Service provider: "greeter"                                                */
/* ------------------------------------------------------------------------- */

typedef struct greeter {
    const char *greeting;
} greeter_t;

static int greeter_apply(cordis_ctx_t *ctx, cordis_value_t config,
    cordis_cleanup_t *out_cleanup, void *userdata) {
    greeter_t *greeter = (greeter_t *)userdata;
    out_cleanup->fn = NULL;
    out_cleanup->data = NULL;
    greeter->greeting = config.type == CORDIS_STRING ? config.as.s : "Hello";
    /* The provision is owned by this fiber and removed when it unloads. */
    return cordis_ctx_provide(ctx, "greeter", cordis_ptr(greeter), NULL, NULL, NULL);
}

/* ------------------------------------------------------------------------- */
/* Consumer: injects "greeter" and greets the configured name                 */
/* ------------------------------------------------------------------------- */

static const char *consumer_cleanup(void *data) {
    printf("  [consumer] cleaned up: %s\n", (const char *)data);
    return NULL;
}

static int consumer_apply(cordis_ctx_t *ctx, cordis_value_t config,
    cordis_cleanup_t *out_cleanup, void *userdata) {
    cordis_value_t service;
    const greeter_t *greeter;
    const char *who = (const char *)userdata;
    int rc;

    (void)config;
    rc = cordis_ctx_get(ctx, "greeter", &service);
    if (rc != CORDIS_OK || service.type != CORDIS_PTR || !service.as.p) {
        return cordis_ctx_fail(ctx, "greeter service is not available");
    }
    greeter = (const greeter_t *)service.as.p;
    printf("  [consumer] %s, %s!\n", greeter->greeting, who);

    out_cleanup->fn = consumer_cleanup;
    out_cleanup->data = (void *)who;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Events                                                                     */
/* ------------------------------------------------------------------------- */

static cordis_value_t on_greet(cordis_event_t *ev, void *userdata) {
    cordis_value_t who = cordis_event_arg(ev, 0);
    (void)userdata;
    printf("  [event] %s: %s\n", cordis_event_name(ev),
        who.type == CORDIS_STRING ? who.as.s : "?");
    return cordis_null();
}

static cordis_value_t on_greet_once(cordis_event_t *ev, void *userdata) {
    cordis_value_t who = cordis_event_arg(ev, 0);
    (void)userdata;
    printf("  [event] %s (once): %s\n", cordis_event_name(ev),
        who.type == CORDIS_STRING ? who.as.s : "?");
    return cordis_null();
}

/* bail stops at the first non-null return value. */
static cordis_value_t on_how_are_you(cordis_event_t *ev, void *userdata) {
    cordis_value_t name = cordis_event_arg(ev, 0);
    (void)ev;
    (void)userdata;
    if (name.type == CORDIS_STRING && strcmp(name.as.s, "Cordis") == 0) {
        return cordis_string("never better");
    }
    return cordis_null();
}

static cordis_value_t on_how_are_you_fallback(cordis_event_t *ev, void *userdata) {
    (void)ev;
    (void)userdata;
    return cordis_string("fine, thanks");
}

/* The "update" cascade lets listeners observe or override fiber updates. */
static cordis_value_t on_update(cordis_event_t *ev, void *userdata) {
    (void)userdata;
    printf("  [update] cascade step %lld\n", (long long)cordis_event_arg(ev, 0).as.i);
    return cordis_event_next(ev); /* hand over to the default terminal: reload */
}

/* ------------------------------------------------------------------------- */
/* Effects                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct resource {
    const char *name;
    int released;
} resource_t;

static const char *release_resource(void *data) {
    resource_t *resource = (resource_t *)data;
    resource->released++;
    printf("  [effect] released %s\n", resource->name);
    return NULL;
}

static int open_resource(cordis_ctx_t *ctx, cordis_effect_t *effect, void *userdata) {
    cordis_cleanup_t cleanup;
    (void)ctx;
    cleanup.fn = release_resource;
    cleanup.data = userdata;
    printf("  [effect] acquired %s\n", ((resource_t *)userdata)->name);
    return cordis_effect_add(effect, cleanup);
}

int main(void) {
    cordis_ctx_t *root = cordis_ctx_new();
    cordis_component_t provider, consumer;
    cordis_inject_entry_t consumer_inject[1];
    cordis_fiber_t *provider_fiber = NULL, *consumer_fiber = NULL;
    cordis_disposer_t d_ask = { NULL, NULL }, d_ask2 = { NULL, NULL };
    cordis_disposer_t d_resource = { NULL, NULL }, d_update = { NULL, NULL };
    resource_t resource = { "demo resource", 0 };
    cordis_value_t args[1], answer;

    if (!root) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }
    printf("== cordis-c basic example ==\n");

    /* 1. Components. The provider validates its config; the consumer injects it. */
    memset(&provider, 0, sizeof(provider));
    provider.name = "greeter";
    provider.apply = greeter_apply;
    provider.userdata = &(greeter_t){ "Hello" };
    provider.validate = cordis_validate_string;

    consumer_inject[0].name = "greeter";
    consumer_inject[0].config = cordis_null();
    memset(&consumer, 0, sizeof(consumer));
    consumer.name = "consumer";
    consumer.apply = consumer_apply;
    consumer.inject = consumer_inject;
    consumer.inject_count = 1;

    printf("-- services and dependency injection --\n");
    RUN(cordis_ctx_use(root, &provider, cordis_string("Hello"), &provider_fiber));
    {
        static const char *who = "world";
        consumer.userdata = (void *)who;
        RUN(cordis_ctx_use(root, &consumer, cordis_null(), &consumer_fiber));
    }
    printf("  provider state=%s, consumer state=%s\n",
        cordis_fiber_state_name(cordis_fiber_state(provider_fiber)),
        cordis_fiber_state_name(cordis_fiber_state(consumer_fiber)));

    /* 2. Updates run the "update" cascade and then reload the fiber:
       the cleanup runs and apply is called again with the (validated) config. */
    printf("-- update --\n");
    RUN(cordis_ctx_on(root, "update", on_update, NULL, NULL, &d_update));
    RUN(cordis_fiber_update(consumer_fiber, cordis_null()));
    printf("  consumer state=%s\n", cordis_fiber_state_name(cordis_fiber_state(consumer_fiber)));
    RUN(cordis_effect_dispose(&d_update));

    /* 3. Events: on, once, bail. */
    printf("-- events --\n");
    RUN(cordis_ctx_once(root, "greet", on_greet_once, NULL, NULL, NULL));
    RUN(cordis_ctx_on(root, "greet", on_greet, NULL, NULL, NULL));
    args[0] = cordis_string("Ada");
    RUN(cordis_ctx_emit(root, "greet", args, 1));
    args[0] = cordis_string("Grace");
    RUN(cordis_ctx_emit(root, "greet", args, 1)); /* the once listener is gone */

    RUN(cordis_ctx_on(root, "how-are-you", on_how_are_you, NULL, NULL, &d_ask));
    RUN(cordis_ctx_on(root, "how-are-you", on_how_are_you_fallback, NULL, NULL, &d_ask2));
    args[0] = cordis_string("Cordis");
    RUN(cordis_ctx_bail(root, "how-are-you", args, 1, &answer));
    printf("  [bail] Cordis -> %s\n", answer.type == CORDIS_STRING ? answer.as.s : "?");
    args[0] = cordis_string("stranger");
    RUN(cordis_ctx_bail(root, "how-are-you", args, 1, &answer));
    printf("  [bail] stranger -> %s\n", answer.type == CORDIS_STRING ? answer.as.s : "?");
    RUN(cordis_effect_dispose(&d_ask));
    RUN(cordis_effect_dispose(&d_ask2));

    /* 4. Effects: cleanup runs on manual disposal or when the owning fiber unloads. */
    printf("-- effects --\n");
    RUN(cordis_effect(root, open_resource, &resource, "demo resource", &d_resource));
    RUN(cordis_effect_dispose(&d_resource));
    printf("  released %d time(s)\n", resource.released);

    /* 5. Withdrawing the service unloads the consumer and parks it in PENDING. */
    printf("-- service withdrawal --\n");
    RUN(cordis_fiber_dispose(provider_fiber));
    printf("  consumer state=%s, missing=%s\n",
        cordis_fiber_state_name(cordis_fiber_state(consumer_fiber)),
        cordis_fiber_missing(consumer_fiber) ? cordis_fiber_missing(consumer_fiber) : "(none)");

    cordis_ctx_free(root);
    printf("== done ==\n");
    return 0;
}
