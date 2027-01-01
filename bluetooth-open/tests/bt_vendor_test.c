/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MINDONE_BT_HOST_HOOKS 1
#define MINDONE_BT_WAIT_STEP_MS 5U
#define MINDONE_BT_OPEN_RETRY_MS 5U
#define MINDONE_BT_CMD_TIMEOUT_MS 200U

#include "bt_vendor_mindone.h"

struct sent_cmd {
    uint16_t opcode;
    uint8_t param_len;
    uint8_t params[255];
};

static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_mock_cond = PTHREAD_COND_INITIALIZER;
static int g_open_fail_count;
static int g_open_calls;
static int g_last_open_flags;
static int g_close_calls;
static int g_ioctl_calls;
static unsigned long g_last_ioctl_req;
static uintptr_t g_last_ioctl_arg_val;
static uint8_t g_last_ioctl_dbg[32];
static bool g_prop_ready;
static bool g_nvram_present;
static uint8_t g_nvram_fixture[440];
static struct sent_cmd g_cmds[16];
static size_t g_cmd_count;
static bool g_hold_hci_reply;
static uint16_t g_fail_opcode;
static bool g_fwcfg_called;
static bt_vendor_op_result_t g_fwcfg_result;
static bool g_epilog_called;
static bool g_lpm_called;
static bool g_sco_called;
static size_t g_alloc_outstanding;

static int bt_sys_open(const char *path, int flags)
{
    g_last_open_flags = flags;
    assert(strcmp(path, "/dev/stpbt") == 0);
    g_open_calls++;
    if (g_open_fail_count > 0) {
        g_open_fail_count--;
        errno = EAGAIN;
        return -1;
    }
    return 42;
}

static int bt_sys_close(int fd)
{
    assert(fd == 42);
    g_close_calls++;
    return 0;
}

static int bt_sys_ioctl(int fd, unsigned long req, void *arg)
{
    assert(fd == 42);
    g_ioctl_calls++;
    g_last_ioctl_req = req;
    g_last_ioctl_arg_val = (uintptr_t)arg;
    if (req == _IOW(0xb0, 4, void *) && arg != NULL)
        memcpy(g_last_ioctl_dbg, arg, sizeof(g_last_ioctl_dbg));
    return 0;
}

static int bt_sys_prop_get(const char *key, char *val, size_t val_len)
{
    const char *src = "";
    if (g_prop_ready) {
        if (strcmp(key, "vendor.connsys.driver.ready") == 0)
            src = "yes";
        else if (strcmp(key, "vendor.service.nvram_init") == 0)
            src = "Ready";
    }
    snprintf(val, val_len, "%s", src);
    return (int)strlen(val);
}

static ssize_t bt_sys_read_file(const char *path, uint8_t *buf, size_t max_len)
{
    assert(strcmp(path, "/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr") == 0);
    if (!g_nvram_present)
        return -ENOENT;
    size_t n = sizeof(g_nvram_fixture) < max_len ? sizeof(g_nvram_fixture) : max_len;
    memcpy(buf, g_nvram_fixture, n);
    return (ssize_t)n;
}

static bool bt_sys_random_bytes(uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++)
        buf[i] = (uint8_t)(0xA1U + i);
    return true;
}

#include "../bt_vendor_mindone.c"

static void *mock_alloc(int size)
{
    pthread_mutex_lock(&g_mock_lock);
    g_alloc_outstanding++;
    pthread_mutex_unlock(&g_mock_lock);
    return calloc(1, (size_t)size);
}

static void mock_dealloc(void *p)
{
    pthread_mutex_lock(&g_mock_lock);
    assert(g_alloc_outstanding > 0);
    g_alloc_outstanding--;
    pthread_mutex_unlock(&g_mock_lock);
    free(p);
}

struct reply_args {
    uint16_t opcode;
    tINT_CMD_CBACK cb;
};

static void *reply_worker(void *arg)
{
    struct reply_args *r = (struct reply_args *)arg;
    const uint16_t off = (r->opcode == 0xFC1AU) ? 4U : 0U;
    HC_BT_HDR *evt = (HC_BT_HDR *)mock_alloc((int)(sizeof(HC_BT_HDR) + off + 6U));
    evt->event = 0x1000U;
    evt->offset = off;
    evt->len = 6U;
    evt->data[off + 0] = 0x0EU;
    evt->data[off + 1] = 4U;
    evt->data[off + 2] = 1U;
    evt->data[off + 3] = (uint8_t)(r->opcode & 0xFFU);
    evt->data[off + 4] = (uint8_t)((r->opcode >> 8) & 0xFFU);
    evt->data[off + 5] = (g_fail_opcode != 0 && r->opcode == g_fail_opcode) ? 0x12U : 0x00U;
    r->cb(evt);
    free(r);
    return NULL;
}

