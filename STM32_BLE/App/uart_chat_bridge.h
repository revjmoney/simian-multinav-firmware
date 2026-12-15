/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    uart_chat_bridge.h
  * @brief   UART <-> far-module chat bridge on USART1 (PB14 RX / PB15 TX).
  *          Lets a module wired to a plain USB-serial adapter chat with the
  *          far module without any phone/PC Bluetooth link.
  *          Enabled with CFG_UART_CHAT_BRIDGE (app_conf.h). Apache-2.0.
  ******************************************************************************
  */
#ifndef UART_CHAT_BRIDGE_H
#define UART_CHAT_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "app_conf.h"

#ifndef CFG_UART_CHAT_BRIDGE
#define CFG_UART_CHAT_BRIDGE 0
#endif

#if (CFG_UART_CHAT_BRIDGE != 0)
void    UartBridge_Init(void);              /* after MX_USART1_UART_Init()            */
void    UartBridge_Process(void);           /* call every main-loop pass              */
void    UartBridge_IRQHandler(void);        /* from USART1_IRQHandler                 */
int     UartBridge_DebugPutchar(int ch);    /* printf sink (debug, gated + prefixed)  */
void    UartBridge_OnPeerChat(const uint8_t *data, uint16_t len);   /* far -> UART   */
void    UartBridge_OnPhoneChat(const uint8_t *data, uint16_t len);  /* our phone/PC  */
void    UartBridge_OnPeerVoice(const uint8_t *data, uint16_t len);  /* far voice -> "VO> base64" */
uint8_t UartBridge_LocalScanAllowed(void);  /* lets /scan run with no phone attached  */
#endif

#ifdef __cplusplus
}
#endif
#endif /* UART_CHAT_BRIDGE_H */
