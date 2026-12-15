/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    voice_server.c
  * @brief   Voice relay service (Simian MultiNav+). See voice_server.h.
  *
  * Same relay rules as the chat service (chat_server_app.c), but:
  *   - packets up to 244 bytes instead of 50, so one Opus frame never needs
  *     splitting and there are fewer radio packets per second;
  *   - no APP_DBG_MSG on the relay path: debug printing blocks for every
  *     relayed packet and would add delay at 15+ packets per second;
  *   - registered after every other service, so no existing attribute handle
  *     moves (gatt_client_app.c hard-codes the peer's sensor handles).
  * Both modules must run this firmware: the far module's handle is assumed to
  * equal ours, as the chat relay already does.
  ******************************************************************************
  */
#include "app_common.h"
#include "ble.h"
#include "ble_evt.h"
#include "voice_server.h"
#include "dual_role_manager.h"
#include "module_config.h"
#include "status_led.h"
#include "uart_chat_bridge.h"

#define CHAR_VALUE_OFFSET   1
#define CHAR_CCCD_OFFSET    2

#define VOICE_SERVICE_UUID  0xfb,0x34,0x9b,0x5f,0x80,0x00,0x00,0x80,0x00,0x10,0x00,0x00,0xd0,0xab,0x00,0x00
#define VOICE_WRITE_UUID    0xfb,0x34,0x9b,0x5f,0x80,0x00,0x00,0x80,0x00,0x10,0x00,0x00,0xd1,0xab,0x00,0x00
#define VOICE_NOTIFY_UUID   0xfb,0x34,0x9b,0x5f,0x80,0x00,0x00,0x80,0x00,0x10,0x00,0x00,0xd2,0xab,0x00,0x00

BLE_GATT_SRV_CCCD_DECLARE(voice_notify, CFG_BLE_NUM_RADIO_TASKS, BLE_GATT_SRV_CCCD_PERM_DEFAULT,
                          BLE_GATT_SRV_OP_MODIFIED_EVT_ENABLE_FLAG);

static uint8_t voice_write_buf[VOICE_MAX_PACKET];
static uint8_t voice_notify_buf[VOICE_MAX_PACKET];

static ble_gatt_val_buffer_def_t voice_write_buf_def = {
  .op_flags = BLE_GATT_SRV_OP_MODIFIED_EVT_ENABLE_FLAG | BLE_GATT_SRV_OP_VALUE_VAR_LENGTH_FLAG,
  .val_len = VOICE_MAX_PACKET,
  .buffer_len = sizeof(voice_write_buf),
  .buffer_p = voice_write_buf
};
static ble_gatt_val_buffer_def_t voice_notify_buf_def = {
  .op_flags = BLE_GATT_SRV_OP_MODIFIED_EVT_ENABLE_FLAG | BLE_GATT_SRV_OP_VALUE_VAR_LENGTH_FLAG,
  .val_len = VOICE_MAX_PACKET,
  .buffer_len = sizeof(voice_notify_buf),
  .buffer_p = voice_notify_buf
};

static const ble_gatt_chr_def_t voice_chars[] = {
  {
    .properties = BLE_GATT_SRV_CHAR_PROP_WRITE_NO_RESP,
    .permissions = BLE_GATT_SRV_PERM_NONE,
    .min_key_size = 0x10,
    .uuid = BLE_UUID_INIT_128(VOICE_WRITE_UUID),
    .val_buffer_p = &voice_write_buf_def
  },
  {
    .properties = BLE_GATT_SRV_CHAR_PROP_NOTIFY,
    .permissions = BLE_GATT_SRV_PERM_NONE,
    .min_key_size = 0x10,
    .uuid = BLE_UUID_INIT_128(VOICE_NOTIFY_UUID),
    .descrs = { .descrs_p = &BLE_GATT_SRV_CCCD_DEF_NAME(voice_notify), .descr_count = 1U },
    .val_buffer_p = &voice_notify_buf_def
  },
};

static const ble_gatt_srv_def_t voice_service = {
  .type = BLE_GATT_SRV_PRIMARY_SRV_TYPE,
  .uuid = BLE_UUID_INIT_128(VOICE_SERVICE_UUID),
  .chrs = { .chrs_p = (ble_gatt_chr_def_t *)voice_chars, .chr_count = 2U },
};

static uint16_t s_write_decl, s_notify_decl;
static uint8_t  s_notify_on;
static VOICE_SERVER_Stats_t s_stats;

static void voice_relay(uint16_t from, const uint8_t *data, uint16_t len)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  if (ctx == NULL || len == 0 || len > VOICE_MAX_PACKET) { s_stats.dropped++; return; }

  if (!ModuleSec_Allowed(from)) { s_stats.dropped++; return; }   /* phone must pair with PIN */
  Led_Activity();                                              /* Simian: blink while voice flows */

  if (from == ctx->phone_conn_handle) {
    s_stats.from_phone++;
    if (!ctx->peer_connected) { s_stats.dropped++; return; }
    if (aci_gatt_clt_write_without_resp(ctx->peer_conn_handle, BLE_GATT_UNENHANCED_ATT_L2CAP_CID,
                                        s_write_decl + CHAR_VALUE_OFFSET, len, (uint8_t *)data) == BLE_STATUS_SUCCESS)
      s_stats.to_peer++;
    else
      s_stats.dropped++;   /* TX queue full: drop, voice must not build up delay */
  }
  else if (from == ctx->peer_conn_handle) {
    s_stats.from_peer++;
    if (!ctx->phone_connected || !s_notify_on) {       /* no Bluetooth listener: hand it to the serial bridge */
      if (ModuleCfg_BridgeOn()) { UartBridge_OnPeerVoice(data, len); s_stats.to_phone++; }
      else s_stats.dropped++;
      return;
    }
    if (aci_gatt_srv_notify(ctx->phone_conn_handle, BLE_GATT_UNENHANCED_ATT_L2CAP_CID,
                            s_notify_decl + CHAR_VALUE_OFFSET, GATT_NOTIFICATION, len, (uint8_t *)data) == BLE_STATUS_SUCCESS)
      s_stats.to_phone++;
    else
      s_stats.dropped++;
  }
  else s_stats.dropped++;
}

