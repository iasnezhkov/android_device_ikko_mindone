/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MINDONE_SCO_CODEC_H
#define MINDONE_SCO_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_SCO_RX_PACKET_BYTES 32u
#define MINDONE_SCO_RX_READ_PACKETS 2u
#define MINDONE_SCO_RX_READ_BYTES (MINDONE_SCO_RX_PACKET_BYTES * MINDONE_SCO_RX_READ_PACKETS)
#define MINDONE_SCO_RX_READ_ALSA_FRAMES (MINDONE_SCO_RX_READ_BYTES / sizeof(int16_t))

#define MINDONE_SCO_TX_PACKET_BYTES 60u
#define MINDONE_SCO_TX_PACKET_ALSA_FRAMES (MINDONE_SCO_TX_PACKET_BYTES / sizeof(int16_t))
#define MINDONE_SCO_PACKET_CLIENT_FRAMES_48K 360u
#define MINDONE_SCO_TX_CLIENT_FRAMES_PER_ALSA_FRAME \
    (MINDONE_SCO_PACKET_CLIENT_FRAMES_48K / MINDONE_SCO_TX_PACKET_ALSA_FRAMES)

struct mindone_sco_rx;
struct mindone_sco_tx;

struct mindone_sco_rx *mindone_sco_rx_create(bool wb);
void mindone_sco_rx_destroy(struct mindone_sco_rx *rx);
int32_t mindone_sco_rx_reset(struct mindone_sco_rx *rx, bool wb);
int32_t mindone_sco_rx_push(struct mindone_sco_rx *rx, const uint8_t *raw, size_t raw_len);
size_t mindone_sco_rx_available(const struct mindone_sco_rx *rx);
size_t mindone_sco_rx_pop(struct mindone_sco_rx *rx, int16_t *dst, size_t frames,
                          uint32_t channels);

struct mindone_sco_tx *mindone_sco_tx_create(bool wb);
void mindone_sco_tx_destroy(struct mindone_sco_tx *tx);
int32_t mindone_sco_tx_reset(struct mindone_sco_tx *tx, bool wb);
int32_t mindone_sco_tx_push(struct mindone_sco_tx *tx, const int16_t *src, size_t frames,
                            uint32_t channels, uint8_t *out_buf, size_t out_cap,
                            size_t *out_bytes);
int32_t mindone_sco_tx_flush_tail(struct mindone_sco_tx *tx, uint8_t *out_buf, size_t out_cap,
                                  size_t *out_bytes);
size_t mindone_sco_tx_staged_frames(const struct mindone_sco_tx *tx);

#ifdef __cplusplus
}
#endif

#endif
