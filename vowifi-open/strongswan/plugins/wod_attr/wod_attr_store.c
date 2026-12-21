// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "wod_attr_store.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <string.h>

typedef struct {
	bool in_use;
	uint32_t unique_id;
	size_t count[WOD_ATTR_KIND_COUNT];
	char addrs[WOD_ATTR_KIND_COUNT][WOD_ATTR_MAX_ADDRS][WOD_ATTR_ADDR_LEN];
} wod_attr_sa_entry_t;

static pthread_mutex_t g_wod_attr_lock = PTHREAD_MUTEX_INITIALIZER;
static wod_attr_sa_entry_t g_wod_attr_entries[WOD_ATTR_MAX_SAS];

static wod_attr_sa_entry_t *find_entry_locked(uint32_t unique_id)
{
	size_t i;

	for (i = 0; i < WOD_ATTR_MAX_SAS; i++)
	{
		if (g_wod_attr_entries[i].in_use &&
			g_wod_attr_entries[i].unique_id == unique_id)
		{
			return &g_wod_attr_entries[i];
		}
	}
	return NULL;
}

static wod_attr_sa_entry_t *alloc_entry_locked(uint32_t unique_id)
{
	size_t i;
	wod_attr_sa_entry_t *entry = find_entry_locked(unique_id);

	if (entry)
	{
		return entry;
	}
	for (i = 0; i < WOD_ATTR_MAX_SAS; i++)
	{
		if (!g_wod_attr_entries[i].in_use)
		{
			memset(&g_wod_attr_entries[i], 0, sizeof(g_wod_attr_entries[i]));
			g_wod_attr_entries[i].in_use = true;
			g_wod_attr_entries[i].unique_id = unique_id;
			return &g_wod_attr_entries[i];
		}
	}
	return NULL;
}

bool wod_attr_store_add_raw(uint32_t unique_id, wod_attr_kind_t kind,
							const uint8_t *bytes, size_t len)
{
	int family;
	size_t expected_len;
	char formatted[WOD_ATTR_ADDR_LEN] = {0};
	wod_attr_sa_entry_t *entry;
	size_t i;

	if (!bytes || kind < 0 || kind >= WOD_ATTR_KIND_COUNT)
	{
		return false;
	}
	if (kind == WOD_ATTR_PCSCF_V4 || kind == WOD_ATTR_DNS_V4)
	{
		family = AF_INET;
		expected_len = 4;
	}
	else
	{
		family = AF_INET6;
		expected_len = 16;
	}
	if (len != expected_len)
	{
		return false;
	}
	if (!inet_ntop(family, bytes, formatted, sizeof(formatted)))
	{
		return false;
	}

	pthread_mutex_lock(&g_wod_attr_lock);
	entry = alloc_entry_locked(unique_id);
	if (!entry)
	{
		pthread_mutex_unlock(&g_wod_attr_lock);
		return false;
	}
	for (i = 0; i < entry->count[kind]; i++)
	{
		if (strcmp(entry->addrs[kind][i], formatted) == 0)
		{
			pthread_mutex_unlock(&g_wod_attr_lock);
			return true;
		}
	}
	if (entry->count[kind] < WOD_ATTR_MAX_ADDRS)
	{
		size_t idx = entry->count[kind]++;
		memcpy(entry->addrs[kind][idx], formatted, WOD_ATTR_ADDR_LEN);
		entry->addrs[kind][idx][WOD_ATTR_ADDR_LEN - 1] = '\0';
	}
	pthread_mutex_unlock(&g_wod_attr_lock);
	return true;
}

size_t wod_attr_store_copy(uint32_t unique_id, wod_attr_kind_t kind,
						   char out[][WOD_ATTR_ADDR_LEN], size_t max_out)
{
	wod_attr_sa_entry_t *entry;
	size_t count = 0;
	size_t i;

	if (!out || max_out == 0 || kind < 0 || kind >= WOD_ATTR_KIND_COUNT)
	{
		return 0;
	}
	pthread_mutex_lock(&g_wod_attr_lock);
	entry = find_entry_locked(unique_id);
	if (entry)
	{
		count = entry->count[kind];
		if (count > max_out)
		{
			count = max_out;
		}
		for (i = 0; i < count; i++)
		{
			memcpy(out[i], entry->addrs[kind][i], WOD_ATTR_ADDR_LEN);
			out[i][WOD_ATTR_ADDR_LEN - 1] = '\0';
		}
	}
	pthread_mutex_unlock(&g_wod_attr_lock);
	return count;
}

void wod_attr_store_rekey(uint32_t old_unique_id, uint32_t new_unique_id)
{
	wod_attr_sa_entry_t *old_entry;
	wod_attr_sa_entry_t *existing_new;

	if (old_unique_id == new_unique_id)
	{
		return;
	}
	pthread_mutex_lock(&g_wod_attr_lock);
	old_entry = find_entry_locked(old_unique_id);
	if (old_entry)
	{
		existing_new = find_entry_locked(new_unique_id);
		if (existing_new)
		{
			memset(existing_new, 0, sizeof(*existing_new));
		}
		old_entry->unique_id = new_unique_id;
	}
	pthread_mutex_unlock(&g_wod_attr_lock);
}

void wod_attr_store_remove(uint32_t unique_id)
{
	wod_attr_sa_entry_t *entry;

	pthread_mutex_lock(&g_wod_attr_lock);
	entry = find_entry_locked(unique_id);
	if (entry)
	{
		memset(entry, 0, sizeof(*entry));
	}
	pthread_mutex_unlock(&g_wod_attr_lock);
}

void wod_attr_store_clear_all(void)
{
	pthread_mutex_lock(&g_wod_attr_lock);
	memset(g_wod_attr_entries, 0, sizeof(g_wod_attr_entries));
	pthread_mutex_unlock(&g_wod_attr_lock);
}
