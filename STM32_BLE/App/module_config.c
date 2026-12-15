/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    module_config.c
  * @brief   Simian MultiNav+ module settings + phone-link security gate.
  *          See module_config.h.
  *
  * Storage: one 2 KB flash page reserved by the linker script just below the
  * BLE stack's NVM area (symbol _simian_cfg_start). Writes go through ST's
  * flash_driver, which only erases/programs when the radio is idle long
  * enough, so they are retried from the main loop until a window opens.
  ******************************************************************************
  */
#include "app_common.h"
#include "ble.h"
#include "flash_driver.h"
#include "stm32wb0x_hal.h"
#include "module_config.h"
#include "dual_role_manager.h"
#include "gap_profile.h"
#include <stddef.h>
#include <string.h>
#include <stdio.h>

extern uint32_t _simian_cfg_start[];      /* linker: config page address */
extern uint32_t _simian_flash_base[];     /* linker: start of main flash */

#define CFG_MAGIC          0x564E4D53UL   /* "SMNV" */
#define SEC_PAIR_TIMEOUT   30000U         /* ms an unpaired phone may stay connected */
#define SEC_REQ_DELAY      600U           /* ms after connect before asking to pair */
#define SAVE_GIVE_UP_MS    8000U

typedef struct {
  uint32_t magic;
  uint32_t pin;
  uint8_t  security;
  uint8_t  name_len;
  uint8_t  bonds_ok;          /* 0 = wipe bonds at next boot */
  uint8_t  uart_off;          /* bit0: 1 = UART bridge off (stock debug output). bit1: 1 = status LED off. 0 = both on (default) */
  char     name[20];
  uint32_t crc;
} ModCfg_t;                   /* 36 bytes = 9 words */

static ModCfg_t s_cfg;

/* save state machine */
static enum { SV_IDLE, SV_ERASE, SV_WRITE, SV_REBOOT } s_sv;
static uint8_t  s_sv_word, s_sv_reboot;
static uint32_t s_sv_t0;
static ModCfg_t s_sv_img;

/* security state */
static uint16_t s_phone = 0xFFFF;
static uint32_t s_phone_t0;
static uint8_t  s_authed, s_sec_requested, s_kick;
static uint8_t  s_enc_check;          /* tries left to read the security level after encryption */
static uint32_t s_enc_t;

static uint32_t cfg_crc(const ModCfg_t *c)
{
  const uint8_t *p = (const uint8_t *)c;
  uint32_t h = 2166136261UL;                       /* FNV-1a */
  for (uint32_t i = 0; i < offsetof(ModCfg_t, crc); i++) { h ^= p[i]; h *= 16777619UL; }
  return h;
}

static void cfg_defaults(void)
{
  memset(&s_cfg, 0, sizeof(s_cfg));
  s_cfg.magic = CFG_MAGIC;
  s_cfg.pin = MODCFG_DEFAULT_PIN;
  s_cfg.security = 1;
  s_cfg.name_len = (uint8_t)strlen(MODCFG_DEFAULT_NAME);
  memcpy(s_cfg.name, MODCFG_DEFAULT_NAME, s_cfg.name_len);
  s_cfg.bonds_ok = 0;                              /* drop Just Works bonds from stock FW */
}

void ModuleCfg_Init(void)
{
  const ModCfg_t *f = (const ModCfg_t *)_simian_cfg_start;
  if (f->magic == CFG_MAGIC && f->crc == cfg_crc(f) &&
      f->name_len >= 1 && f->name_len <= MODCFG_NAME_MAX && f->pin <= 999999UL)
  {
    memcpy(&s_cfg, f, sizeof(s_cfg));
    s_cfg.name[s_cfg.name_len] = '\0';
  }
  else cfg_defaults();
}

