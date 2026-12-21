// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "wod_attr_plugin.h"
#include "wod_attr_store.h"

#include <attributes/attribute_handler.h>
#include <bus/listeners/listener.h>
#include <daemon.h>
#include <networking/host.h>
#include <plugins/vici/vici_builder.h>
#include <utils/debug.h>

typedef struct private_wod_attr_plugin_t private_wod_attr_plugin_t;

struct private_wod_attr_plugin_t {
	wod_attr_plugin_t public;
	attribute_handler_t handler;
	listener_t listener;
};

typedef struct {
	enumerator_t public;
	configuration_attribute_type_t types[4];
	int count;
	int index;
} wod_attr_enum_t;

METHOD(enumerator_t, enumerate_attrs, bool,
	wod_attr_enum_t *this, va_list args)
{
	configuration_attribute_type_t *type;
	chunk_t *data;

	VA_ARGS_VGET(args, type, data);
	if (this->index < this->count)
	{
		*type = this->types[this->index++];
		*data = chunk_empty;
		return TRUE;
	}
	return FALSE;
}

CALLBACK(match_family, bool,
	host_t *host, va_list args)
{
	int family;

	VA_ARGS_VGET(args, family);
	return host->get_family(host) == family;
}

METHOD(attribute_handler_t, handle_attr, bool,
	attribute_handler_t *handler, ike_sa_t *ike_sa,
	configuration_attribute_type_t type, chunk_t data)
{
	wod_attr_kind_t kind;

	(void)handler;
	if (!ike_sa)
	{
		return FALSE;
	}
	switch (type)
	{
		case P_CSCF_IP4_ADDRESS:
			kind = WOD_ATTR_PCSCF_V4;
			break;
		case P_CSCF_IP6_ADDRESS:
			kind = WOD_ATTR_PCSCF_V6;
			break;
		case INTERNAL_IP4_DNS:
			kind = WOD_ATTR_DNS_V4;
			break;
		case INTERNAL_IP6_DNS:
			kind = WOD_ATTR_DNS_V6;
			break;
		default:
			return FALSE;
	}
	return wod_attr_store_add_raw(ike_sa->get_unique_id(ike_sa), kind,
								  data.ptr, data.len);
}

METHOD(attribute_handler_t, release_attr, void,
	attribute_handler_t *handler, ike_sa_t *ike_sa,
	configuration_attribute_type_t type, chunk_t data)
{
	(void)handler;
	(void)ike_sa;
	(void)type;
	(void)data;
}

METHOD(attribute_handler_t, create_attribute_enumerator, enumerator_t *,
	attribute_handler_t *handler, ike_sa_t *ike_sa, linked_list_t *vips)
{
	wod_attr_enum_t *enumerator;
	bool has_v4;
	bool has_v6;

	(void)handler;
	if (!ike_sa || ike_sa->get_version(ike_sa) == IKEV1 || !vips)
	{
		return enumerator_create_empty();
	}

	INIT(enumerator,
		.public = {
			.enumerate = enumerator_enumerate_default,
			.venumerate = _enumerate_attrs,
			.destroy = (void*)free,
		},
	);
	has_v4 = vips->find_first(vips, match_family, NULL, AF_INET);
	has_v6 = vips->find_first(vips, match_family, NULL, AF_INET6);
	if (has_v4)
	{
		enumerator->types[enumerator->count++] = P_CSCF_IP4_ADDRESS;
		enumerator->types[enumerator->count++] = INTERNAL_IP4_DNS;
	}
	if (has_v6)
	{
		enumerator->types[enumerator->count++] = P_CSCF_IP6_ADDRESS;
		enumerator->types[enumerator->count++] = INTERNAL_IP6_DNS;
	}
	return &enumerator->public;
}

