/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define ALOGW(...) ((void)0)

PRODUCTION_ENUMS

struct control {
    const char *name;
    const char *value;
};

struct audio_route {
    struct control pending[5];
    struct control applied[5];
    bool require_receiver;
    unsigned int updates;
};

struct mindone_audio_device {
    struct audio_route *route;
    int out_ep_users[OUT_DEVICE_COUNT];
};

static const struct {
    const char *path;
    const char *name;
    const char *value;
} path_controls[] = {
PRODUCTION_PATHS
};

static void audio_route_apply_path(struct audio_route *route, const char *path)
{
    bool found = false;
    for (unsigned int i = 0; i < sizeof(path_controls) / sizeof(path_controls[0]); i++) {
        if (strcmp(path_controls[i].path, path))
            continue;
        bool control_found = false;
        for (unsigned int j = 0; j < 5; j++) {
            if (strcmp(route->pending[j].name, path_controls[i].name))
                continue;
            route->pending[j].value = path_controls[i].value;
            control_found = true;
        }
        assert(control_found);
        found = true;
    }
    assert(found);
}

static void audio_route_update_mixer(struct audio_route *route)
{
    if (route->require_receiver)
        assert(strcmp(route->pending[0].value, "Open"));
    memcpy(route->applied, route->pending, sizeof(route->applied));
    route->updates++;
}

PRODUCTION_FUNCTIONS

static void init(struct mindone_audio_device *device, struct audio_route *route)
{
    *route = (struct audio_route){
        .pending = {{"RCV Mux", "Open"}, {"LOL Mux", "Open"},
                    {"Ext_Speaker_Amp Switch", "0"}, {"HPL Mux", "Open"},
                    {"HPR Mux", "Open"}}
    };
    memcpy(route->applied, route->pending, sizeof(route->applied));
    *device = (struct mindone_audio_device){.route = route};
}

static void expect(struct mindone_audio_device *device)
{
    const struct control *controls = device->route->applied;
    bool speaker = device->out_ep_users[OUT_DEVICE_SPEAKER] > 0;
    bool receiver = device->out_ep_users[OUT_DEVICE_EARPIECE] > 0;
    bool headphone = device->out_ep_users[OUT_DEVICE_WIRED_HEADPHONE] > 0 ||
        device->out_ep_users[OUT_DEVICE_WIRED_HEADSET] > 0;
    assert((strcmp(controls[0].value, "Open") != 0) == (speaker || receiver));
    assert((strcmp(controls[1].value, "Playback") == 0) == speaker);
    assert((strcmp(controls[2].value, "1") == 0) == speaker);
    assert((strcmp(controls[3].value, "Audio Playback") == 0) == headphone);
    assert((strcmp(controls[4].value, "Audio Playback") == 0) == headphone);
    for (unsigned int i = 0; i < OUT_DEVICE_COUNT; i++)
        assert(device->out_ep_users[i] >= 0);
}

static void paired_owners(enum output_device held, enum output_device departing)
{
    struct audio_route route;
    struct mindone_audio_device device;
    init(&device, &route);
    endpoint_acquire(&device, departing);
    endpoint_acquire(&device, held);
    endpoint_acquire(&device, departing);
    expect(&device);
    unsigned int updates = route.updates;
    teardown_output_route(&device, departing);
    assert(route.updates == updates);
    expect(&device);
    route.require_receiver = held == OUT_DEVICE_SPEAKER || held == OUT_DEVICE_EARPIECE;
    teardown_output_route(&device, departing);
    expect(&device);
    if (held != departing) {
        updates = route.updates;
        teardown_output_route(&device, departing);
        assert(route.updates == updates);
        expect(&device);
    }
    route.require_receiver = false;
    teardown_output_route(&device, held);
    expect(&device);
    assert(device.out_ep_users[held] == 0);
}

static void shared_reroute(enum output_device held, enum output_device moving)
{
    struct audio_route route;
    struct mindone_audio_device device;
    init(&device, &route);
    endpoint_acquire(&device, held);
    apply_output_route(&device, OUT_DEVICE_NONE, moving);
    expect(&device);
    route.require_receiver = held == OUT_DEVICE_SPEAKER || held == OUT_DEVICE_EARPIECE;
    apply_output_route(&device, moving, OUT_DEVICE_HEADPHONE);
    expect(&device);
    apply_output_route(&device, OUT_DEVICE_HEADPHONE, moving);
    expect(&device);
    unsigned int updates = route.updates;
    apply_output_route(&device, moving, moving);
    assert(route.updates == updates);
    expect(&device);
    teardown_output_route(&device, moving);
    expect(&device);
    route.require_receiver = false;
    teardown_output_route(&device, held);
    expect(&device);
}

int main(void)
{
    const enum output_device devices[] = {OUT_DEVICE_SPEAKER, OUT_DEVICE_EARPIECE,
                                         OUT_DEVICE_WIRED_HEADPHONE, OUT_DEVICE_WIRED_HEADSET,
                                         OUT_DEVICE_BT_SCO};
    for (unsigned int i = 0; i < sizeof(devices) / sizeof(devices[0]); i++)
        for (unsigned int j = 0; j < sizeof(devices) / sizeof(devices[0]); j++)
            paired_owners(devices[i], devices[j]);
    shared_reroute(OUT_DEVICE_EARPIECE, OUT_DEVICE_SPEAKER);
    shared_reroute(OUT_DEVICE_SPEAKER, OUT_DEVICE_EARPIECE);
    shared_reroute(OUT_DEVICE_WIRED_HEADPHONE, OUT_DEVICE_WIRED_HEADSET);
    shared_reroute(OUT_DEVICE_WIRED_HEADSET, OUT_DEVICE_WIRED_HEADPHONE);
    puts("endpoints: shared receiver survives release and reroute in both directions; all final owners power down");
    return 0;
}
