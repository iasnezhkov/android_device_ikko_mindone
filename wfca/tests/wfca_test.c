// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#ifndef __APPLE__
#include <sys/eventfd.h>
#endif
#include <time.h>

#define ANDROID_LOG_DEBUG 3
#define ANDROID_LOG_ERROR 6
static int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    (void)prio;
    (void)tag;
    (void)fmt;
    return 0;
}
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0
#endif
#ifndef SO_MARK
#define SO_MARK 36
#endif
#ifndef SO_PRIORITY
#define SO_PRIORITY 12
#endif
#ifdef __APPLE__
#ifndef EFD_CLOEXEC
#define EFD_CLOEXEC 0
#endif
#ifndef EFD_NONBLOCK
#define EFD_NONBLOCK 0
#endif
static int eventfd(unsigned int initval, int flags) {
    (void)initval;
    (void)flags;
    return -1;
}
static int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock_id) {
    (void)attr;
    (void)clock_id;
    return 0;
}
#endif

@WFCA_SOURCE@

int main(void) {
    {
        uint8_t pkt[8] = {0x08, 0x00, 0x00, 0x00, 0x12, 0x34, 0x00, 0x01};
        uint16_t csum = ping_checksum(pkt, sizeof(pkt));
        pkt[2] = (uint8_t)(csum >> 8);
        pkt[3] = (uint8_t)(csum & 0xFF);
        assert(ping_checksum(pkt, sizeof(pkt)) == 0);

        uint8_t odd[5] = {0x08, 0x00, 0x00, 0x00, 0xAB};
        uint16_t ocsum = ping_checksum(odd, sizeof(odd));
        odd[2] = (uint8_t)(ocsum >> 8);
        odd[3] = (uint8_t)(ocsum & 0xFF);
        assert(ping_checksum(odd, sizeof(odd)) == 0);
    }

    {
        uint8_t hdr[4] = {0, 0, 0, 0};
        assert(imsa_body_size_for(IMSA_MSG_FILTER_REGISTER_REQ, hdr) == IMSA_BODY_FILTER_REGISTER);
        assert(imsa_body_size_for(IMSA_MSG_FILTER_UPDATE_REQ, hdr) == IMSA_BODY_FILTER_UPDATE);
        assert(imsa_body_size_for(IMSA_MSG_FILTER_DEREGISTER_REQ, hdr) == IMSA_BODY_FILTER_DEREGISTER);
        assert(imsa_body_size_for(IMSA_MSG_RESET_REQ, hdr) == 0);
        assert(imsa_body_size_for(IMSA_MSG_PING_PCSCF_TRIGGER, hdr) == IMSA_BODY_PING_PCSCF);
        assert(imsa_body_size_for(IMSA_MSG_PKT_LOSS_RPT, hdr) == -10);
        assert(imsa_body_size_for(IMSA_MSG_SEND, hdr) == -128);
        assert(imsa_body_size_for(IMSA_MSG_ERROR, hdr) == -1);
    }

    {
        relay_queue_t q = {.cap = 2, .lock = PTHREAD_MUTEX_INITIALIZER};
        relay_record_t out;
        assert(!relay_queue_pop(&q, &out));

        uint8_t p1[4] = {1, 2, 3, 4};
        uint8_t p2[3] = {9, 8, 7};
        uint8_t p3[2] = {5, 6};
        relay_queue_push(&q, 1, p1, sizeof(p1));
        relay_queue_push(&q, 0, p2, sizeof(p2));
        relay_queue_push(&q, 1, p3, sizeof(p3));
        assert(q.count == 2);

        assert(relay_queue_pop(&q, &out));
        assert(out.data[1] == 0x80 && out.data[2] == 4 && out.data[3] == 0);
        assert(memcmp(out.data + 4, p1, sizeof(p1)) == 0);

        assert(relay_queue_pop(&q, &out));
        assert(out.data[1] == 0x00 && out.data[2] == 3 && out.data[3] == 0);
        assert(memcmp(out.data + 4, p2, sizeof(p2)) == 0);

        assert(!relay_queue_pop(&q, &out));

        uint8_t big[RELAY_MAX_PAYLOAD + 32];
        memset(big, 0x5A, sizeof(big));
        relay_queue_push(&q, 1, big, sizeof(big));
        assert(relay_queue_pop(&q, &out));
        assert(((uint16_t)out.data[2] | ((uint16_t)out.data[3] << 8)) == RELAY_MAX_PAYLOAD);
    }

    {
        memset(g_filters, 0, sizeof(g_filters));
        memset(g_sockets, 0, sizeof(g_sockets));
        int free_slot = filter_find_free(7);
        assert(free_slot == 7);
        g_filters[free_slot].in_use = 1;
        g_filters[free_slot].req_id = 7;
        assert(filter_find_by_id(7) == 7);
        assert(filter_find_by_id(8) == -1);
        assert(filter_find_free(7) == 8);

        struct sockaddr_storage ss;
        socklen_t slen = 0;
        uint8_t ip4[4] = {192, 0, 2, 10};
        uint16_t port = 5060;
        assert(filter_addr(1, ip4, (const uint8_t *)&port, &ss, &slen) == 0);
        assert(ss.ss_family == AF_INET && slen == sizeof(struct sockaddr_in));
        assert(ntohs(((struct sockaddr_in *)&ss)->sin_port) == 5060);

        uint8_t ip6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        assert(filter_addr(2, ip6, (const uint8_t *)&port, &ss, &slen) == 0);
        assert(ss.ss_family == AF_INET6 && slen == sizeof(struct sockaddr_in6));
        assert(filter_addr(99, ip4, (const uint8_t *)&port, &ss, &slen) == -1);
    }

    {
        memset(g_pdn, 0, sizeof(g_pdn));
        g_pdn[0].status = RDS_STATUS_FRESH;
        g_pdn[1].status = RDS_STATUS_EMPTY;
        g_pdn_gc_deadline.tv_sec = 100;
        g_pdn_gc_deadline.tv_nsec = 0;

        struct timespec before = {.tv_sec = 99, .tv_nsec = 999999999};
        pdn_gc_advance_locked(&before);
        assert(g_pdn[0].status == RDS_STATUS_FRESH);
        assert(g_pdn_gc_deadline.tv_sec == 100);

        struct timespec at = {.tv_sec = 100, .tv_nsec = 0};
        pdn_gc_advance_locked(&at);
        assert(g_pdn[0].status == RDS_STATUS_STALE);
        assert(g_pdn[1].status == RDS_STATUS_EMPTY);
        assert(g_pdn_gc_deadline.tv_sec == 150);
    }

    {
        uint8_t rtcp_bye[8] = {0x80, 203, 0, 1, 0, 0, 0, 1};
        uint8_t rtcp_fb[12] = {0x81, 205, 0, 2, 0, 0, 0, 1, 0, 0, 0, 2};
        uint8_t rtcp_xr[12] = {0x80, 207, 0, 2, 0, 0, 0, 1, 0, 0, 0, 2};
        uint8_t rtp[12] = {0x80, 96, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1};
        uint8_t stun[12] = {0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        assert(classify_rtp_rtcp(rtcp_bye, sizeof(rtcp_bye)) == IMSA_MSG_ERROR);
        assert(classify_rtp_rtcp(rtcp_fb, sizeof(rtcp_fb)) == IMSA_MSG_ERROR);
        assert(classify_rtp_rtcp(rtcp_xr, sizeof(rtcp_xr)) == IMSA_MSG_ERROR);
        assert(classify_rtp_rtcp(rtp, sizeof(rtp)) == IMSA_MSG_UPLINK_DATA);
        assert(classify_rtp_rtcp(stun, sizeof(stun)) == -1);
    }

    {
        int pipes[2];
        assert(pipe(pipes) == 0);
        g_imsa.fd = pipes[1];
        g_filters_event_fd = pipes[1];
        memset(g_filters, 0, sizeof(g_filters));
        memset(g_sockets, 0, sizeof(g_sockets));
        for (int i = 0; i < MAX_FILTERS; i++) {
            g_filters[i].socket_id = -1;
            g_sockets[i].fd = -1;
            g_sockets[i].filter_id = -1;
        }

        uint8_t body[IMSA_BODY_FILTER_REGISTER];
        memset(body, 0, sizeof(body));
        uint32_t req_id = 42;
        memcpy(body, &req_id, sizeof(req_id));
        body[9] = 1;
        body[10] = 127;
        body[13] = 1;
        uint16_t port0 = 0;
        memcpy(body + 42, &port0, sizeof(port0));
        handle_imsa_filter_register(body, sizeof(body));
        int slot = filter_find_by_id(req_id);
        assert(slot >= 0);

        for (uint16_t p = 0; p < 20; p++) {
            uint16_t port = (uint16_t)(41000 + p);
            memcpy(body + 42, &port, sizeof(port));
            handle_imsa_filter_update(body, sizeof(body));
            int active_sockets = 0;
            for (int i = 0; i < MAX_FILTERS; i++)
                active_sockets += g_sockets[i].in_use ? 1 : 0;
            assert(active_sockets == 1);
        }

        handle_imsa_reset();
        for (int i = 0; i < MAX_FILTERS; i++) {
            assert(!g_sockets[i].in_use);
            assert(!g_filters[i].in_use);
        }

        {
            uint8_t b1[IMSA_BODY_FILTER_REGISTER];
            uint8_t b2[IMSA_BODY_FILTER_REGISTER];
            memset(b1, 0, sizeof(b1));
            uint32_t id1 = 100, id2 = 101;
            memcpy(b1, &id1, sizeof(id1));
            b1[9] = 1;
            b1[10] = 127;
            b1[13] = 1;
            uint16_t shared_port = 41999;
            memcpy(b1 + 42, &shared_port, sizeof(shared_port));
            memcpy(b2, b1, sizeof(b2));
            memcpy(b2, &id2, sizeof(id2));

            handle_imsa_filter_register(b1, sizeof(b1));
            handle_imsa_filter_register(b2, sizeof(b2));
            int s1 = filter_find_by_id(id1);
            int s2 = filter_find_by_id(id2);
            assert(s1 >= 0 && s2 >= 0);
            int shared_sid = g_filters[s1].socket_id;
            assert(shared_sid >= 0 && shared_sid == g_filters[s2].socket_id);

            uint8_t dereg[IMSA_BODY_FILTER_DEREGISTER];
            memset(dereg, 0, sizeof(dereg));
            memcpy(dereg, &id1, sizeof(id1));
            handle_imsa_filter_deregister(dereg, sizeof(dereg));
            assert(g_sockets[shared_sid].in_use && g_sockets[shared_sid].fd >= 0);
            assert(g_sockets[shared_sid].filter_id == s2);

            memcpy(dereg, &id2, sizeof(id2));
            handle_imsa_filter_deregister(dereg, sizeof(dereg));
            assert(!g_sockets[shared_sid].in_use);
        }

        {
            int bad_pipe[2];
            assert(pipe(bad_pipe) == 0);
            assert(filter_insert_socket(bad_pipe[0]) == -1);
            close(bad_pipe[1]);

            struct sockaddr_storage ss;
            socklen_t slen = 0;
            uint16_t port = 5060;
            uint8_t lo4[4] = {127, 0, 0, 1};
            assert(filter_addr(1, lo4, (const uint8_t *)&port, &ss, &slen) == 0);
            assert(!is_allowed_remote_addr(&ss));
            uint8_t ll4[4] = {169, 254, 1, 1};
            assert(filter_addr(1, ll4, (const uint8_t *)&port, &ss, &slen) == 0);
            assert(!is_allowed_remote_addr(&ss));
            uint8_t pub4[4] = {203, 0, 113, 10};
            assert(filter_addr(1, pub4, (const uint8_t *)&port, &ss, &slen) == 0);
            assert(is_allowed_remote_addr(&ss));
        }

        close(pipes[0]);
        close(pipes[1]);
        g_imsa.fd = -1;
        g_filters_event_fd = -1;
    }

    return 0;
}
