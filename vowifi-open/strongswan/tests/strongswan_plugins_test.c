// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "plugins/eap_simaka_wod/eap_simaka_wod_proto.h"
#include "plugins/wod_attr/wod_attr_store.h"

#include <arpa/inet.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void test_wod_attr_store(void)
{
	const uint8_t v4_1[4] = {10, 20, 30, 40};
	const uint8_t v4_2[4] = {10, 20, 30, 41};
	const uint8_t v6_1[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
							  0, 0, 0, 0, 0, 0, 0, 1};
	const uint8_t dns4[4] = {8, 8, 8, 8};
	const uint8_t dns6[16] = {0x20, 0x01, 0x48, 0x60, 0x48, 0x60, 0, 0,
							  0, 0, 0, 0, 0, 0, 0x88, 0x88};
	char out[WOD_ATTR_MAX_ADDRS][WOD_ATTR_ADDR_LEN];
	size_t n;
	uint32_t id;

	wod_attr_store_clear_all();

	assert(!wod_attr_store_add_raw(1, WOD_ATTR_PCSCF_V4, v4_1, 3));
	assert(!wod_attr_store_add_raw(1, WOD_ATTR_PCSCF_V6, v4_1, 4));
	assert(!wod_attr_store_add_raw(1, WOD_ATTR_KIND_COUNT, v4_1, 4));
	assert(!wod_attr_store_add_raw(1, WOD_ATTR_PCSCF_V4, NULL, 4));

	assert(wod_attr_store_add_raw(10, WOD_ATTR_PCSCF_V4, v4_1, 4));
	assert(wod_attr_store_add_raw(10, WOD_ATTR_PCSCF_V4, v4_1, 4));
	assert(wod_attr_store_add_raw(10, WOD_ATTR_PCSCF_V4, v4_2, 4));
	assert(wod_attr_store_add_raw(10, WOD_ATTR_PCSCF_V6, v6_1, 16));
	assert(wod_attr_store_add_raw(10, WOD_ATTR_DNS_V4, dns4, 4));
	assert(wod_attr_store_add_raw(10, WOD_ATTR_DNS_V6, dns6, 16));

	n = wod_attr_store_copy(10, WOD_ATTR_PCSCF_V4, out, WOD_ATTR_MAX_ADDRS);
	assert(n == 2);
	assert(strcmp(out[0], "10.20.30.40") == 0);
	assert(strcmp(out[1], "10.20.30.41") == 0);

	n = wod_attr_store_copy(10, WOD_ATTR_PCSCF_V6, out, WOD_ATTR_MAX_ADDRS);
	assert(n == 1 && strcmp(out[0], "2001:db8::1") == 0);

	n = wod_attr_store_copy(10, WOD_ATTR_DNS_V4, out, WOD_ATTR_MAX_ADDRS);
	assert(n == 1 && strcmp(out[0], "8.8.8.8") == 0);

	n = wod_attr_store_copy(10, WOD_ATTR_DNS_V6, out, WOD_ATTR_MAX_ADDRS);
	assert(n == 1 && strcmp(out[0], "2001:4860:4860::8888") == 0);

	wod_attr_store_rekey(10, 11);
	assert(wod_attr_store_copy(10, WOD_ATTR_PCSCF_V4, out, WOD_ATTR_MAX_ADDRS) == 0);
	n = wod_attr_store_copy(11, WOD_ATTR_PCSCF_V4, out, WOD_ATTR_MAX_ADDRS);
	assert(n == 2 && strcmp(out[0], "10.20.30.40") == 0);

	wod_attr_store_remove(11);
	assert(wod_attr_store_copy(11, WOD_ATTR_PCSCF_V4, out, WOD_ATTR_MAX_ADDRS) == 0);

	for (id = 1; id <= WOD_ATTR_MAX_SAS; id++)
	{
		assert(wod_attr_store_add_raw(id, WOD_ATTR_DNS_V4, dns4, 4));
	}
	assert(!wod_attr_store_add_raw(WOD_ATTR_MAX_SAS + 1, WOD_ATTR_DNS_V4, dns4, 4));
	wod_attr_store_remove(1);
	assert(wod_attr_store_add_raw(WOD_ATTR_MAX_SAS + 1, WOD_ATTR_DNS_V4, dns4, 4));
	wod_attr_store_clear_all();
}

typedef struct {
	int listen_fd;
	const char *expected_req;
	const char *reply;
	bool matched;
} mock_sim_server_t;

static void *mock_sim_server_thread(void *arg)
{
	mock_sim_server_t *srv = (mock_sim_server_t *)arg;
	int conn = accept(srv->listen_fd, NULL, NULL);
	char buf[512];
	ssize_t n;

	if (conn < 0)
	{
		return NULL;
	}
	memset(buf, 0, sizeof(buf));
	n = recv(conn, buf, sizeof(buf) - 1, 0);
	if (n > 0 && strcmp(buf, srv->expected_req) == 0)
	{
		srv->matched = true;
		if (srv->reply)
		{
			(void)send(conn, srv->reply, strlen(srv->reply) + 1, 0);
		}
	}
	close(conn);
	return NULL;
}

static bool run_socket_case(const char *req, size_t req_len,
							const char *reply_to_send,
							char *got_reply, size_t got_cap)
{
	char sock_path[96];
	struct sockaddr_un addr;
	int lfd;
	mock_sim_server_t srv;
	pthread_t th;
	bool ok;

	snprintf(sock_path, sizeof(sock_path), "/tmp/wod-sim-test-%d.sock", (int)getpid());
	unlink(sock_path);

	lfd = socket(AF_UNIX, SOCK_STREAM, 0);
	assert(lfd >= 0);
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);
	assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
	assert(listen(lfd, 2) == 0);

	srv.listen_fd = lfd;
	srv.expected_req = req;
	srv.reply = reply_to_send;
	srv.matched = false;
	assert(pthread_create(&th, NULL, mock_sim_server_thread, &srv) == 0);

	ok = wod_sim_exchange(sock_path, req, req_len, got_reply, got_cap, 2000);
	pthread_join(th, NULL);
	close(lfd);
	unlink(sock_path);
	assert(srv.matched);
	return ok;
}