METHOD(listener_t, ike_state_change, bool,
	listener_t *listener, ike_sa_t *ike_sa, ike_sa_state_t state)
{
	(void)listener;
	if (ike_sa && state == IKE_DESTROYING)
	{
		wod_attr_store_remove(ike_sa->get_unique_id(ike_sa));
	}
	return TRUE;
}

METHOD(listener_t, ike_updown, bool,
	listener_t *listener, ike_sa_t *ike_sa, bool up)
{
	(void)listener;
	if (!up && ike_sa)
	{
		wod_attr_store_remove(ike_sa->get_unique_id(ike_sa));
	}
	return TRUE;
}

METHOD(listener_t, ike_rekey, bool,
	listener_t *listener, ike_sa_t *old_sa, ike_sa_t *new_sa)
{
	(void)listener;
	if (old_sa && new_sa)
	{
		wod_attr_store_rekey(old_sa->get_unique_id(old_sa),
							 new_sa->get_unique_id(new_sa));
	}
	return TRUE;
}

static void list_one_kind(vici_builder_t *b, uint32_t unique_id,
						  wod_attr_kind_t kind, char *key)
{
	char addrs[WOD_ATTR_MAX_ADDRS][WOD_ATTR_ADDR_LEN];
	size_t count = wod_attr_store_copy(unique_id, kind, addrs, WOD_ATTR_MAX_ADDRS);
	size_t i;

	if (count == 0)
	{
		return;
	}
	b->begin_list(b, key);
	for (i = 0; i < count; i++)
	{
		b->add_li(b, "%s", addrs[i]);
	}
	b->end_list(b);
}

void wod_attr_vici_list(vici_builder_t *b, uint32_t unique_id)
{
	if (!b)
	{
		return;
	}
	list_one_kind(b, unique_id, WOD_ATTR_PCSCF_V4, "pcscf-v4");
	list_one_kind(b, unique_id, WOD_ATTR_PCSCF_V6, "pcscf-v6");
	list_one_kind(b, unique_id, WOD_ATTR_DNS_V4, "dns-v4");
	list_one_kind(b, unique_id, WOD_ATTR_DNS_V6, "dns-v6");
}

METHOD(plugin_t, get_name, char*,
	private_wod_attr_plugin_t *this)
{
	(void)this;
	return "wod-attr";
}

static bool plugin_cb(private_wod_attr_plugin_t *this,
					  plugin_feature_t *feature, bool reg, void *cb_data)
{
	(void)feature;
	(void)cb_data;
	if (reg)
	{
		charon->attributes->add_handler(charon->attributes, &this->handler);
		charon->bus->add_listener(charon->bus, &this->listener);
	}
	else
	{
		charon->bus->remove_listener(charon->bus, &this->listener);
		charon->attributes->remove_handler(charon->attributes, &this->handler);
		wod_attr_store_clear_all();
	}
	return TRUE;
}

METHOD(plugin_t, get_features, int,
	private_wod_attr_plugin_t *this, plugin_feature_t *features[])
{
	static plugin_feature_t f[] = {
		PLUGIN_CALLBACK((plugin_feature_callback_t)plugin_cb, NULL),
			PLUGIN_PROVIDE(CUSTOM, "wod-attr"),
	};

	(void)this;
	*features = f;
	return countof(f);
}

METHOD(plugin_t, destroy, void,
	private_wod_attr_plugin_t *this)
{
	free(this);
}

PLUGIN_DEFINE(wod_attr)
{
	private_wod_attr_plugin_t *this;

	INIT(this,
		.public = {
			.plugin = {
				.get_name = _get_name,
				.get_features = _get_features,
				.destroy = _destroy,
			},
		},
		.handler = {
			.handle = _handle_attr,
			.release = _release_attr,
			.create_attribute_enumerator = _create_attribute_enumerator,
		},
		.listener = {
			.ike_state_change = _ike_state_change,
			.ike_updown = _ike_updown,
			.ike_rekey = _ike_rekey,
		},
	);
	return &this->public.plugin;
}