const char *ModuleCfg_Name(void)     { return s_cfg.name; }
uint8_t     ModuleCfg_NameLen(void)  { return s_cfg.name_len; }
uint32_t    ModuleCfg_Pin(void)      { return s_cfg.pin; }
uint8_t     ModuleCfg_SecurityOn(void) { return s_cfg.security; }
uint8_t     ModuleCfg_BridgeOn(void)   { return (s_cfg.uart_off & 1u) == 0; }
uint8_t     ModuleCfg_LedOn(void)      { return (s_cfg.uart_off & 2u) == 0; }

static void save(uint8_t reboot)
{
  s_cfg.crc = cfg_crc(&s_cfg);
  memcpy(&s_sv_img, &s_cfg, sizeof(s_sv_img));
  s_sv_reboot |= reboot;
  s_sv_word = 0;
  s_sv_t0 = HAL_GetTick();
  s_sv = SV_ERASE;
}

ModCfg_Result_t ModuleCfg_SetName(const uint8_t *name, uint16_t len)
{
  if (s_sv != SV_IDLE) return MODCFG_BUSY;
  while (len && name[len - 1] == ' ') len--;       /* trim trailing spaces */
  if (len < 1 || len > MODCFG_NAME_MAX) return MODCFG_BAD_ARG;
  for (uint16_t i = 0; i < len; i++) if (name[i] < 0x20 || name[i] > 0x7E) return MODCFG_BAD_ARG;
  memset(s_cfg.name, 0, sizeof(s_cfg.name));
  memcpy(s_cfg.name, name, len);
  s_cfg.name_len = (uint8_t)len;
  save(1);
  return MODCFG_OK;
}

ModCfg_Result_t ModuleCfg_SetPin(const uint8_t *d, uint16_t len)
{
  if (s_sv != SV_IDLE) return MODCFG_BUSY;
  if (len != 6) return MODCFG_BAD_ARG;
  uint32_t v = 0;
  for (int i = 0; i < 6; i++) { if (d[i] < '0' || d[i] > '9') return MODCFG_BAD_ARG; v = v * 10 + (d[i] - '0'); }
  s_cfg.pin = v;
  s_cfg.bonds_ok = 0;                              /* old bonds were made with the old PIN */
  save(1);
  return MODCFG_OK;
}

ModCfg_Result_t ModuleCfg_SetSecurity(uint8_t on)
{
  if (s_sv != SV_IDLE) return MODCFG_BUSY;
  s_cfg.security = on ? 1 : 0;
  s_cfg.bonds_ok = 0;
  save(1);
  return MODCFG_OK;
}

ModCfg_Result_t ModuleCfg_SetBridge(uint8_t on)
{
  if (s_sv != SV_IDLE) return MODCFG_BUSY;
  s_cfg.uart_off = (uint8_t)((s_cfg.uart_off & ~1u) | (on ? 0u : 1u));
  save(1);                                         /* UART is set up at boot */
  return MODCFG_OK;
}

ModCfg_Result_t ModuleCfg_SetLed(uint8_t on)
{
  if (s_sv != SV_IDLE) return MODCFG_BUSY;
  s_cfg.uart_off = (uint8_t)((s_cfg.uart_off & ~2u) | (on ? 0u : 2u));
  save(0);                                         /* takes effect at once, no reboot */
  return MODCFG_OK;
}

int ModuleCfg_Describe(char *out, int n)
{
  return snprintf(out, n, "CFG name=%s sec=%s pin=%s paired=%s bridge=%s led=%s",
                  s_cfg.name, s_cfg.security ? "on" : "off",
                  s_cfg.pin == MODCFG_DEFAULT_PIN ? "default" : "custom",
                  s_authed ? "yes" : "no", ModuleCfg_BridgeOn() ? "on" : "off",
                  ModuleCfg_LedOn() ? "on" : "off");
}

