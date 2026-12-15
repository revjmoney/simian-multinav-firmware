/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    module_config.h
  * @brief   Simian MultiNav+: per-module settings kept in flash (module name,
  *          BLE pairing PIN, security on/off) and the phone-link security gate.
  *
  *  Name   1-16 printable ASCII chars. Advertised as the BLE name and used as
  *         the GAP device name. Default "RFOXiA BLE" (what the official app
  *         and older firmware expect).
  *  PIN    6 digits, default 696969. With security on, a phone must pair
  *         using this PIN (LE Secure Connections, passkey entry, MITM) before
  *         any write from it is accepted, and is disconnected if it has not
  *         paired within 30 s. Changing the PIN or turning security on/off
  *         wipes all bonds, so every phone has to pair again.
  *
  *  Name/PIN/security changes are saved to flash, then the module reboots
  *  (about 1 s) so advertising, GAP name and pairing all pick them up.
  *
  *  Config commands, phone side: write to the BConnection B_STATE char
  *    0xC1 <name bytes>        set name
  *    0xC2 <6 ASCII digits>    set PIN
  *    0xC3 '0' | '1'           security off / on
  *    0xC4                     query; reply on B_STATE is ASCII "CFG ..."
  *  Serial bridge: /name X, /pin NNNNNN, /security on|off, /info
  *  The PIN itself is never sent back over the air.
  ******************************************************************************
  */
#ifndef MODULE_CONFIG_H
#define MODULE_CONFIG_H

#include <stdint.h>

#define MODCFG_NAME_MAX       16
#define MODCFG_DEFAULT_NAME   "RFOXiA BLE"
#define MODCFG_DEFAULT_PIN    696969UL

#define MODCFG_CMD_SET_NAME   0xC1
#define MODCFG_CMD_SET_PIN    0xC2
#define MODCFG_CMD_SECURITY   0xC3
#define MODCFG_CMD_INFO       0xC4
#define MODCFG_CMD_UNLOCK     0xC5   /* + 6 ASCII digits: unlock this link with the code */
#define MODCFG_CMD_BRIDGE     0xC6   /* + '1' bridge on / '0' off (UART back to stock debug); saved, reboot */
#define MODCFG_CMD_LED        0xC7   /* + '1' status LED on / '0' off; saved, no reboot */

typedef enum { MODCFG_OK = 0, MODCFG_BAD_ARG, MODCFG_BUSY } ModCfg_Result_t;

void        ModuleCfg_Init(void);                 /* load from flash; call before BLE init */
const char *ModuleCfg_Name(void);
uint8_t     ModuleCfg_NameLen(void);
uint32_t    ModuleCfg_Pin(void);
uint8_t     ModuleCfg_SecurityOn(void);
uint8_t     ModuleCfg_BridgeOn(void);             /* UART chat bridge on CON4 enabled? */
ModCfg_Result_t ModuleCfg_SetBridge(uint8_t on);
uint8_t     ModuleCfg_LedOn(void);                /* breathing status LED on PB8 (CON3 EXTI8) enabled? */
ModCfg_Result_t ModuleCfg_SetLed(uint8_t on);

ModCfg_Result_t ModuleCfg_SetName(const uint8_t *name, uint16_t len);
ModCfg_Result_t ModuleCfg_SetPin(const uint8_t *digits, uint16_t len);
ModCfg_Result_t ModuleCfg_SetSecurity(uint8_t on);
int         ModuleCfg_Describe(char *out, int out_len);   /* "CFG name=... sec=on ..." */

/* Builds the legacy advertising payload: flags, name, RFOXiA MAC marker. */
uint8_t     ModuleCfg_BuildAdvData(uint8_t *out, const uint8_t *bd_addr);
/* True if an advertising payload carries the RFOXiA module marker. */
uint8_t     ModuleCfg_AdvHasModuleMarker(const uint8_t *adv, uint16_t len);

/* Called once after aci_gap_set_security_requirements(). */
void        ModuleCfg_OnBleReady(void);
/* Main loop: deferred flash writes, reboot, security timeout. */
void        ModuleCfg_Process(void);

/* Security gate */
void        ModuleSec_OnPhoneConnected(uint16_t conn);
void        ModuleSec_OnDisconnected(uint16_t conn);
void        ModuleSec_OnEncryptionChange(uint16_t conn, uint8_t status, uint8_t enabled);
void        ModuleSec_OnPairingComplete(uint16_t conn, uint8_t status);
uint8_t     ModuleSec_Allowed(uint16_t conn);      /* may this connection write to us? */
uint8_t     ModuleSec_PhoneAuthed(void);
uint8_t     ModuleSec_Unlock(uint16_t conn, const uint8_t *digits, uint16_t len);  /* 1 = ok */

#endif /* MODULE_CONFIG_H */