static BLEEVT_EvtAckStatus_t VOICE_SERVER_EventHandler(aci_blecore_event *p_evt)
{
  if (p_evt->ecode != ACI_GATT_SRV_ATTRIBUTE_MODIFIED_VSEVT_CODE) return BLEEVT_NoAck;
  aci_gatt_srv_attribute_modified_event_rp0 *m = (aci_gatt_srv_attribute_modified_event_rp0 *)p_evt->data;

  if (m->Attr_Handle == s_notify_decl + CHAR_CCCD_OFFSET) {
    s_notify_on = (m->Attr_Data_Length > 0) && (m->Attr_Data[0] & BLE_GATT_SRV_CCCD_NOTIFICATION);
    return BLEEVT_Ack;
  }
  if (m->Attr_Handle == s_write_decl + CHAR_VALUE_OFFSET) {
    voice_relay(m->Connection_Handle, m->Attr_Data, m->Attr_Data_Length);
    return BLEEVT_Ack;
  }
  return BLEEVT_NoAck;
}

void VOICE_SERVER_Init(void)
{
  BLEEVT_RegisterGattEvtHandler(VOICE_SERVER_EventHandler);
  tBleStatus ret = aci_gatt_srv_add_service((ble_gatt_srv_def_t *)&voice_service);
  s_write_decl  = aci_gatt_srv_get_char_decl_handle((ble_gatt_chr_def_t *)&voice_chars[0]);
  s_notify_decl = aci_gatt_srv_get_char_decl_handle((ble_gatt_chr_def_t *)&voice_chars[1]);
  APP_DBG_MSG("  Voice service: write VALUE=0x%04X, notify VALUE=0x%04X (add_service ret=0x%02X)\n",
              s_write_decl + CHAR_VALUE_OFFSET, s_notify_decl + CHAR_VALUE_OFFSET, ret);
}

uint16_t VOICE_SERVER_GetWriteCharValueHandle(void) { return s_write_decl + CHAR_VALUE_OFFSET; }
const VOICE_SERVER_Stats_t *VOICE_SERVER_GetStats(void) { return &s_stats; }
