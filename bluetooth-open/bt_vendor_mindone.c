/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L

#include "bt_vendor_mindone.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#define LOG_TAG "libbt_vendor_mindone"
#include <cutils/properties.h>
#include <log/log.h>
#else
#ifndef ALOGI
#define ALOGI(...) ((void)0)
#endif
#ifndef ALOGW
#define ALOGW(...) ((void)0)
#endif
#ifndef ALOGE
#define ALOGE(...) ((void)0)
#endif
#endif

#ifndef MINDONE_BT_DEV_PATH
#define MINDONE_BT_DEV_PATH "/dev/stpbt"
#endif

#ifndef MINDONE_BT_NVRAM_PATH
#define MINDONE_BT_NVRAM_PATH "/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr"
#endif

#ifndef MINDONE_BT_WAIT_STEP_MS
#define MINDONE_BT_WAIT_STEP_MS 500U
#endif

#ifndef MINDONE_BT_OPEN_RETRY_MS
#define MINDONE_BT_OPEN_RETRY_MS 1000U
#endif

#ifndef MINDONE_BT_CMD_TIMEOUT_MS
#define MINDONE_BT_CMD_TIMEOUT_MS 3000U
#endif

#define COMBO_IOC_MAGIC 0xb0
#define COMBO_IOCTL_FW_ASSERT _IOW(COMBO_IOC_MAGIC, 0, int)
#define COMBO_IOCTL_BT_HOST_DEBUG _IOW(COMBO_IOC_MAGIC, 4, void *)

#define BT_LPM_IDLE_TIMEOUT_MS 1000U
#define BT_NVRAM_STRUCT_SIZE 438U
#define BT_NVRAM_OFF_ADDR 0x00U
#define BT_NVRAM_OFF_RADIO 0x0cU
#define BT_NVRAM_OFF_SLEEP 0x12U
#define BT_NVRAM_OFF_RADIO_EXT 0x24U
#define BT_NVRAM_OFF_TX_PWR_OFFSET 0x58U
#define BT_NVRAM_OFF_RADIO_TOTAL 0xb8U
#define BT_NVRAM_LEN_RADIO_TOTAL 254U
#define BT_NVRAM_LEN_TX_PWR_OFFSET 96U

#define HCI_CMD_EVENT_HDR 0x2000U
#define HCI_EVT_COMMAND_COMPLETE 0x0EU
#define HCI_OP_SET_LOCAL_BD_ADDR 0xFC1AU
#define HCI_OP_SET_RADIO 0xFC79U
#define HCI_OP_SET_RADIO_TOTAL 0xFC2DU
#define HCI_OP_SET_TX_PWR_OFFSET 0xFC93U
#define HCI_OP_SET_SLEEP_TIMEOUT 0xFC7AU
#define HCI_OP_RESET 0x0C03U

struct bt_vendor_state {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool cond_inited;
    bool cond_monotonic;
    const bt_vendor_callbacks_t *cb;
    uint8_t local_bdaddr[6];
    int bt_fd;
    pthread_t fw_thread;
    bool fw_thread_active;
    bool stopping;
    bool cmd_pending;
    bool cmd_done;
    uint16_t cmd_opcode;
    uint8_t cmd_status;
};

static struct bt_vendor_state g_bt = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cond_inited = false,
    .cond_monotonic = false,
    .cb = NULL,
    .local_bdaddr = {0},
    .bt_fd = -1,
    .fw_thread_active = false,
    .stopping = false,
    .cmd_pending = false,
    .cmd_done = false,
    .cmd_opcode = 0,
    .cmd_status = 0xFFU,
};

#ifndef MINDONE_BT_HOST_HOOKS
static int bt_sys_open(const char *path, int flags)
{
    return open(path, flags);
}

static int bt_sys_close(int fd)
{
    return close(fd);
}

static int bt_sys_ioctl(int fd, unsigned long req, void *arg)
{
    return ioctl(fd, req, arg);
}

