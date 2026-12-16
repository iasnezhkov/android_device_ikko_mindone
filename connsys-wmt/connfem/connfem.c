// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "connfem.h"

#include <stddef.h>
#include <stdlib.h>

#define CONNFEM_EXPORT __attribute__((visibility("default")))

#define CONNFEM_ERR_INVALID (-1)
#define CONNFEM_ERR_NOT_READY (-2)
#define CONNFEM_SUBSYS_NONE 0U
#define CONNFEM_SUBSYS_WIFI 1U
#define CONNFEM_SUBSYS_BT 2U
#define CONNFEM_MAX_CONTAINER_BYTES (16U * 1024U * 1024U)
#define CONNFEM_MAX_CONTAINER_ENTRIES 65536U

_Static_assert(offsetof(struct cfm_container, cnt) == 0, "cfm_container.cnt offset");
_Static_assert(offsetof(struct cfm_container, entry_sz) == 4, "cfm_container.entry_sz offset");
_Static_assert(offsetof(struct cfm_container, entry) == 8, "cfm_container.entry offset");

CONNFEM_EXPORT bool connfem_is_available(uint32_t ctx) {
    (void)ctx;
    return false;
}

CONNFEM_EXPORT int connfem_epaelna_get_fem_info(void *fem_info) {
    if (fem_info == NULL) {
        return CONNFEM_ERR_INVALID;
    }
    return CONNFEM_ERR_NOT_READY;
}

CONNFEM_EXPORT int connfem_epaelna_get_flags_names(uint32_t subsys, uint32_t *num, char ***names) {
    if (num == NULL || names == NULL) {
        return CONNFEM_ERR_INVALID;
    }
    *num = 0;
    *names = NULL;
    if (subsys != CONNFEM_SUBSYS_NONE && subsys != CONNFEM_SUBSYS_WIFI &&
        subsys != CONNFEM_SUBSYS_BT) {
        return CONNFEM_ERR_INVALID;
    }
    return CONNFEM_ERR_NOT_READY;
}

CONNFEM_EXPORT struct cfm_container *cfm_container_alloc(uint32_t cnt, uint32_t entry_sz) {
    size_t count = (size_t)cnt;
    size_t stride = (size_t)entry_sz;
    if (count > CONNFEM_MAX_CONTAINER_ENTRIES) {
        return NULL;
    }
    if (stride != 0 && count > (CONNFEM_MAX_CONTAINER_BYTES - sizeof(struct cfm_container)) / stride) {
        return NULL;
    }
    size_t payload = count * stride;
    size_t total = sizeof(struct cfm_container) + payload;
    struct cfm_container *container = (struct cfm_container *)calloc(1, total);
    if (container == NULL) {
        return NULL;
    }
    container->cnt = cnt;
    container->entry_sz = entry_sz;
    return container;
}

CONNFEM_EXPORT void cfm_container_free(struct cfm_container *container) {
    free(container);
}

CONNFEM_EXPORT void *cfm_container_entry(struct cfm_container *container, uint32_t index) {
    if (container == NULL || index >= container->cnt) {
        return NULL;
    }
    size_t offset = (size_t)index * (size_t)container->entry_sz;
    return container->entry + offset;
}

CONNFEM_EXPORT void **cfm_container_entries(struct cfm_container *container) {
    if (container == NULL || container->cnt == 0 ||
        container->cnt > CONNFEM_MAX_CONTAINER_ENTRIES) {
        return NULL;
    }
    void **entries = (void **)calloc((size_t)container->cnt, sizeof(void *));
    if (entries == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < container->cnt; i++) {
        entries[i] = cfm_container_entry(container, i);
    }
    return entries;
}

CONNFEM_EXPORT void cfm_container_entries_free(void **entries) {
    free(entries);
}
