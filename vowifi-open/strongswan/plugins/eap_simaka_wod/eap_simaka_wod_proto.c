// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "eap_simaka_wod_proto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void wipe_bytes(void *ptr, size_t len)
{
	volatile uint8_t *p = (volatile uint8_t *)ptr;

	while (len--)
	{
		*p++ = 0;
	}
}

static void encode_hex_upper(const uint8_t *src, size_t len, char *dst)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t i;

	for (i = 0; i < len; i++)
	{
		dst[i * 2] = hex[(src[i] >> 4) & 0x0f];
		dst[i * 2 + 1] = hex[src[i] & 0x0f];
	}
	dst[len * 2] = '\0';
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return 10 + (c - 'a');
	}
	if (c >= 'A' && c <= 'F')
	{
		return 10 + (c - 'A');
	}
	return -1;
}

static int decode_hex(const char *src, uint8_t *dst, size_t dst_cap)
{
	size_t slen;
	size_t i;

	if (!src || !dst)
	{
		return -1;
	}
	slen = strlen(src);
	if (slen == 0 || (slen % 2) != 0 || (slen / 2) > dst_cap)
	{
		return -1;
	}
	for (i = 0; i < slen; i += 2)
	{
		int hi = hex_nibble(src[i]);
		int lo = hex_nibble(src[i + 1]);
		if (hi < 0 || lo < 0)
		{
			return -1;
		}
		dst[i / 2] = (uint8_t)((hi << 4) | lo);
	}
	return (int)(slen / 2);
}

bool wod_sim_extract_imsi(const char *nai, char *imsi_out, size_t imsi_cap)
{
	const char *at;
	size_t len;
	const char *start;
	size_t i;

	if (!nai || !imsi_out || imsi_cap < 16)
	{
		return false;
	}
	at = strchr(nai, '@');
	len = at ? (size_t)(at - nai) : strlen(nai);
	start = nai;
	if (at != NULL && (len == 15 || len == 16) &&
		(start[0] == '0' || start[0] == '1' || start[0] == '6'))
	{
		start++;
		len--;
	}
	if (len < 6 || len > 15 || len + 1 > imsi_cap)
	{
		return false;
	}
	for (i = 0; i < len; i++)
	{
		if (!isdigit((unsigned char)start[i]))
		{
			return false;
		}
	}
	memcpy(imsi_out, start, len);
	imsi_out[len] = '\0';
	return true;
}

int wod_sim_format_eauth_req(char *buf, size_t cap, const char *imsi,
							 const uint8_t rand_bytes[WOD_SIM_RAND_LEN],
							 const uint8_t *autn_bytes)
{
	char rand_hex[WOD_SIM_RAND_LEN * 2 + 1];
	char autn_hex[WOD_SIM_AUTN_LEN * 2 + 1];
	int n;

	if (!buf || cap == 0 || !imsi || !imsi[0] || !rand_bytes)
	{
		return -1;
	}
	encode_hex_upper(rand_bytes, WOD_SIM_RAND_LEN, rand_hex);
	if (autn_bytes)
	{
		encode_hex_upper(autn_bytes, WOD_SIM_AUTN_LEN, autn_hex);
		n = snprintf(buf, cap, "ipseceauth=%s,\"%s\",\"%s\"",
					 imsi, rand_hex, autn_hex);
	}
	else
	{
		n = snprintf(buf, cap, "ipseceauth=%s,\"%s\"", imsi, rand_hex);
	}
	if (n < 0 || (size_t)n >= cap)
	{
		return -1;
	}
	return n + 1;
}