static uint8_t mock_xmit_cb(uint16_t opcode, void *p_buf, tINT_CMD_CBACK p_cback)
{
    HC_BT_HDR *hdr = (HC_BT_HDR *)p_buf;
    assert(hdr->event == 0x2000U);
    assert(hdr->len >= 3U);
    uint16_t pkt_op = (uint16_t)hdr->data[0] | ((uint16_t)hdr->data[1] << 8);
    assert(pkt_op == opcode);
    uint8_t plen = hdr->data[2];
    assert(hdr->len == (uint16_t)(3U + plen));

    pthread_mutex_lock(&g_mock_lock);
    assert(g_cmd_count < 16U);
    g_cmds[g_cmd_count].opcode = opcode;
    g_cmds[g_cmd_count].param_len = plen;
    if (plen > 0)
        memcpy(g_cmds[g_cmd_count].params, hdr->data + 3, plen);
    g_cmd_count++;
    bool hold = g_hold_hci_reply;
    pthread_cond_broadcast(&g_mock_cond);
    pthread_mutex_unlock(&g_mock_lock);

    mock_dealloc(p_buf);

    if (!hold && p_cback != NULL) {
        struct reply_args *r = (struct reply_args *)malloc(sizeof(*r));
        r->opcode = opcode;
        r->cb = p_cback;
        pthread_t t;
        assert(pthread_create(&t, NULL, reply_worker, r) == 0);
        pthread_detach(t);
    }
    return 1;
}

static void mock_fwcfg_cb(bt_vendor_op_result_t res)
{
    pthread_mutex_lock(&g_mock_lock);
    g_fwcfg_called = true;
    g_fwcfg_result = res;
    pthread_cond_broadcast(&g_mock_cond);
    pthread_mutex_unlock(&g_mock_lock);
}

static void mock_scocfg_cb(bt_vendor_op_result_t res)
{
    assert(res == BT_VND_OP_RESULT_SUCCESS);
    g_sco_called = true;
}

static void mock_lpm_cb(bt_vendor_op_result_t res)
{
    assert(res == BT_VND_OP_RESULT_SUCCESS);
    g_lpm_called = true;
}

static void mock_epilog_cb(bt_vendor_op_result_t res)
{
    assert(res == BT_VND_OP_RESULT_SUCCESS);
    g_epilog_called = true;
}

static const bt_vendor_callbacks_t g_mock_cbs = {
    .size = sizeof(bt_vendor_callbacks_t),
    .fwcfg_cb = mock_fwcfg_cb,
    .scocfg_cb = mock_scocfg_cb,
    .lpm_cb = mock_lpm_cb,
    .audio_state_cb = NULL,
    .alloc = mock_alloc,
    .dealloc = mock_dealloc,
    .xmit_cb = mock_xmit_cb,
    .epilog_cb = mock_epilog_cb,
    .a2dp_offload_cb = NULL,
};

static void reset_mocks(void)
{
    g_open_fail_count = 0;
    g_open_calls = 0;
    g_close_calls = 0;
    g_ioctl_calls = 0;
    g_last_ioctl_req = 0;
    g_prop_ready = true;
    g_nvram_present = true;
    memset(g_nvram_fixture, 0, sizeof(g_nvram_fixture));
    g_cmd_count = 0;
    g_hold_hci_reply = false;
    g_fail_opcode = 0;
    g_fwcfg_called = false;
    g_fwcfg_result = BT_VND_OP_RESULT_FAIL;
    g_epilog_called = false;
    g_lpm_called = false;
    g_sco_called = false;
    g_alloc_outstanding = 0;
}

static void wait_fwcfg(void)
{
    pthread_mutex_lock(&g_mock_lock);
    while (!g_fwcfg_called)
        pthread_cond_wait(&g_mock_cond, &g_mock_lock);
    pthread_mutex_unlock(&g_mock_lock);
}