static void test_eap_simaka_wod_proto(void)
{
	char imsi[32];
	uint8_t rand_b[WOD_SIM_RAND_LEN];
	uint8_t autn_b[WOD_SIM_AUTN_LEN];
	char req[256];
	char reply[512];
	int req_len;
	uint8_t ck[WOD_SIM_CK_LEN], ik[WOD_SIM_IK_LEN], res[WOD_SIM_RES_MAX], auts[WOD_SIM_AUTS_LEN];
	uint8_t sres[WOD_SIM_SRES_LEN], kc[WOD_SIM_KC_LEN];
	int res_len = 0;
	int i;

	assert(wod_sim_extract_imsi("0310260123456789@nai.epc.mnc260.mcc310.3gppnetwork.org", imsi, sizeof(imsi)));
	assert(strcmp(imsi, "310260123456789") == 0);
	assert(wod_sim_extract_imsi("1250019876543210@wlan.mnc001.mcc250.3gppnetwork.org", imsi, sizeof(imsi)));
	assert(strcmp(imsi, "250019876545432") != 0);
	assert(strcmp(imsi, "250019876543210") == 0);
	assert(wod_sim_extract_imsi("310260123456789", imsi, sizeof(imsi)));
	assert(strcmp(imsi, "310260123456789") == 0);
	assert(!wod_sim_extract_imsi("abc@example.com", imsi, sizeof(imsi)));
	assert(!wod_sim_extract_imsi("123", imsi, sizeof(imsi)));

	for (i = 0; i < 16; i++)
	{
		rand_b[i] = (uint8_t)(0x10 + i);
		autn_b[i] = (uint8_t)(0xa0 + i);
	}
	req_len = wod_sim_format_eauth_req(req, sizeof(req), "310260123456789", rand_b, autn_b);
	assert(req_len > 0);
	assert(strcmp(req, "ipseceauth=310260123456789,\"101112131415161718191A1B1C1D1E1F\",\"A0A1A2A3A4A5A6A7A8A9AAABACADAEAF\"") == 0);

	{
		const char *aka_ok =
			"ipseceauth:0,44,\"DB08010203040506070810111111111111111111111111111111111022222222222222222222222222222222\"";
		assert(run_socket_case(req, (size_t)req_len, aka_ok, reply, sizeof(reply)));
		assert(wod_sim_parse_aka_response(reply, ck, ik, res, &res_len, auts) == WOD_SIM_OK);
		assert(res_len == 8);
		assert(res[0] == 0x01 && res[7] == 0x08);
		assert(ck[0] == 0x11 && ck[15] == 0x11);
		assert(ik[0] == 0x22 && ik[15] == 0x22);
	}

	{
		const char *aka_resync =
			"ipseceauth:-2,16,\"DC0E0102030405060708090A0B0C0D0E\"";
		assert(run_socket_case(req, (size_t)req_len, aka_resync, reply, sizeof(reply)));
		assert(wod_sim_parse_aka_response(reply, ck, ik, res, &res_len, auts) == WOD_SIM_RESYNC);
		assert(auts[0] == 0x01 && auts[13] == 0x0e);
	}

	assert(wod_sim_parse_aka_response("ipseceauth:-1,4,\"DB020102\"", ck, ik, res, &res_len, auts) == WOD_SIM_ERR);
	assert(wod_sim_parse_aka_response("ipseceauth:0,3,\"DB0801\"", ck, ik, res, &res_len, auts) == WOD_SIM_ERR);
	assert(wod_sim_parse_aka_response("bogus", ck, ik, res, &res_len, auts) == WOD_SIM_ERR);

	req_len = wod_sim_format_eauth_req(req, sizeof(req), "310260123456789", rand_b, NULL);
	assert(req_len > 0);
	assert(strcmp(req, "ipseceauth=310260123456789,\"101112131415161718191A1B1C1D1E1F\"") == 0);

	{
		const char *sim_tlv = "ipseceauth:0,14,\"04AABBCCDD081122334455667788\"";
		assert(run_socket_case(req, (size_t)req_len, sim_tlv, reply, sizeof(reply)));
		assert(wod_sim_parse_sim_response(reply, sres, kc) == WOD_SIM_OK);
		assert(sres[0] == 0xaa && sres[3] == 0xdd);
		assert(kc[0] == 0x11 && kc[7] == 0x88);
	}

	{
		const char *sim_raw = "ipseceauth:0,12,\"01020304A1A2A3A4A5A6A7A8\"";
		assert(wod_sim_parse_sim_response(sim_raw, sres, kc) == WOD_SIM_OK);
		assert(sres[0] == 0x01 && sres[3] == 0x04);
		assert(kc[0] == 0xa1 && kc[7] == 0xa8);
	}

	assert(wod_sim_parse_sim_response("ipseceauth:-1,12,\"01020304A1A2A3A4A5A6A7A8\"", sres, kc) == WOD_SIM_ERR);
	assert(!wod_sim_exchange("/tmp/nonexistent-wod-sim.sock", req, (size_t)req_len, reply, sizeof(reply), 200));
}

int main(void)
{
	test_wod_attr_store();
	test_eap_simaka_wod_proto();
	printf("PASS strongswan_plugins_test (wod_attr_store + eap_simaka_wod_proto)\n");
	return 0;
}