static bool parse_eauth_envelope(const char *reply, int *status_out,
								 uint32_t *decl_len_out, uint8_t *raw_out,
								 size_t raw_cap, int *raw_len_out)
{
	const char *p;
	char *end;
	long st;
	unsigned long dlen;
	char hex_buf[512];
	size_t hlen;
	int decoded;

	if (!reply || !status_out || !decl_len_out || !raw_out || !raw_len_out)
	{
		return false;
	}
	if (strncmp(reply, "ipseceauth:", 11) != 0)
	{
		return false;
	}
	p = reply + 11;
	errno = 0;
	st = strtol(p, &end, 10);
	if (errno != 0 || end == p || *end != ',')
	{
		return false;
	}
	p = end + 1;
	errno = 0;
	dlen = strtoul(p, &end, 10);
	if (errno != 0 || end == p || *end != ',')
	{
		return false;
	}
	p = end + 1;
	while (*p == ' ' || *p == '\t')
	{
		p++;
	}
	if (*p == '"')
	{
		const char *q;
		p++;
		q = strchr(p, '"');
		if (!q)
		{
			return false;
		}
		hlen = (size_t)(q - p);
	}
	else
	{
		hlen = strlen(p);
		while (hlen > 0 && (p[hlen - 1] == '\r' || p[hlen - 1] == '\n' ||
							p[hlen - 1] == ' '))
		{
			hlen--;
		}
	}
	if (hlen == 0 || hlen >= sizeof(hex_buf))
	{
		return false;
	}
	memcpy(hex_buf, p, hlen);
	hex_buf[hlen] = '\0';
	decoded = decode_hex(hex_buf, raw_out, raw_cap);
	wipe_bytes(hex_buf, sizeof(hex_buf));
	if (decoded <= 0)
	{
		wipe_bytes(raw_out, raw_cap);
		return false;
	}
	if (dlen != 0 && dlen != (unsigned long)decoded &&
		dlen != (unsigned long)hlen)
	{
		wipe_bytes(raw_out, raw_cap);
		return false;
	}
	*status_out = (int)st;
	*decl_len_out = (uint32_t)dlen;
	*raw_len_out = decoded;
	return true;
}

wod_sim_result_t wod_sim_parse_aka_response(const char *reply,
											uint8_t ck[WOD_SIM_CK_LEN],
											uint8_t ik[WOD_SIM_IK_LEN],
											uint8_t res[WOD_SIM_RES_MAX],
											int *res_len,
											uint8_t auts[WOD_SIM_AUTS_LEN])
{
	int status = -1;
	uint32_t decl_len = 0;
	uint8_t raw[256] = {0};
	int raw_len = 0;
	size_t pos;
	uint8_t rlen;
	uint8_t cklen;
	uint8_t iklen;
	wod_sim_result_t ret = WOD_SIM_ERR;

	if (!ck || !ik || !res || !res_len || !auts)
	{
		return WOD_SIM_ERR;
	}
	if (!parse_eauth_envelope(reply, &status, &decl_len, raw, sizeof(raw),
							  &raw_len))
	{
		goto out;
	}
	if (raw[0] == 0xDC)
	{
		if (raw_len < 2 + WOD_SIM_AUTS_LEN || raw[1] != WOD_SIM_AUTS_LEN)
		{
			goto out;
		}
		memcpy(auts, raw + 2, WOD_SIM_AUTS_LEN);
		ret = WOD_SIM_RESYNC;
		goto out;
	}
	if (status != 0)
	{
		goto out;
	}
	if (raw[0] != 0xDB || raw_len < 4)
	{
		goto out;
	}
	pos = 1;
	rlen = raw[pos++];
	if (rlen < 4 || rlen > WOD_SIM_RES_MAX ||
		pos + rlen + 1 > (size_t)raw_len)
	{
		goto out;
	}
	memcpy(res, raw + pos, rlen);
	*res_len = (int)rlen;
	pos += rlen;

	cklen = raw[pos++];
	if (cklen != WOD_SIM_CK_LEN || pos + cklen + 1 > (size_t)raw_len)
	{
		wipe_bytes(res, WOD_SIM_RES_MAX);
		*res_len = 0;
		goto out;
	}
	memcpy(ck, raw + pos, WOD_SIM_CK_LEN);
	pos += cklen;

	iklen = raw[pos++];
	if (iklen != WOD_SIM_IK_LEN || pos + iklen > (size_t)raw_len)
	{
		wipe_bytes(res, WOD_SIM_RES_MAX);
		wipe_bytes(ck, WOD_SIM_CK_LEN);
		*res_len = 0;
		goto out;
	}
	memcpy(ik, raw + pos, WOD_SIM_IK_LEN);
	ret = WOD_SIM_OK;

out:
	wipe_bytes(raw, sizeof(raw));
	return ret;
}

wod_sim_result_t wod_sim_parse_sim_response(const char *reply,
											uint8_t sres[WOD_SIM_SRES_LEN],
											uint8_t kc[WOD_SIM_KC_LEN])
{
	int status = -1;
	uint32_t decl_len = 0;
	uint8_t raw[256] = {0};
	int raw_len = 0;
	wod_sim_result_t ret = WOD_SIM_ERR;

	if (!sres || !kc)
	{
		return WOD_SIM_ERR;
	}
	if (!parse_eauth_envelope(reply, &status, &decl_len, raw, sizeof(raw),
							  &raw_len))
	{
		goto out;
	}
	if (status != 0)
	{
		goto out;
	}
	if (raw_len >= 14 && raw[0] == WOD_SIM_SRES_LEN &&
		raw[5] == WOD_SIM_KC_LEN)
	{
		memcpy(sres, raw + 1, WOD_SIM_SRES_LEN);
		memcpy(kc, raw + 6, WOD_SIM_KC_LEN);
		ret = WOD_SIM_OK;
		goto out;
	}
	if (raw_len == WOD_SIM_SRES_LEN + WOD_SIM_KC_LEN)
	{
		memcpy(sres, raw, WOD_SIM_SRES_LEN);
		memcpy(kc, raw + WOD_SIM_SRES_LEN, WOD_SIM_KC_LEN);
		ret = WOD_SIM_OK;
		goto out;
	}

out:
	wipe_bytes(raw, sizeof(raw));
	return ret;
}