static void test_full_mt6789_init_sequence(void)
{
    reset_mocks();
    g_open_fail_count = 2;

    const uint8_t bda[6] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
    memcpy(g_nvram_fixture + 0x00, bda, 6);
    for (size_t i = 0; i < 6; i++)
        g_nvram_fixture[0x0c + i] = (uint8_t)(0x10 + i);
    for (size_t i = 0; i < 7; i++)
        g_nvram_fixture[0x12 + i] = (uint8_t)(0x20 + i);
    g_nvram_fixture[0x24] = 0xAA;
    g_nvram_fixture[0x25] = 0xBB;
    for (size_t i = 0; i < 96; i++)
        g_nvram_fixture[0x58 + i] = (uint8_t)(i + 1);
    for (size_t i = 0; i < 254; i++)
        g_nvram_fixture[0xb8 + i] = (uint8_t)(254 - i);

    unsigned char init_bda[6] = {0};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);

    int pwr = BT_VND_PWR_ON;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_POWER_CTRL, &pwr) == 0);

    int fds[CH_MAX] = {-1, -1, -1, -1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(fds[CH_CMD] == 42);
    assert((g_last_open_flags & O_CLOEXEC) != 0);
    assert(g_open_calls == 3);

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_FW_CFG, NULL) == 0);
    wait_fwcfg();
    assert(g_fwcfg_result == BT_VND_OP_RESULT_SUCCESS);
    assert(g_cmd_count == 6U);

    assert(g_cmds[0].opcode == 0xFC1AU && g_cmds[0].param_len == 6U);
    const uint8_t rev_bda[6] = {0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12};
    assert(memcmp(g_cmds[0].params, rev_bda, 6) == 0);

    assert(g_cmds[1].opcode == 0xFC79U && g_cmds[1].param_len == 8U);
    assert(memcmp(g_cmds[1].params, g_nvram_fixture + 0x0c, 6) == 0);
    assert(g_cmds[1].params[6] == 0xAA && g_cmds[1].params[7] == 0xBB);

    assert(g_cmds[2].opcode == 0xFC2DU && g_cmds[2].param_len == 255U);
    assert(g_cmds[2].params[0] == 0x00U);
    assert(memcmp(g_cmds[2].params + 1, g_nvram_fixture + 0xb8, 254) == 0);

    assert(g_cmds[3].opcode == 0xFC93U && g_cmds[3].param_len == 96U);
    assert(memcmp(g_cmds[3].params, g_nvram_fixture + 0x58, 96) == 0);

    assert(g_cmds[4].opcode == 0xFC7AU && g_cmds[4].param_len == 7U);
    assert(memcmp(g_cmds[4].params, g_nvram_fixture + 0x12, 7) == 0);

    assert(g_cmds[5].opcode == 0x0C03U && g_cmds[5].param_len == 0U);

    uint32_t lpm_ms = 0;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_GET_LPM_IDLE_TIMEOUT, &lpm_ms) == 0);
    assert(lpm_ms == 1000U);

    uint8_t mode = BT_VND_LPM_ENABLE;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_LPM_SET_MODE, &mode) == 0);
    assert(g_lpm_called);

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_SCO_CFG, NULL) == 0);
    assert(g_sco_called);

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_EPILOG, NULL) == 0);
    assert(g_epilog_called);

    uint8_t reason = 3;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_SET_FW_ASSERT, &reason) == 0);
    assert(g_last_ioctl_req == COMBO_IOCTL_FW_ASSERT);
    assert(g_last_ioctl_arg_val == 3U);

    uint8_t dbg[32];
    memset(dbg, 'A', sizeof(dbg));
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_SET_BTHOST, dbg) == 0);
    assert(g_last_ioctl_req == COMBO_IOCTL_BT_HOST_DEBUG);
    assert(g_last_ioctl_dbg[31] == '\0');
    for (size_t i = 0; i < 31U; i++)
        assert(g_last_ioctl_dbg[i] == 'A');

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op((bt_vendor_opcode_t)99, NULL) == -1);

    mode = BT_VND_LPM_DISABLE;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_LPM_SET_MODE, &mode) == 0);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    assert(g_close_calls == 1);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(g_alloc_outstanding == 0U);
}

