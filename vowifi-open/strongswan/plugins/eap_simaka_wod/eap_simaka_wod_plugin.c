// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "eap_simaka_wod_plugin.h"
#include "eap_simaka_wod_proto.h"

#include <daemon.h>
#include <pthread.h>
#include <simaka_card.h>
#include <simaka_manager.h>
#include <stdio.h>
#include <string.h>
#include <utils/debug.h>

typedef struct private_eap_simaka_wod_card_t private_eap_simaka_wod_card_t;
typedef struct private_eap_simaka_wod_plugin_t private_eap_simaka_wod_plugin_t;

struct private_eap_simaka_wod_card_t {
	simaka_card_t card;
	const char *socket_path;
	int timeout_ms;
	pthread_mutex_t lock;
	bool has_auts;
	uint8_t last_rand[WOD_SIM_RAND_LEN];
	uint8_t last_auts[WOD_SIM_AUTS_LEN];
};

struct private_eap_simaka_wod_plugin_t {
	eap_simaka_wod_plugin_t public;
	private_eap_simaka_wod_card_t *card;
};

static void wipe_bytes(void *ptr, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)ptr;

	while (len--)
	{
		*p++ = 0;
	}
}

static bool id_to_imsi(identification_t *id, char *imsi, size_t cap)
{
	char nai[256];
	int n;

	if (!id)
	{
		return false;
	}
	n = snprintf(nai, sizeof(nai), "%Y", id);
	if (n <= 0 || (size_t)n >= sizeof(nai))
	{
		return false;
	}
	return wod_sim_extract_imsi(nai, imsi, cap);
}

METHOD(simaka_card_t, get_triplet, bool,
	private_eap_simaka_wod_card_t *this, identification_t *id,
	char rand[SIM_RAND_LEN], char sres[SIM_SRES_LEN], char kc[SIM_KC_LEN])
{
	char imsi[32];
	char req[256];
	char reply[512];
	int req_len;

	if (!id_to_imsi(id, imsi, sizeof(imsi)))
	{
		DBG1(DBG_IKE, "eap-simaka-wod: unable to extract IMSI from %Y", id);
		return FALSE;
	}
	req_len = wod_sim_format_eauth_req(req, sizeof(req), imsi,
									   (const uint8_t *)rand, NULL);
	if (req_len <= 0)
	{
		wipe_bytes(req, sizeof(req));
		return FALSE;
	}
	if (!wod_sim_exchange(this->socket_path, req, (size_t)req_len,
						  reply, sizeof(reply), this->timeout_ms))
	{
		wipe_bytes(req, sizeof(req));
		wipe_bytes(reply, sizeof(reply));
		DBG1(DBG_IKE, "eap-simaka-wod: socket exchange failed on %s",
			 this->socket_path);
		return FALSE;
	}
	if (wod_sim_parse_sim_response(reply, (uint8_t *)sres, (uint8_t *)kc) !=
		WOD_SIM_OK)
	{
		wipe_bytes(req, sizeof(req));
		wipe_bytes(reply, sizeof(reply));
		DBG1(DBG_IKE, "eap-simaka-wod: invalid SIM auth response");
		return FALSE;
	}
	wipe_bytes(req, sizeof(req));
	wipe_bytes(reply, sizeof(reply));
	return TRUE;
}

METHOD(simaka_card_t, get_quintuplet, status_t,
	private_eap_simaka_wod_card_t *this, identification_t *id,
	char rand[AKA_RAND_LEN], char autn[AKA_AUTN_LEN], char ck[AKA_CK_LEN],
	char ik[AKA_IK_LEN], char res[AKA_RES_MAX], int *res_len)
{
	char imsi[32];
	char req[256];
	char reply[512];
	uint8_t auts[WOD_SIM_AUTS_LEN] = {0};
	int req_len;
	wod_sim_result_t r;

	if (!id_to_imsi(id, imsi, sizeof(imsi)))
	{
		DBG1(DBG_IKE, "eap-simaka-wod: unable to extract IMSI from %Y", id);
		return FAILED;
	}
	req_len = wod_sim_format_eauth_req(req, sizeof(req), imsi,
									   (const uint8_t *)rand,
									   (const uint8_t *)autn);
	if (req_len <= 0)
	{
		wipe_bytes(req, sizeof(req));
		return FAILED;
	}
	if (!wod_sim_exchange(this->socket_path, req, (size_t)req_len,
						  reply, sizeof(reply), this->timeout_ms))
	{
		wipe_bytes(req, sizeof(req));
		wipe_bytes(reply, sizeof(reply));
		DBG1(DBG_IKE, "eap-simaka-wod: socket exchange failed on %s",
			 this->socket_path);
		return FAILED;
	}
	r = wod_sim_parse_aka_response(reply, (uint8_t *)ck, (uint8_t *)ik,
								   (uint8_t *)res, res_len, auts);
	wipe_bytes(req, sizeof(req));
	wipe_bytes(reply, sizeof(reply));
	if (r == WOD_SIM_OK)
	{
		wipe_bytes(auts, sizeof(auts));
		return SUCCESS;
	}
	if (r == WOD_SIM_RESYNC)
	{
		pthread_mutex_lock(&this->lock);
		memcpy(this->last_rand, rand, WOD_SIM_RAND_LEN);
		memcpy(this->last_auts, auts, WOD_SIM_AUTS_LEN);
		this->has_auts = true;
		pthread_mutex_unlock(&this->lock);
		wipe_bytes(auts, sizeof(auts));
		return INVALID_STATE;
	}
	wipe_bytes(auts, sizeof(auts));
	DBG1(DBG_IKE, "eap-simaka-wod: USIM AKA auth failed");
	return FAILED;
}