uint8_t ModuleCfg_BuildAdvData(uint8_t *o, const uint8_t *bd)
{
  uint8_t i = 0;
  o[i++] = 2; o[i++] = AD_TYPE_FLAGS;
  o[i++] = FLAG_BIT_LE_GENERAL_DISCOVERABLE_MODE | FLAG_BIT_BR_EDR_NOT_SUPPORTED;
  o[i++] = (uint8_t)(s_cfg.name_len + 1); o[i++] = AD_TYPE_COMPLETE_LOCAL_NAME;
  memcpy(&o[i], s_cfg.name, s_cfg.name_len); i += s_cfg.name_len;
  /* Manufacturer data 0xFFFF + own MAC (iOS shows it; modules use it to spot
   * each other now that the name is user-defined). 3+2+16+10 = 31 max. */
  o[i++] = 9; o[i++] = 0xFF; o[i++] = 0xFF; o[i++] = 0xFF;
  memcpy(&o[i], bd, 6); i += 6;
  return i;
}

uint8_t ModuleCfg_AdvHasModuleMarker(const uint8_t *a, uint16_t len)
{
  for (uint16_t i = 0; (uint16_t)(i + 1u) < len; ) {
    uint8_t l = a[i];
    if (l == 0 || (uint16_t)(i + 1u + l) > len) break;
    if (l == 9 && a[i + 1] == 0xFF && a[i + 2] == 0xFF && a[i + 3] == 0xFF) return 1;
    i = (uint16_t)(i + l + 1u);
  }
  return 0;
}

void ModuleCfg_OnBleReady(void)
{
  Gap_profile_set_dev_name(0, s_cfg.name_len, (uint8_t *)s_cfg.name);
  if (!s_cfg.bonds_ok) {
    tBleStatus r = aci_gap_clear_security_db();
    APP_DBG_MSG("Simian: bonds cleared (0x%02X)\n", r);
    s_cfg.bonds_ok = 1;
    save(0);
  }
}

/* --------------------------------------------------------------- security */
static uint16_t phone_handle(void)
{
  DualRole_Context_t *c = DualRole_GetContext();
  return (c && c->phone_connected) ? c->phone_conn_handle : 0xFFFF;
}

/* Debug record, read over SWD (symbol g_simian_dbg). */
volatile struct {
  uint8_t  enc_cnt, enc_status, enc_enabled, lvl_ret, mode, level;
  uint8_t  pair_cnt, pair_status, secreq_ret, secreq_cnt;
  uint16_t enc_conn, phone_at_enc;
} g_simian_dbg;

void ModuleSec_OnPhoneConnected(uint16_t conn)
{
  s_phone = conn; s_phone_t0 = HAL_GetTick();
  s_authed = 0; s_sec_requested = 0; s_kick = 0; s_enc_check = 0;
}

void ModuleSec_OnDisconnected(uint16_t conn)
{
  if (conn == s_phone) { s_phone = 0xFFFF; s_authed = 0; s_kick = 0; }
}

void ModuleSec_OnEncryptionChange(uint16_t conn, uint8_t status, uint8_t enabled)
{
  g_simian_dbg.enc_cnt++; g_simian_dbg.enc_status = status; g_simian_dbg.enc_enabled = enabled;
  g_simian_dbg.enc_conn = conn; g_simian_dbg.phone_at_enc = s_phone;
  if (conn != s_phone && phone_handle() == conn) ModuleSec_OnPhoneConnected(conn);   /* bonded phone re-encrypts fast */
  if (conn != s_phone) return;
  /* The stack updates the link's security level only after this event, so
   * the level is checked from the main loop (ModuleCfg_Process). */
  if (status == 0 && enabled) { s_enc_check = 10; s_enc_t = HAL_GetTick(); }
}

void ModuleSec_OnPairingComplete(uint16_t conn, uint8_t status)
{
  g_simian_dbg.pair_cnt++; g_simian_dbg.pair_status = status;
  if (conn == s_phone && status != 0 && s_cfg.security) s_kick = 1;
}

uint8_t ModuleSec_PhoneAuthed(void) { return s_authed; }

/* App-level unlock: the page sends the 6-digit code after connecting.
 * Web Bluetooth on Windows never answers a Security Request, so OS pairing
 * can't be relied on. A wrong code drops the link at once. */
