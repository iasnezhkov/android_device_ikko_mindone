// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "connfem.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

int main(void) {
    assert(!connfem_is_available(0));
    assert(!connfem_is_available(1));
    assert(!connfem_is_available(2));

    uint8_t dummy_info[64];
    memset(dummy_info, 0, sizeof(dummy_info));
    assert(connfem_epaelna_get_fem_info(NULL) == -1);
    assert(connfem_epaelna_get_fem_info(dummy_info) == -2);

    uint32_t num = 99;
    char **names = (char **)(uintptr_t)0x1;
    assert(connfem_epaelna_get_flags_names(1, NULL, &names) == -1);
    assert(connfem_epaelna_get_flags_names(1, &num, NULL) == -1);
    assert(connfem_epaelna_get_flags_names(0, &num, &names) == -2);
    assert(num == 0);
    assert(names == NULL);

    num = 5;
    names = (char **)(uintptr_t)0x1;
    assert(connfem_epaelna_get_flags_names(3, &num, &names) == -1);
    assert(num == 0);
    assert(names == NULL);

    num = 7;
    names = (char **)(uintptr_t)0x1;
    assert(connfem_epaelna_get_flags_names(1, &num, &names) == -2);
    assert(num == 0);
    assert(names == NULL);

    num = 8;
    names = (char **)(uintptr_t)0x1;
    assert(connfem_epaelna_get_flags_names(2, &num, &names) == -2);
    assert(num == 0);
    assert(names == NULL);

    assert(cfm_container_alloc(UINT32_MAX, UINT32_MAX) == NULL);
    assert(cfm_container_alloc(UINT32_MAX, 0) == NULL);
    assert(cfm_container_alloc(65537U, 0) == NULL);

    struct cfm_container *zero_stride = cfm_container_alloc(4, 0);
    assert(zero_stride != NULL);
    assert(zero_stride->cnt == 4);
    assert(zero_stride->entry_sz == 0);
    void **zero_table = cfm_container_entries(zero_stride);
    assert(zero_table != NULL);
    for (uint32_t i = 0; i < 4; i++) {
        assert(zero_table[i] == cfm_container_entry(zero_stride, i));
    }
    cfm_container_entries_free(zero_table);
    cfm_container_free(zero_stride);

    struct cfm_container *c = cfm_container_alloc(4, 16);
    assert(c != NULL);
    assert(c->cnt == 4);
    assert(c->entry_sz == 16);
    for (uint32_t i = 0; i < 4; i++) {
        uint8_t *slot = (uint8_t *)cfm_container_entry(c, i);
        assert(slot != NULL);
        for (size_t j = 0; j < 16; j++) {
            assert(slot[j] == 0);
        }
        slot[0] = (uint8_t)(i + 10);
    }
    assert(cfm_container_entry(c, 4) == NULL);
    assert(cfm_container_entry(NULL, 0) == NULL);

    void **table = cfm_container_entries(c);
    assert(table != NULL);
    for (uint32_t i = 0; i < 4; i++) {
        assert(table[i] == cfm_container_entry(c, i));
        assert(((uint8_t *)table[i])[0] == (uint8_t)(i + 10));
    }
    cfm_container_entries_free(table);
    cfm_container_entries_free(NULL);
    cfm_container_free(c);
    cfm_container_free(NULL);

    struct cfm_container *empty = cfm_container_alloc(0, 8);
    assert(empty != NULL);
    assert(cfm_container_entries(empty) == NULL);
    assert(cfm_container_entry(empty, 0) == NULL);
    cfm_container_free(empty);

    return 0;
}