static int64_t monotonic_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
	{
		return 0;
	}
	return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

bool wod_sim_exchange(const char *socket_path, const char *req, size_t req_len,
					  char *reply, size_t reply_cap, int timeout_ms)
{
	struct sockaddr_un addr;
	int fd = -1;
	int flags;
	size_t sent = 0;
	size_t got = 0;
	int64_t deadline;
	bool ok = false;

	if (!socket_path || !req || req_len == 0 || !reply || reply_cap < 2)
	{
		return false;
	}
	if (strlen(socket_path) >= sizeof(addr.sun_path))
	{
		return false;
	}
	if (timeout_ms <= 0)
	{
		timeout_ms = WOD_SIM_DEFAULT_TIMEOUT_MS;
	}
	deadline = monotonic_ms() + timeout_ms;

#ifdef SOCK_CLOEXEC
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
#endif
	if (fd < 0)
	{
		return false;
	}
	flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
	{
		goto out;
	}
#ifndef SOCK_CLOEXEC
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, socket_path, strlen(socket_path) + 1);

	for (;;)
	{
		if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)
		{
			break;
		}
		if (errno == EINTR)
		{
			continue;
		}
		if (errno == EAGAIN)
		{
			int64_t rem = deadline - monotonic_ms();
			int wait_ms;

			if (rem <= 0)
			{
				goto out;
			}
			wait_ms = rem < 5 ? (int)rem : 5;
			(void)poll(NULL, 0, wait_ms);
			continue;
		}
		if (errno == EINPROGRESS)
		{
			for (;;)
			{
				struct pollfd pfd;
				int64_t rem = deadline - monotonic_ms();
				int prc;
				int so_err = 0;
				socklen_t so_len = sizeof(so_err);

				if (rem <= 0)
				{
					goto out;
				}
				pfd.fd = fd;
				pfd.events = POLLOUT;
				pfd.revents = 0;
				prc = poll(&pfd, 1, (int)rem);
				if (prc < 0 && errno == EINTR)
				{
					continue;
				}
				if (prc <= 0)
				{
					goto out;
				}
				if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) < 0 ||
					so_err != 0)
				{
					goto out;
				}
				break;
			}
			break;
		}
		goto out;
	}

	while (sent < req_len)
	{
		struct pollfd pfd;
		int64_t rem = deadline - monotonic_ms();
		int prc;
		int send_flags = 0;
		ssize_t n;

		if (rem <= 0)
		{
			goto out;
		}
		pfd.fd = fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		prc = poll(&pfd, 1, (int)rem);
		if (prc < 0 && errno == EINTR)
		{
			continue;
		}
		if (prc <= 0)
		{
			goto out;
		}
#ifdef MSG_NOSIGNAL
		send_flags = MSG_NOSIGNAL;
#endif
		n = send(fd, req + sent, req_len - sent, send_flags);
		if (n > 0)
		{
			sent += (size_t)n;
			continue;
		}
		if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
		{
			continue;
		}
		goto out;
	}

	while (got + 1 < reply_cap)
	{
		struct pollfd pfd;
		int64_t rem = deadline - monotonic_ms();
		int prc;
		ssize_t n;

		if (rem <= 0)
		{
			goto out;
		}
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		prc = poll(&pfd, 1, (int)rem);
		if (prc < 0 && errno == EINTR)
		{
			continue;
		}
		if (prc <= 0)
		{
			goto out;
		}
		n = recv(fd, reply + got, reply_cap - 1 - got, 0);
		if (n > 0)
		{
			void *nul = memchr(reply + got, '\0', (size_t)n);
			got += (size_t)n;
			if (nul)
			{
				ok = true;
				break;
			}
			continue;
		}
		if (n == 0)
		{
			if (got > 0)
			{
				reply[got] = '\0';
				ok = true;
			}
			break;
		}
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
		{
			continue;
		}
		goto out;
	}

out:
	if (fd >= 0)
	{
		close(fd);
	}
	return ok;
}