static void test_fallback_bdaddr_and_missing_nvram(void)
{
    reset_mocks();
    g_nvram_present = false;
    unsigned char init_bda[6] = {0x00, 0x00, 0x46, 0x00, 0x00, 0x01};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);
    int fds[CH_MAX] = {-1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_FW_CFG, NULL) == 0);
    wait_fwcfg();
    assert(g_fwcfg_result == BT_VND_OP_RESULT_SUCCESS);
    assert((g_cmds[0].params[5] & 0x03U) == 0x02U);
    assert(g_cmds[1].params[0] == 0x07U && g_cmds[1].params[4] == 0x05U &&
           g_cmds[1].params[5] == 0x08U);
    assert(g_cmds[4].params[0] == 0x03U && g_cmds[4].params[1] == 0x04U);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(g_alloc_outstanding == 0U);
}

static void test_early_close_cancels_inflight_fw_cfg(void)
{
    reset_mocks();
    g_hold_hci_reply = true;
    unsigned char init_bda[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);
    int fds[CH_MAX] = {-1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_FW_CFG, NULL) == 0);

    pthread_mutex_lock(&g_mock_lock);
    while (g_cmd_count == 0U)
        pthread_cond_wait(&g_mock_cond, &g_mock_lock);
    pthread_mutex_unlock(&g_mock_lock);

    uint8_t mode = BT_VND_LPM_DISABLE;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_LPM_SET_MODE, &mode) == 0);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(!g_fwcfg_called);
    assert(g_alloc_outstanding == 0U);
}

static void test_hci_error_propagates_fail(void)
{
    reset_mocks();
    g_fail_opcode = 0xFC93U;
    unsigned char init_bda[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);
    int fds[CH_MAX] = {-1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_FW_CFG, NULL) == 0);
    wait_fwcfg();
    assert(g_fwcfg_result == BT_VND_OP_RESULT_FAIL);
    assert(g_cmd_count == 4U);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(g_alloc_outstanding == 0U);
}

static void test_bthost_debug_never_overreads_short_string(void)
{
    reset_mocks();
    unsigned char init_bda[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);
    int fds[CH_MAX] = {-1, -1, -1, -1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);

    static const char kShort[] = "bthost";
    char *exact = (char *)malloc(sizeof(kShort));
    assert(exact != NULL);
    memcpy(exact, kShort, sizeof(kShort));

    memset(g_last_ioctl_dbg, 0x5A, sizeof(g_last_ioctl_dbg));
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_SET_BTHOST, exact) == 0);
    free(exact);
    assert(g_last_ioctl_req == COMBO_IOCTL_BT_HOST_DEBUG);
    assert(memcmp(g_last_ioctl_dbg, kShort, sizeof(kShort)) == 0);
    for (size_t i = sizeof(kShort); i < sizeof(g_last_ioctl_dbg); i++)
        assert(g_last_ioctl_dbg[i] == 0);

    char *unterminated = (char *)malloc(64U);
    assert(unterminated != NULL);
    memset(unterminated, 'Z', 64U);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_SET_BTHOST, unterminated) == 0);
    free(unterminated);
    assert(g_last_ioctl_dbg[30] == 'Z');
    assert(g_last_ioctl_dbg[31] == '\0');

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(g_alloc_outstanding == 0U);
}

static void test_reopen_after_close_retries_open(void)
{
    reset_mocks();
    unsigned char init_bda[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.init(&g_mock_cbs, init_bda) == 0);

    int fds[CH_MAX] = {-1, -1, -1, -1};
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);

    g_open_fail_count = 2;
    fds[CH_CMD] = -1;
    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_OPEN, fds) == 1);
    assert(fds[CH_CMD] == 42);
    assert(g_open_calls == 4);

    assert(BLUETOOTH_VENDOR_LIB_INTERFACE.op(BT_VND_OP_USERIAL_CLOSE, NULL) == 0);
    BLUETOOTH_VENDOR_LIB_INTERFACE.cleanup();
    assert(g_alloc_outstanding == 0U);
}

int main(void)
{
    test_full_mt6789_init_sequence();
    test_fallback_bdaddr_and_missing_nvram();
    test_early_close_cancels_inflight_fw_cfg();
    test_hci_error_propagates_fail();
    test_bthost_debug_never_overreads_short_string();
    test_reopen_after_close_retries_open();
    printf("PASS bt_vendor_mindone: 6/6 tests (init, fallback, early-close, error, bthost-bounded, reopen-retry)\n");
    return 0;
}
