/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#define _GNU_SOURCE

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "vcu_ipc.h"

#define VCU_OPEN_VERSION "1.0.0"

static volatile sig_atomic_t g_stop = 0;

static void handle_stop_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void handle_wake_signal(int sig) {
    (void)sig;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --mode=hybrid|open-only      Operating mode (default: hybrid)\n"
            "  --hw-backend=gce|mmio        VENC register backend (default: gce)\n"
            "  --device=<path>              VCU char device (default: /dev/vcu)\n"
            "  --log-level=<0..3>           Log verbosity (default: 2)\n"
            "  --version                    Print version and exit\n"
            "  --help                       Show this help and exit\n",
            prog ? prog : "v3avpud_open");
}

static int install_signals(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGTERM, &sa, NULL) != 0) {
        return -errno;
    }
    if (sigaction(SIGINT, &sa, NULL) != 0) {
        return -errno;
    }
    sa.sa_handler = handle_wake_signal;
    if (sigaction(SIGUSR1, &sa, NULL) != 0) {
        return -errno;
    }
    (void)signal(SIGPIPE, SIG_IGN);
    return 0;
}

int main(int argc, char **argv) {
    enum vcu_daemon_mode mode = VCU_MODE_HYBRID;
    enum venc_hw_backend_type hw_backend = VENC_HW_BACKEND_GCE;
    const char *dev_path = VCU_DEVICE_PATH_DEFAULT;
    int log_level = 2;
    struct vcu_service svc;
    int rc;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--mode=hybrid") == 0) {
            mode = VCU_MODE_HYBRID;
        } else if (strcmp(arg, "--mode=open-only") == 0) {
            mode = VCU_MODE_OPEN_ONLY;
        } else if (strcmp(arg, "--hw-backend=mmio") == 0) {
            hw_backend = VENC_HW_BACKEND_MMIO;
        } else if (strcmp(arg, "--hw-backend=gce") == 0) {
            hw_backend = VENC_HW_BACKEND_GCE;
        } else if (strncmp(arg, "--device=", 9) == 0) {
            dev_path = arg + 9;
        } else if (strncmp(arg, "--log-level=", 12) == 0) {
            char *endp = NULL;
            long val = strtol(arg + 12, &endp, 10);
            if (!endp || *endp != '\0' || val < 0L || val > 3L) {
                print_usage(argv[0]);
                return 2;
            }
            log_level = (int)val;
        } else if (strcmp(arg, "--version") == 0) {
            printf("v3avpud_open %s (fw_ver=%s)\n", VCU_OPEN_VERSION, VCU_FW_VERSION_STR);
            return 0;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }

    rc = install_signals();
    if (rc != 0) {
        vcu_log_msg(0, log_level, "failed to install signal handlers rc=%d", rc);
        return 1;
    }

#ifdef __linux__
    (void)prctl(PR_SET_NAME, "v3avpud-64b", 0UL, 0UL, 0UL);
#endif

    rc = vcu_service_init_real(&svc, dev_path, mode, hw_backend, log_level);
    if (rc != 0) {
        if (rc == -EACCES) {
            vcu_log_msg(0, log_level, "another vpud owns /dev/vcu (%s): open returned -EACCES", dev_path);
        } else {
            vcu_log_msg(0, log_level, "vcu_service_init_real(%s) failed rc=%d", dev_path, rc);
        }
        return 1;
    }

    vcu_log_msg(2, log_level, "v3avpud_open %s started (mode=%s backend=%s hybrid_vdec=%d)",
                VCU_OPEN_VERSION,
                (mode == VCU_MODE_HYBRID) ? "hybrid" : "open-only",
                (hw_backend == VENC_HW_BACKEND_GCE) ? "gce" : "mmio",
                svc.hybrid_vdec.active ? 1 : 0);

    rc = vcu_service_run_loop(&svc, &g_stop);
    vcu_service_deinit(&svc);

    vcu_log_msg(2, log_level, "v3avpud_open stopped rc=%d", rc);
    return (rc == 0) ? 0 : 1;
}