static int bt_sys_prop_get(const char *key, char *val, size_t val_len)
{
#ifdef __ANDROID__
    if (val_len == 0)
        return 0;
    char buf[PROPERTY_VALUE_MAX] = {0};
    int len = property_get(key, buf, "");
    if (len < 0)
        len = 0;
    size_t copy = (size_t)len;
    if (copy >= val_len)
        copy = val_len - 1U;
    memcpy(val, buf, copy);
    val[copy] = '\0';
    return (int)copy;
#else
    (void)key;
    if (val_len > 0)
        val[0] = '\0';
    return 0;
#endif
}

static ssize_t bt_sys_read_file(const char *path, uint8_t *buf, size_t max_len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    size_t total = 0;
    while (total < max_len) {
        ssize_t n = read(fd, buf + total, max_len - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int err = errno;
            close(fd);
            return -err;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    return (ssize_t)total;
}

static bool bt_sys_random_bytes(uint8_t *buf, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t total = 0;
    while (total < len) {
        ssize_t n = read(fd, buf + total, len - total);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            close(fd);
            return false;
        }
        total += (size_t)n;
    }
    close(fd);
    return true;
}
#endif

static void bt_cond_ensure_locked(void)
{
    if (g_bt.cond_inited)
        return;
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) == 0) {
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
        if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0 &&
            pthread_cond_init(&g_bt.cond, &attr) == 0) {
            g_bt.cond_inited = true;
            g_bt.cond_monotonic = true;
            pthread_condattr_destroy(&attr);
            return;
        }
#endif
        pthread_condattr_destroy(&attr);
    }
    pthread_cond_init(&g_bt.cond, NULL);
    g_bt.cond_inited = true;
    g_bt.cond_monotonic = false;
}

static struct timespec bt_deadline_from_now(uint32_t ms)
{
    struct timespec ts = {0, 0};
    clockid_t clk = g_bt.cond_monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME;
    clock_gettime(clk, &ts);
    ts.tv_sec += (time_t)(ms / 1000U);
    ts.tv_nsec += (long)((ms % 1000U) * 1000000UL);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return ts;
}

static bool bt_sleep_interruptible(uint32_t ms)
{
    pthread_mutex_lock(&g_bt.lock);
    bt_cond_ensure_locked();
    if (g_bt.stopping) {
        pthread_mutex_unlock(&g_bt.lock);
        return false;
    }
    struct timespec deadline = bt_deadline_from_now(ms);
    while (!g_bt.stopping) {
        int rc = pthread_cond_timedwait(&g_bt.cond, &g_bt.lock, &deadline);
        if (rc != 0 && rc != EINTR)
            break;
    }
    bool keep_going = !g_bt.stopping;
    pthread_mutex_unlock(&g_bt.lock);
    return keep_going;
}

static void bt_stop_fw_thread(void)
{
    pthread_t tid;
    bool join = false;

    pthread_mutex_lock(&g_bt.lock);
    g_bt.stopping = true;
    if (g_bt.cond_inited)
        pthread_cond_broadcast(&g_bt.cond);
    if (g_bt.fw_thread_active) {
        tid = g_bt.fw_thread;
        g_bt.fw_thread_active = false;
        join = true;
    }
    pthread_mutex_unlock(&g_bt.lock);

    if (join)
        pthread_join(tid, NULL);
}

