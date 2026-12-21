// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef WOD_ATTR_PLUGIN_H_
#define WOD_ATTR_PLUGIN_H_

#include <plugins/plugin.h>
#include <stdint.h>

typedef struct wod_attr_plugin_t wod_attr_plugin_t;
typedef struct vici_builder_t vici_builder_t;

struct wod_attr_plugin_t {
	plugin_t plugin;
};

void wod_attr_vici_list(vici_builder_t *b, uint32_t unique_id);

#endif
