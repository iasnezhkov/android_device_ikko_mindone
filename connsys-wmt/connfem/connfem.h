// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef MINDONE_CONNSYS_CONNFEM_H
#define MINDONE_CONNSYS_CONNFEM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct cfm_container {
    uint32_t cnt;
    uint32_t entry_sz;
    uint8_t entry[];
};

bool connfem_is_available(uint32_t ctx);
int connfem_epaelna_get_fem_info(void *fem_info);
int connfem_epaelna_get_flags_names(uint32_t subsys, uint32_t *num, char ***names);

struct cfm_container *cfm_container_alloc(uint32_t cnt, uint32_t entry_sz);
void cfm_container_free(struct cfm_container *container);
void *cfm_container_entry(struct cfm_container *container, uint32_t index);
void **cfm_container_entries(struct cfm_container *container);
void cfm_container_entries_free(void **entries);

#ifdef __cplusplus
}
#endif

#endif