uint8_t ModuleSec_Unlock(uint16_t conn, const uint8_t *digits, uint16_t len)
{
  uint32_t v = 0;
  if (len != 6) goto bad;
  for (uint16_t i = 0; i < 6; i++) {
    if (digits[i] < '0' || digits[i] > '9') goto bad;
    v = v * 10 + (digits[i] - '0');
  }
  if (v != s_cfg.pin) goto bad;
  if (conn == s_phone) s_authed = 1;
  return 1;
bad:
  if (conn == s_phone) s_kick = 1;
  return 0;
}

uint8_t ModuleSec_Allowed(uint16_t conn)
{
  if (!s_cfg.security) return 1;
  DualRole_Context_t *c = DualRole_GetContext();
  if (c && c->peer_connected && conn == c->peer_conn_handle) return 1;   /* far module relay */
  return (conn == s_phone && s_authed) ? 1 : 0;
}

/* -------------------------------------------------------------- main loop */
void ModuleCfg_Process(void)
{
  uint32_t now = HAL_GetTick();

  /* track the phone handle (the dual-role manager may reclassify a link) */
  uint16_t ph = phone_handle();
  if (ph != s_phone) { if (ph != 0xFFFF) ModuleSec_OnPhoneConnected(ph); else s_phone = 0xFFFF; }

  if (s_enc_check && s_phone != 0xFFFF && now - s_enc_t >= 200) {
    uint8_t mode = 0, level = 0;
    tBleStatus lr = aci_gap_get_security_level(s_phone, &mode, &level);
    g_simian_dbg.lvl_ret = lr; g_simian_dbg.mode = mode; g_simian_dbg.level = level;
    s_enc_t = now;
    if (lr == BLE_STATUS_SUCCESS && level >= 3) { s_authed = 1; s_enc_check = 0; }
    else if (--s_enc_check == 0 && s_cfg.security) s_kick = 1;   /* encrypted, but not with the PIN */
  }

  if (s_cfg.security && s_phone != 0xFFFF && !s_authed) {
    if (s_kick || now - s_phone_t0 > SEC_PAIR_TIMEOUT) {
      APP_DBG_MSG("Simian: phone 0x%04X did not unlock with the code, disconnecting\n", s_phone);
      aci_gap_terminate(s_phone, 0x05);            /* authentication failure */
      s_phone_t0 = now; s_kick = 0;                /* don't spam terminate */
    }
  }

  switch (s_sv) {
    case SV_IDLE: break;
    case SV_ERASE: {
      uint32_t page = ((uint32_t)_simian_cfg_start - (uint32_t)_simian_flash_base) / FLASH_PAGE_SIZE;
      if (FD_EraseSectors(page) == FD_FLASHOP_SUCCESS) s_sv = SV_WRITE;
      break;
    }
    case SV_WRITE: {
      uint32_t *src = (uint32_t *)&s_sv_img;
      while (s_sv_word < sizeof(ModCfg_t) / 4) {
        if (FD_WriteData32((uint32_t)&_simian_cfg_start[s_sv_word], &src[s_sv_word]) != FD_FLASHOP_SUCCESS) break;
        s_sv_word++;
      }
      if (s_sv_word >= sizeof(ModCfg_t) / 4) {
        APP_DBG_MSG("Simian: config saved\n");
        s_sv_t0 = now;
        s_sv = s_sv_reboot ? SV_REBOOT : SV_IDLE;
        s_sv_reboot = 0;
      }
      break;
    }
    case SV_REBOOT:
      if (now - s_sv_t0 > 800) NVIC_SystemReset();  /* lets the reply reach the phone */
      break;
  }
  if ((s_sv == SV_ERASE || s_sv == SV_WRITE) && now - s_sv_t0 > SAVE_GIVE_UP_MS) {
    APP_DBG_MSG("Simian: config save timed out (radio never idle)\n");
    s_sv = SV_IDLE; s_sv_reboot = 0;
  }
}
