// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef EAP_SIMAKA_WOD_PROTO_H_
#define EAP_SIMAKA_WOD_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WOD_SIM_DEFAULT_SOCKET "/dev/socket/wod_sim"
#define WOD_SIM_DEFAULT_TIMEOUT_MS 10000
#define WOD_SIM_RAND_LEN 16
#define WOD_SIM_AUTN_LEN 16
#define WOD_SIM_AUTS_LEN 14
#define WOD_SIM_CK_LEN 16
#define WOD_SIM_IK_LEN 16
#define WOD_SIM_RES_MAX 16
#define WOD_SIM_SRES_LEN 4
#define WOD_SIM_KC_LEN 8

typedef enum {
	WOD_SIM_OK = 0,
	WOD_SIM_RESYNC = 1,
	WOD_SIM_ERR = -1,
} wod_sim_result_t;

bool wod_sim_extract_imsi(const char *nai, char *imsi_out, size_t imsi_cap);
int wod_sim_format_eauth_req(char *buf, size_t cap, const char *imsi,
							 const uint8_t rand_bytes[WOD_SIM_RAND_LEN],
							 const uint8_t *autn_bytes);
wod_sim_result_t wod_sim_parse_aka_response(const char *reply,
											uint8_t ck[WOD_SIM_CK_LEN],
											uint8_t ik[WOD_SIM_IK_LEN],
											uint8_t res[WOD_SIM_RES_MAX],
											int *res_len,
											uint8_t auts[WOD_SIM_AUTS_LEN]);
wod_sim_result_t wod_sim_parse_sim_response(const char *reply,
											uint8_t sres[WOD_SIM_SRES_LEN],
											uint8_t kc[WOD_SIM_KC_LEN]);
bool wod_sim_exchange(const char *socket_path, const char *req, size_t req_len,
					  char *reply, size_t reply_cap, int timeout_ms);

#endif
