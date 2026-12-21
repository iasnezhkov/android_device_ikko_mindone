// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef WOD_ATTR_STORE_H_
#define WOD_ATTR_STORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WOD_ATTR_MAX_SAS 16
#define WOD_ATTR_MAX_ADDRS 8
#define WOD_ATTR_ADDR_LEN 46

typedef enum {
	WOD_ATTR_PCSCF_V4 = 0,
	WOD_ATTR_PCSCF_V6 = 1,
	WOD_ATTR_DNS_V4 = 2,
	WOD_ATTR_DNS_V6 = 3,
	WOD_ATTR_KIND_COUNT = 4,
} wod_attr_kind_t;

bool wod_attr_store_add_raw(uint32_t unique_id, wod_attr_kind_t kind,
							const uint8_t *bytes, size_t len);
size_t wod_attr_store_copy(uint32_t unique_id, wod_attr_kind_t kind,
						   char out[][WOD_ATTR_ADDR_LEN], size_t max_out);
void wod_attr_store_rekey(uint32_t old_unique_id, uint32_t new_unique_id);
void wod_attr_store_remove(uint32_t unique_id);
void wod_attr_store_clear_all(void);

#endif