static bool bt_addr_is_valid(const uint8_t addr[6])
{
    static const uint8_t kZero[6] = {0, 0, 0, 0, 0, 0};
    static const uint8_t kOnes[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t kMtkDefault[6] = {0x00, 0x00, 0x46, 0x00, 0x00, 0x01};
    return memcmp(addr, kZero, 6) != 0 &&
           memcmp(addr, kOnes, 6) != 0 &&
           memcmp(addr, kMtkDefault, 6) != 0;
}

static void bt_load_nvram(uint8_t nvram[BT_NVRAM_STRUCT_SIZE])
{
    memset(nvram, 0, BT_NVRAM_STRUCT_SIZE);
    nvram[BT_NVRAM_OFF_RADIO + 0] = 0x07U;
    nvram[BT_NVRAM_OFF_RADIO + 4] = 0x05U;
    nvram[BT_NVRAM_OFF_RADIO + 5] = 0x08U;
    nvram[BT_NVRAM_OFF_SLEEP + 0] = 0x03U;
    nvram[BT_NVRAM_OFF_SLEEP + 1] = 0x04U;

    uint8_t raw[BT_NVRAM_STRUCT_SIZE + 2U];
    ssize_t n = bt_sys_read_file(MINDONE_BT_NVRAM_PATH, raw, sizeof(raw));
    if (n >= (ssize_t)BT_NVRAM_STRUCT_SIZE) {
        memcpy(nvram, raw, BT_NVRAM_STRUCT_SIZE);
    } else {
        ALOGW("BT_Addr nvram unavailable (%zd); using fallback defaults", n);
    }
}

static void bt_resolve_bdaddr(const uint8_t nvram[BT_NVRAM_STRUCT_SIZE],
                              const uint8_t init_addr[6],
                              uint8_t out_addr[6])
{
    if (bt_addr_is_valid(nvram + BT_NVRAM_OFF_ADDR)) {
        memcpy(out_addr, nvram + BT_NVRAM_OFF_ADDR, 6);
        return;
    }
    if (bt_addr_is_valid(init_addr)) {
        memcpy(out_addr, init_addr, 6);
        return;
    }
    if (!bt_sys_random_bytes(out_addr, 6)) {
        const uint8_t fallback[6] = {0x02, 0x67, 0x89, 0x00, 0x01, 0x01};
        memcpy(out_addr, fallback, 6);
    }
    out_addr[0] = (uint8_t)((out_addr[0] & 0xFEU) | 0x02U);
    if (!bt_addr_is_valid(out_addr))
        out_addr[5] ^= 0x5AU;
}

static void bt_on_hci_cmd_complete(void *p_mem)
{
    const bt_vendor_callbacks_t *cb = NULL;
    uint16_t evt_op = 0;
    uint8_t status = 0xFFU;
    bool valid_evt = false;

    if (p_mem != NULL) {
        const HC_BT_HDR *hdr = (const HC_BT_HDR *)p_mem;
        const uint8_t *payload = hdr->data + hdr->offset;
        if (hdr->len >= 6U && payload[0] == HCI_EVT_COMMAND_COMPLETE) {
            evt_op = (uint16_t)payload[3] | ((uint16_t)payload[4] << 8);
            status = payload[5];
            valid_evt = true;
        }
    }

    pthread_mutex_lock(&g_bt.lock);
    cb = g_bt.cb;
    if (g_bt.cmd_pending && (!valid_evt || evt_op == g_bt.cmd_opcode)) {
        g_bt.cmd_status = valid_evt ? status : 0xFFU;
        g_bt.cmd_done = true;
        g_bt.cmd_pending = false;
        if (g_bt.cond_inited)
            pthread_cond_broadcast(&g_bt.cond);
    }
    pthread_mutex_unlock(&g_bt.lock);

    if (p_mem != NULL && cb != NULL && cb->dealloc != NULL)
        cb->dealloc(p_mem);
}

static bool bt_send_hci_cmd_sync(uint16_t opcode, const uint8_t *params, uint8_t param_len)
{
    const bt_vendor_callbacks_t *cb = NULL;

    pthread_mutex_lock(&g_bt.lock);
    bt_cond_ensure_locked();
    if (g_bt.stopping || g_bt.cb == NULL || g_bt.cb->alloc == NULL || g_bt.cb->xmit_cb == NULL) {
        pthread_mutex_unlock(&g_bt.lock);
        return false;
    }
    cb = g_bt.cb;
    g_bt.cmd_opcode = opcode;
    g_bt.cmd_status = 0xFFU;
    g_bt.cmd_done = false;
    g_bt.cmd_pending = true;
    pthread_mutex_unlock(&g_bt.lock);

    const size_t hci_len = 3U + (size_t)param_len;
    HC_BT_HDR *hdr = (HC_BT_HDR *)cb->alloc((int)(sizeof(HC_BT_HDR) + hci_len));
    if (hdr == NULL) {
        pthread_mutex_lock(&g_bt.lock);
        g_bt.cmd_pending = false;
        pthread_mutex_unlock(&g_bt.lock);
        return false;
    }

    hdr->event = HCI_CMD_EVENT_HDR;
    hdr->len = (uint16_t)hci_len;
    hdr->offset = 0;
    hdr->layer_specific = 0;
    hdr->data[0] = (uint8_t)(opcode & 0xFFU);
    hdr->data[1] = (uint8_t)((opcode >> 8) & 0xFFU);
    hdr->data[2] = param_len;
    if (param_len > 0 && params != NULL)
        memcpy(hdr->data + 3, params, param_len);

    if (!cb->xmit_cb(opcode, hdr, bt_on_hci_cmd_complete)) {
        pthread_mutex_lock(&g_bt.lock);
        g_bt.cmd_pending = false;
        pthread_mutex_unlock(&g_bt.lock);
        return false;
    }

    pthread_mutex_lock(&g_bt.lock);
    struct timespec deadline = bt_deadline_from_now(MINDONE_BT_CMD_TIMEOUT_MS);
    while (!g_bt.cmd_done && !g_bt.stopping) {
        int rc = pthread_cond_timedwait(&g_bt.cond, &g_bt.lock, &deadline);
        if (rc != 0 && rc != EINTR)
            break;
    }
    bool ok = g_bt.cmd_done && !g_bt.stopping && g_bt.cmd_status == 0x00U;
    if (!ok) {
        ALOGE("HCI cmd 0x%04x failed (done=%d stopping=%d status=0x%02x)",
              opcode, g_bt.cmd_done, g_bt.stopping, g_bt.cmd_status);
    }
    g_bt.cmd_pending = false;
    pthread_mutex_unlock(&g_bt.lock);
    return ok;
}

static bool bt_wait_ready_props(void)
{
    char driver_ready[32];
    char nvram_ready[32];

    for (unsigned int attempt = 0; attempt < 10U; attempt++) {
        driver_ready[0] = '\0';
        nvram_ready[0] = '\0';
        bt_sys_prop_get("vendor.connsys.driver.ready", driver_ready, sizeof(driver_ready));
        bt_sys_prop_get("vendor.service.nvram_init", nvram_ready, sizeof(nvram_ready));
        if (strcmp(driver_ready, "yes") == 0 && strcmp(nvram_ready, "Ready") == 0)
            return true;
        if (attempt + 1U < 10U && !bt_sleep_interruptible(MINDONE_BT_WAIT_STEP_MS))
            return false;
    }
    return true;
}

static void *bt_fw_cfg_worker(void *arg)
{
    (void)arg;
    uint8_t init_addr[6];
    uint8_t nvram[BT_NVRAM_STRUCT_SIZE];
    uint8_t bdaddr[6];
    uint8_t cmd_bdaddr[6];
    uint8_t cmd_radio[8];
    uint8_t cmd_radio_total[255];

    if (!bt_wait_ready_props())
        return NULL;

    pthread_mutex_lock(&g_bt.lock);
    if (g_bt.stopping) {
        pthread_mutex_unlock(&g_bt.lock);
        return NULL;
    }
    memcpy(init_addr, g_bt.local_bdaddr, 6);
    pthread_mutex_unlock(&g_bt.lock);

    bt_load_nvram(nvram);
    bt_resolve_bdaddr(nvram, init_addr, bdaddr);

    for (size_t i = 0; i < 6U; i++)
        cmd_bdaddr[i] = bdaddr[5U - i];

    memcpy(cmd_radio, nvram + BT_NVRAM_OFF_RADIO, 6U);
    memcpy(cmd_radio + 6U, nvram + BT_NVRAM_OFF_RADIO_EXT, 2U);

    cmd_radio_total[0] = 0x00U;
    memcpy(cmd_radio_total + 1U, nvram + BT_NVRAM_OFF_RADIO_TOTAL, BT_NVRAM_LEN_RADIO_TOTAL);

    bool ok = bt_send_hci_cmd_sync(HCI_OP_SET_LOCAL_BD_ADDR, cmd_bdaddr, sizeof(cmd_bdaddr)) &&
              bt_send_hci_cmd_sync(HCI_OP_SET_RADIO, cmd_radio, sizeof(cmd_radio)) &&
              bt_send_hci_cmd_sync(HCI_OP_SET_RADIO_TOTAL, cmd_radio_total,
                                   sizeof(cmd_radio_total)) &&
              bt_send_hci_cmd_sync(HCI_OP_SET_TX_PWR_OFFSET, nvram + BT_NVRAM_OFF_TX_PWR_OFFSET,
                                   BT_NVRAM_LEN_TX_PWR_OFFSET) &&
              bt_send_hci_cmd_sync(HCI_OP_SET_SLEEP_TIMEOUT, nvram + BT_NVRAM_OFF_SLEEP, 7U) &&
              bt_send_hci_cmd_sync(HCI_OP_RESET, NULL, 0U);

    cfg_result_cb fwcfg_cb = NULL;
    pthread_mutex_lock(&g_bt.lock);
    if (!g_bt.stopping && g_bt.cb != NULL)
        fwcfg_cb = g_bt.cb->fwcfg_cb;
    pthread_mutex_unlock(&g_bt.lock);

    if (fwcfg_cb != NULL)
        fwcfg_cb(ok ? BT_VND_OP_RESULT_SUCCESS : BT_VND_OP_RESULT_FAIL);

    return NULL;
}

static int bt_vendor_init(const bt_vendor_callbacks_t *p_cb, unsigned char *local_bdaddr)
{
    if (p_cb == NULL)
        return -1;

    bt_stop_fw_thread();

    pthread_mutex_lock(&g_bt.lock);
    bt_cond_ensure_locked();
    g_bt.cb = p_cb;
    g_bt.stopping = false;
    g_bt.cmd_pending = false;
    g_bt.cmd_done = false;
    if (local_bdaddr != NULL)
        memcpy(g_bt.local_bdaddr, local_bdaddr, 6U);
    else
        memset(g_bt.local_bdaddr, 0, 6U);
    pthread_mutex_unlock(&g_bt.lock);
    return 0;
}

static int bt_vendor_open_userial(int *fd_list)
{
    if (fd_list == NULL)
        return -1;

    int fd = -1;
    for (unsigned int attempt = 0; attempt < 3U; attempt++) {
        fd = bt_sys_open(MINDONE_BT_DEV_PATH, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
            break;
        ALOGW("open(%s) failed (attempt %u/3, errno=%d)", MINDONE_BT_DEV_PATH, attempt + 1U, errno);
        if (attempt + 1U < 3U && !bt_sleep_interruptible(MINDONE_BT_OPEN_RETRY_MS))
            return -1;
    }
    if (fd < 0)
        return -1;

    pthread_mutex_lock(&g_bt.lock);
    if (g_bt.bt_fd >= 0)
        bt_sys_close(g_bt.bt_fd);
    g_bt.bt_fd = fd;
    pthread_mutex_unlock(&g_bt.lock);

    fd_list[CH_CMD] = fd;
    return 1;
}

static int bt_vendor_op(bt_vendor_opcode_t opcode, void *param)
{
    switch (opcode) {
        case BT_VND_OP_POWER_CTRL:
            return 0;

        case BT_VND_OP_FW_CFG: {
            bt_stop_fw_thread();
            cfg_result_cb fail_cb = NULL;
            pthread_mutex_lock(&g_bt.lock);
            bt_cond_ensure_locked();
            g_bt.stopping = false;
            int rc = pthread_create(&g_bt.fw_thread, NULL, bt_fw_cfg_worker, NULL);
            if (rc == 0) {
                g_bt.fw_thread_active = true;
            } else {
                ALOGE("pthread_create(bt_fw_cfg_worker) failed: %d", rc);
                if (g_bt.cb != NULL)
                    fail_cb = g_bt.cb->fwcfg_cb;
            }
            pthread_mutex_unlock(&g_bt.lock);
            if (rc != 0) {
                if (fail_cb != NULL)
                    fail_cb(BT_VND_OP_RESULT_FAIL);
                return -1;
            }
            return 0;
        }

        case BT_VND_OP_SCO_CFG: {
            cfg_result_cb scocfg_cb = NULL;
            pthread_mutex_lock(&g_bt.lock);
            if (g_bt.cb != NULL)
                scocfg_cb = g_bt.cb->scocfg_cb;
            pthread_mutex_unlock(&g_bt.lock);
            if (scocfg_cb != NULL)
                scocfg_cb(BT_VND_OP_RESULT_SUCCESS);
            return 0;
        }

        case BT_VND_OP_USERIAL_OPEN: {
            pthread_mutex_lock(&g_bt.lock);
            g_bt.stopping = false;
            pthread_mutex_unlock(&g_bt.lock);
            return bt_vendor_open_userial((int *)param);
        }

        case BT_VND_OP_USERIAL_CLOSE: {
            bt_stop_fw_thread();
            pthread_mutex_lock(&g_bt.lock);
            int fd = g_bt.bt_fd;
            g_bt.bt_fd = -1;
            pthread_mutex_unlock(&g_bt.lock);
            if (fd >= 0)
                bt_sys_close(fd);
            return 0;
        }

        case BT_VND_OP_GET_LPM_IDLE_TIMEOUT:
            if (param == NULL)
                return -1;
            *(uint32_t *)param = BT_LPM_IDLE_TIMEOUT_MS;
            return 0;

        case BT_VND_OP_LPM_SET_MODE: {
            if (param != NULL && *(const uint8_t *)param == BT_VND_LPM_DISABLE)
                bt_stop_fw_thread();
            cfg_result_cb lpm_cb = NULL;
            pthread_mutex_lock(&g_bt.lock);
            if (g_bt.cb != NULL)
                lpm_cb = g_bt.cb->lpm_cb;
            pthread_mutex_unlock(&g_bt.lock);
            if (lpm_cb != NULL)
                lpm_cb(BT_VND_OP_RESULT_SUCCESS);
            return 0;
        }

        case BT_VND_OP_LPM_WAKE_SET_STATE:
        case BT_VND_OP_SET_AUDIO_STATE:
            return 0;

        case BT_VND_OP_EPILOG: {
            cfg_result_cb epilog_cb = NULL;
            pthread_mutex_lock(&g_bt.lock);
            if (g_bt.cb != NULL)
                epilog_cb = g_bt.cb->epilog_cb;
            pthread_mutex_unlock(&g_bt.lock);
            if (epilog_cb != NULL)
                epilog_cb(BT_VND_OP_RESULT_SUCCESS);
            return 0;
        }

        case BT_VND_OP_SET_FW_ASSERT: {
            pthread_mutex_lock(&g_bt.lock);
            int fd = g_bt.bt_fd;
            pthread_mutex_unlock(&g_bt.lock);
            if (fd < 0)
                return -1;
            unsigned int reason = (param != NULL) ? (unsigned int)(*(const uint8_t *)param) : 0U;
            return bt_sys_ioctl(fd, COMBO_IOCTL_FW_ASSERT, (void *)(uintptr_t)reason) == 0
                       ? 0
                       : -EBUSY;
        }

        case BT_VND_OP_SET_BTHOST: {
            pthread_mutex_lock(&g_bt.lock);
            int fd = g_bt.bt_fd;
            pthread_mutex_unlock(&g_bt.lock);
            if (fd >= 0 && param != NULL) {
                uint8_t dbg[32] = {0};
                const size_t len = strnlen((const char *)param, sizeof(dbg) - 1U);
                memcpy(dbg, param, len);
                (void)bt_sys_ioctl(fd, COMBO_IOCTL_BT_HOST_DEBUG, dbg);
            }
            return 0;
        }

        default:
            return -1;
    }
}

static void bt_vendor_cleanup(void)
{
    bt_stop_fw_thread();

    pthread_mutex_lock(&g_bt.lock);
    int fd = g_bt.bt_fd;
    g_bt.bt_fd = -1;
    g_bt.cb = NULL;
    g_bt.cmd_pending = false;
    g_bt.cmd_done = false;
    pthread_mutex_unlock(&g_bt.lock);

    if (fd >= 0)
        bt_sys_close(fd);
}

__attribute__((visibility("default")))
const bt_vendor_interface_t BLUETOOTH_VENDOR_LIB_INTERFACE = {
    .size = sizeof(bt_vendor_interface_t),
    .init = bt_vendor_init,
    .op = bt_vendor_op,
    .cleanup = bt_vendor_cleanup,
};
