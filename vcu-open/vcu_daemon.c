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
    vcu_service_notify_stop();
}

static void handle_wake_signal(int sig) {
    (void)sig;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --mode=hybrid|open-only      Operating mode (default: hybrid)\n"
            "  --hw-backend=gce|mmio        VENC register backend (default: gce)\n"
            "  --open-vdec-codecs=<list>    Open VDEC codecs: none|h264|hevc|vp9|vp8|mpeg4|h263|all\n"
            "  --vdec-debug                 Enable verbose VDEC MMIO/trace logs\n"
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
    const char *vdec_codecs_arg = NULL;
    uint32_t open_vdec_mask = VDEC_OPEN_CODEC_NONE;
    bool vdec_debug = false;
    int log_level = 2;
    struct vcu_service svc;
    const char *env_dbg;
    int rc;

    env_dbg = getenv("VCU_OPEN_VDEC_DEBUG");
    if (env_dbg && strcmp(env_dbg, "1") == 0) {
        vdec_debug = true;
    }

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
        } else if (strncmp(arg, "--open-vdec-codecs=", 19) == 0) {
            vdec_codecs_arg = arg + 19;
        } else if (strcmp(arg, "--vdec-debug") == 0) {
            vdec_debug = true;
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

    if (vdec_codecs_arg) {
        if (vdec_parse_open_codecs(vdec_codecs_arg, &open_vdec_mask) != 0) {
            fprintf(stderr, "Invalid --open-vdec-codecs value: %s\n", vdec_codecs_arg);
            print_usage(argv[0]);
            return 2;
        }
    } else if (mode == VCU_MODE_OPEN_ONLY) {
        open_vdec_mask = VDEC_OPEN_CODEC_ALL;
    }

    if (vdec_debug && log_level < 3) {
        log_level = 3;
    }

    rc = install_signals();
    if (rc != 0) {
        vcu_log_msg(0, log_level, "failed to install signal handlers rc=%d", rc);
        return 1;
    }

#ifdef __linux__
    (void)prctl(PR_SET_NAME, "v3avpud-64b", 0UL, 0UL, 0UL);
#endif

    rc = vcu_service_init_real_ex(&svc, dev_path, mode, hw_backend,
                                  open_vdec_mask, vdec_debug, log_level);
    if (rc != 0) {
        if (rc == -EACCES) {
            vcu_log_msg(0, log_level, "another vpud owns /dev/vcu (%s): open returned -EACCES", dev_path);
        } else {
            vcu_log_msg(0, log_level, "vcu_service_init_real(%s) failed rc=%d", dev_path, rc);
        }
        return 1;
    }

    vcu_log_msg(2, log_level,
                "v3avpud_open %s started (mode=%s backend=%s hybrid_vdec=%d open_vdec=0x%x vdec_debug=%d)",
                VCU_OPEN_VERSION,
                (mode == VCU_MODE_HYBRID) ? "hybrid" : "open-only",
                (hw_backend == VENC_HW_BACKEND_GCE) ? "gce" : "mmio",
                svc.hybrid_vdec.active ? 1 : 0,
                open_vdec_mask,
                vdec_debug ? 1 : 0);

    rc = vcu_service_run_loop(&svc, &g_stop);
    vcu_service_deinit(&svc);

    vcu_log_msg(2, log_level, "v3avpud_open stopped rc=%d", rc);
    return (rc == 0) ? 0 : 1;
}