METHOD(simaka_card_t, resync, bool,
	private_eap_simaka_wod_card_t *this, identification_t *id,
	char rand[AKA_RAND_LEN], char auts[AKA_AUTS_LEN])
{
	bool ok = FALSE;

	(void)id;
	pthread_mutex_lock(&this->lock);
	if (this->has_auts && memcmp(this->last_rand, rand, WOD_SIM_RAND_LEN) == 0)
	{
		memcpy(auts, this->last_auts, WOD_SIM_AUTS_LEN);
		wipe_bytes(this->last_auts, sizeof(this->last_auts));
		wipe_bytes(this->last_rand, sizeof(this->last_rand));
		this->has_auts = false;
		ok = TRUE;
	}
	pthread_mutex_unlock(&this->lock);
	return ok;
}

static simaka_card_t *get_card(private_eap_simaka_wod_plugin_t *this)
{
	return &this->card->card;
}

METHOD(plugin_t, get_name, char*,
	private_eap_simaka_wod_plugin_t *this)
{
	(void)this;
	return "eap-simaka-wod";
}

METHOD(plugin_t, get_features, int,
	private_eap_simaka_wod_plugin_t *this, plugin_feature_t *features[])
{
	static plugin_feature_t f[] = {
		PLUGIN_CALLBACK(simaka_manager_register, get_card),
			PLUGIN_PROVIDE(CUSTOM, "aka-card"),
				PLUGIN_DEPENDS(CUSTOM, "aka-manager"),
		PLUGIN_CALLBACK(simaka_manager_register, get_card),
			PLUGIN_PROVIDE(CUSTOM, "sim-card"),
				PLUGIN_DEPENDS(CUSTOM, "sim-manager"),
	};

	(void)this;
	*features = f;
	return countof(f);
}

METHOD(plugin_t, destroy, void,
	private_eap_simaka_wod_plugin_t *this)
{
	if (this->card)
	{
		wipe_bytes(this->card->last_auts, sizeof(this->card->last_auts));
		wipe_bytes(this->card->last_rand, sizeof(this->card->last_rand));
		pthread_mutex_destroy(&this->card->lock);
		free(this->card);
	}
	free(this);
}

PLUGIN_DEFINE(eap_simaka_wod)
{
	private_eap_simaka_wod_plugin_t *this;
	private_eap_simaka_wod_card_t *card;

	INIT(card,
		.card = {
			.get_triplet = _get_triplet,
			.get_quintuplet = _get_quintuplet,
			.resync = _resync,
			.get_pseudonym = (void*)return_null,
			.set_pseudonym = (void*)nop,
			.get_reauth = (void*)return_null,
			.set_reauth = (void*)nop,
		},
		.socket_path = lib->settings->get_str(lib->settings,
											  "%s.plugins.eap-simaka-wod.socket",
											  WOD_SIM_DEFAULT_SOCKET, lib->ns),
		.timeout_ms = lib->settings->get_int(lib->settings,
											 "%s.plugins.eap-simaka-wod.timeout_ms",
											 WOD_SIM_DEFAULT_TIMEOUT_MS, lib->ns),
	);
	pthread_mutex_init(&card->lock, NULL);

	INIT(this,
		.public = {
			.plugin = {
				.get_name = _get_name,
				.get_features = _get_features,
				.destroy = _destroy,
			},
		},
		.card = card,
	);
	return &this->public.plugin;
}
