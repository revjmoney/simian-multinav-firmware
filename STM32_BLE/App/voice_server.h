/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    voice_server.h
  * @brief   Voice relay service (Simian MultiNav+): carries compressed voice
  *          frames phone -> module -> far module -> far phone, up to 244 bytes
  *          per packet, with no logging on the hot path.
  *
  *   Service 0000ABD0-0000-1000-8000-00805F9B34FB
  *     ABD1  Write Without Response  phone sends voice frames here
  *     ABD2  Notify                  module delivers far voice frames here
  *
  *   The payload is opaque to the firmware. The Simian MultiNav+ page sends
  *   [0xF5][seq][frag][Opus bytes...] and [0xF6][seq] for end of transmission.
  ******************************************************************************
  */
#ifndef VOICE_SERVER_H
#define VOICE_SERVER_H

#include <stdint.h>
#include "ble_status.h"

#define VOICE_MAX_PACKET   244   /* CFG_BLE_ATT_MTU_MAX (247) - 3 */

typedef struct {
  uint32_t from_phone;      /* packets the local phone wrote */
  uint32_t to_peer;         /* forwarded to the far module */
  uint32_t from_peer;       /* packets the far module wrote */
  uint32_t to_phone;        /* delivered to the local phone */
  uint32_t dropped;         /* no link, notifications off, or stack busy */
} VOICE_SERVER_Stats_t;

void VOICE_SERVER_Init(void);
uint16_t VOICE_SERVER_GetWriteCharValueHandle(void);
const VOICE_SERVER_Stats_t *VOICE_SERVER_GetStats(void);

#endif /* VOICE_SERVER_H */
