/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE-SIMIAN.md).
 * Commercial use requires a separate license from Rev. J. Money / JMSCNC. */
/**
  ******************************************************************************
  * @file    uart_chat_bridge.c
  * @brief   UART <-> far-module chat bridge (CFG_UART_CHAT_BRIDGE).
  *
  *  Wire protocol on USART1 (8N1, CFG_UART_BRIDGE_BAUD, default 115200):
  *
  *  PC -> module (one line per message, LF or CR or CRLF):
  *     any text            chat, sent to the linked far module, split into
  *                         <=50-byte UTF-8-safe chunks (one chat message each)
  *     //text              sends "/text" literally
  *     /help /status /scan /list /link N /drop /debug on|off
  *     /info /name X /pin NNNNNN /security on|off /bridge on|off   (Simian: saved, then reboot)
  *     /v <base64>         one voice packet (<=244 bytes) for the far module's voice channel, no reply
  *
  *  module -> PC (one line each, CRLF):
  *     RX> text            chat from the far module
  *     PH> text            chat typed on THIS module's own phone/PC link
  *     VO> base64          voice packet from the far module (when no Bluetooth phone is listening)
  *     TX> text            echo of a line accepted for sending
  *     OK sent <n> bytes in <m> msg
  *     ERR <reason>
  *     ST  state=.. phone=.. peer=.. rssi=.. name=..
  *     DEV <n> <name> <mac> <rssi>     scan result (n is 1-based, use /link n)
  *     SCAN started | SCAN done <count>
  *     EV  <event>         link/phone/state changes
  *     #   <text>          debug log (only while /debug on) and info
  *
  *  Licensed under the Apache License 2.0, like the rest of the firmware.
  ******************************************************************************
  */
#include "main.h"
#include "app_common.h"
#include "app_ble.h"
#include "ble.h"
#include "chat_server.h"
#include "dual_role_manager.h"
#include "uart_chat_bridge.h"
#include "module_config.h"
#include "voice_server.h"
#include "status_led.h"
#include "usart.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

#if (CFG_UART_CHAT_BRIDGE != 0)

#define BR_RX_RING           1024u   /* voice lines arrive ~17 a second */
#define BR_LINE_MAX          360u    /* "/v " + base64 of a 244-byte voice packet = 331 */
#define BR_CHUNK             CHAT_MESSAGE_MAX_SIZE
#define BR_SEND_TIMEOUT_MS   2000u
#define BR_ADV_RESTORE_MS    10000u
#define BR_LINK_TIMEOUT_MS   20000u
#define BR_SCAN_TIMEOUT_MS   6000u

extern uint8_t scan;  /* app_ble.c: 1 while a peer scan is running */

/* RX ring, filled by the USART1 IRQ */
static volatile uint8_t  s_ring[BR_RX_RING];
static volatile uint16_t s_head;
static volatile uint16_t s_tail;
static volatile uint8_t  s_overflow;

/* line being typed */
static char     s_line[BR_LINE_MAX + 1];
static uint16_t s_line_len;

/* line being sent to the far module */
static uint8_t  s_out[BR_LINE_MAX];
static uint16_t s_out_len;
static uint16_t s_out_pos;
static uint16_t s_out_msgs;
static uint32_t s_out_last;
static uint8_t  s_out_err;

static uint8_t  s_debug = CFG_UART_BRIDGE_DEBUG_DEFAULT;
static uint8_t  s_dbg_mid_line;

static uint8_t  s_local_scan_req;
static uint8_t  s_local_scan_active;
static uint32_t s_local_scan_start;
static uint32_t s_adv_restore_at;
static uint8_t  s_link_watch;
static uint32_t s_link_start;

static uint8_t  s_last_peer;
static uint8_t  s_last_phone;
static uint8_t  s_last_state = 0xEE;

/* ---------------------------------------------------------------- output */
static void raw_putc(uint8_t c)
{
  uint32_t guard = 200000u;               /* never hang if USART is off */
  while (((USART1->ISR & USART_ISR_TXE_TXFNF) == 0u) && (--guard != 0u)) { }
  USART1->TDR = c;
}

static void raw_puts(const char *s)
{
  while (*s) { raw_putc((uint8_t)*s++); }
}

static void line_start(void)
{
  if (s_dbg_mid_line) { raw_puts("\r\n"); s_dbg_mid_line = 0; }
}

static void out_line(const char *prefix, const uint8_t *d, uint16_t n)
{
  line_start();
  raw_puts(prefix);
  for (uint16_t i = 0; i < n; i++)
  {
    uint8_t ch = d[i];
    if (ch == '\r' || ch == '\n' || ch == 0u) { ch = ' '; }
    raw_putc(ch);
  }
  raw_puts("\r\n");
}

static void out_fmt(const char *fmt, ...)
{
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  line_start();
  raw_puts(buf);
  raw_puts("\r\n");
}

/* printf() sink. Debug lines are dropped unless /debug on, and are always
 * prefixed "# " so they can never be mistaken for chat. */
int UartBridge_DebugPutchar(int ch)
{
  if (!ModuleCfg_BridgeOn()) {                     /* bridge off: stock debug output */
    uint8_t c = (uint8_t)ch;
    HAL_UART_Transmit(&huart1, &c, 1, 10);
    return ch;
  }
  if (!s_debug) { return ch; }
  if (ch == '\r') { return ch; }
  if (ch == '\n') { raw_puts("\r\n"); s_dbg_mid_line = 0; return ch; }
  if (!s_dbg_mid_line) { raw_puts("# "); s_dbg_mid_line = 1; }
  raw_putc((uint8_t)ch);
  return ch;
}

/* ---------------------------------------------------------------- input */
void UartBridge_IRQHandler(void)
{
  if (!ModuleCfg_BridgeOn()) return;
  uint32_t isr = USART1->ISR;
  if (isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE))
  {
    USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF;
  }
  while (USART1->ISR & USART_ISR_RXNE_RXFNE)
  {
    uint8_t c = (uint8_t)USART1->RDR;
    uint16_t next = (uint16_t)((s_head + 1u) % BR_RX_RING);
    if (next != s_tail) { s_ring[s_head] = c; s_head = next; }
    else { s_overflow = 1; }
  }
}

void UartBridge_Init(void)
{
  if (!ModuleCfg_BridgeOn()) return;               /* UART stays stock debug output */
  s_head = s_tail = 0;
  USART1->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF;
  USART1->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
  HAL_NVIC_SetPriority(USART1_IRQn, 1, 0);
  HAL_NVIC_EnableIRQ(USART1_IRQn);
  out_fmt("");
  out_fmt("RFOXIA-BRIDGE v1 ready baud=%lu chunk=%u debug=%s",
          (unsigned long)CFG_UART_BRIDGE_BAUD, (unsigned)BR_CHUNK, s_debug ? "on" : "off");
  out_fmt("# type a line + Enter to chat, /help for commands");
}

uint8_t UartBridge_LocalScanAllowed(void)
{
  if (!ModuleCfg_BridgeOn()) return 0;
  return s_local_scan_req;
}

/* ---------------------------------------------------------------- chat hooks */
void UartBridge_OnPeerChat(const uint8_t *data, uint16_t len)
{
  if (!ModuleCfg_BridgeOn()) return;
  out_line("RX> ", data, len);
}

void UartBridge_OnPhoneChat(const uint8_t *data, uint16_t len)
{
  if (!ModuleCfg_BridgeOn()) return;
  out_line("PH> ", data, len);
}

/* ---------------------------------------------------------------- voice (Simian) */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void UartBridge_OnPeerVoice(const uint8_t *data, uint16_t len)
{
  if (!ModuleCfg_BridgeOn() || len == 0u) return;
  line_start();
  raw_puts("VO> ");
  for (uint16_t i = 0; i < len; i += 3u)
  {
    uint32_t v = (uint32_t)data[i] << 16;
    uint8_t  n = (uint8_t)((len - i) >= 3u ? 3u : (len - i));
    if (n > 1u) v |= (uint32_t)data[i + 1u] << 8;
    if (n > 2u) v |= data[i + 2u];
    raw_putc((uint8_t)B64[(v >> 18) & 63u]);
    raw_putc((uint8_t)B64[(v >> 12) & 63u]);
    raw_putc(n > 1u ? (uint8_t)B64[(v >> 6) & 63u] : (uint8_t)'=');
    raw_putc(n > 2u ? (uint8_t)B64[v & 63u] : (uint8_t)'=');
  }
  raw_puts("\r\n");
}

static int b64val(char c)
{
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

/* "/v <base64>": one voice packet straight to the far module's voice write
 * characteristic, exactly like a phone writing ABD1. No reply line: at ~17
 * packets a second a reply would only add load. Late packets are dropped. */
static void cmd_voice(const char *s)
{
  uint8_t  pkt[VOICE_MAX_PACKET];
  uint16_t n = 0;
  uint32_t acc = 0;
  uint8_t  bits = 0;
  for (; *s && *s != '='; s++)
  {
    int v = b64val(*s);
    if (v < 0) return;                        /* garbled line: drop it */
    acc = (acc << 6) | (uint32_t)v;
    bits = (uint8_t)(bits + 6u);
    if (bits >= 8u)
    {
      bits = (uint8_t)(bits - 8u);
      if (n >= sizeof pkt) return;
      pkt[n++] = (uint8_t)(acc >> bits);
    }
  }
  DualRole_Context_t *ctx = DualRole_GetContext();
  if (n == 0u || !ctx->peer_connected || ctx->peer_conn_handle == 0xFFFF) return;
  Led_Activity();
  (void)aci_gatt_clt_write_without_resp(ctx->peer_conn_handle, BLE_GATT_UNENHANCED_ATT_L2CAP_CID,
                                        VOICE_SERVER_GetWriteCharValueHandle(), n, pkt);
}

/* ---------------------------------------------------------------- helpers */
static const char *state_name(uint8_t s)
{
  switch (s)
  {
    case DUAL_STATE_IDLE:            return "IDLE";
    case DUAL_STATE_PHONE_CONNECTED: return "PHONE_CONNECTED";
    case DUAL_STATE_SCANNING:        return "SCANNING";
    case DUAL_STATE_PEER_FOUND:      return "PEER_FOUND";
    case DUAL_STATE_CONNECTING:      return "CONNECTING";
    case DUAL_STATE_PEER_CONNECTED:  return "PEER_CONNECTED";
    case DUAL_STATE_DUAL_ACTIVE:     return "DUAL_ACTIVE";
    case DUAL_STATE_ERROR:           return "ERROR";
    default:                         return "?";
  }
}

static void print_list(void)
{
  for (uint8_t i = 0; i < device_count && i < MAX_DEVICES; i++)
  {
    char name[33];
    uint8_t nl = device_list[i].name_len;
    if (nl > 32u) { nl = 32u; }
    memcpy(name, device_list[i].name, nl);
    name[nl] = '\0';
    for (uint8_t k = 0; k < nl; k++) { if (name[k] == ' ') { name[k] = '_'; } }
    const uint8_t *a = device_list[i].addr;
    out_fmt("DEV %u %s %02X:%02X:%02X:%02X:%02X:%02X %d", (unsigned)(i + 1u),
            nl ? name : "(noname)", a[5], a[4], a[3], a[2], a[1], a[0], (int)device_list[i].rssi);
  }
  out_fmt("SCAN done %u", (unsigned)device_count);
}

static void restart_adv_if_alone(void)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  if (!ctx->phone_connected && !ctx->peer_connected && !ctx->pending_peer_connection)
  {
    APP_BLE_Procedure_Gap_Peripheral(PROC_GAP_PERIPH_ADVERTISE_START_FAST);
    out_fmt("EV advertising");
  }
}

static uint8_t utf8_chunk(const uint8_t *p, uint16_t rem)
{
  uint16_t n = (rem > BR_CHUNK) ? BR_CHUNK : rem;
  if (n < rem)
  {
    uint16_t k = n;
    while (k > 1u && (p[k] & 0xC0u) == 0x80u) { k--; }   /* don't split a code point */
    if (k > 1u) { n = k; }
  }
  return (uint8_t)n;
}

/* ---------------------------------------------------------------- commands */
static void cmd_status(void)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  int8_t rssi = ctx->peer_rssi;
  if (ctx->peer_connected && ctx->peer_conn_handle != 0xFFFF)
  {
    int8_t r = 127;
    if (hci_read_rssi(ctx->peer_conn_handle, &r) == BLE_STATUS_SUCCESS) { rssi = r; ctx->peer_rssi = r; }
  }
  out_fmt("ST state=%u(%s) phone=%u peer=%u rssi=%d name=%s",
          (unsigned)ctx->current_state, state_name((uint8_t)ctx->current_state),
          (unsigned)ctx->phone_connected, (unsigned)ctx->peer_connected,
          ctx->peer_connected ? (int)rssi : 0,
          (ctx->peer_connected && ctx->peer_name[0]) ? ctx->peer_name : "-");
}

static void cmd_scan(void)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  if (ctx->peer_connected) { out_fmt("ERR already linked, /drop first"); return; }
  if (scan || ctx->current_state == DUAL_STATE_SCANNING || ctx->current_state == DUAL_STATE_CONNECTING ||
      ctx->pending_peer_connection)
  {
    out_fmt("ERR busy (state=%s)", state_name((uint8_t)ctx->current_state));
    return;
  }
  s_local_scan_req = 1;
  DualRole_StartPeerScan(NULL);
  s_local_scan_req = 0;
  if (DualRole_GetState() == DUAL_STATE_SCANNING)
  {
    s_local_scan_active = 1;
    s_local_scan_start = HAL_GetTick();
    s_adv_restore_at = 0;
    out_fmt("SCAN started");
  }
  else
  {
    out_fmt("ERR scan did not start");
    if (!ctx->phone_connected)
    {
      DualRole_SetState(DUAL_STATE_IDLE);
      restart_adv_if_alone();
    }
  }
}

static void cmd_link(const char *arg)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  int n = atoi(arg);
  if (n < 1 || n > (int)device_count) { out_fmt("ERR bad index (list has %u, /scan first)", (unsigned)device_count); return; }
  if (ctx->peer_connected) { out_fmt("ERR already linked, /drop first"); return; }
  if (ctx->current_state == DUAL_STATE_SCANNING || ctx->current_state == DUAL_STATE_CONNECTING ||
      ctx->pending_peer_connection || scan)
  {
    out_fmt("ERR busy (state=%s)", state_name((uint8_t)ctx->current_state));
    return;
  }
  DeviceInfo_t *d = &device_list[n - 1];
  memcpy(ctx->peer_bd_addr, d->addr, 6);
  ctx->peer_bd_addr_type = d->addr_type;
  ctx->peer_name[0] = '\0';                 /* refilled from device_list on connect */
  ctx->peer_found = 1;
  ctx->waiting_for_user_connect = 0;
  ctx->retry_count = 0;
  ctx->pending_peer_device_index = (uint8_t)(n - 1);
  ctx->pending_peer_connection = 1;         /* main loop does the actual connect */
  DualRole_SetState(DUAL_STATE_CONNECTING);
  s_adv_restore_at = 0;
  s_link_watch = 1;
  s_link_start = HAL_GetTick();
  out_fmt("LINK connecting to %d", n);
}

static void cmd_drop(void)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  if (!ctx->peer_connected || ctx->peer_conn_handle == 0xFFFF) { out_fmt("ERR not linked"); return; }
  tBleStatus r = aci_gap_terminate(ctx->peer_conn_handle, 0x13);
  if (r == BLE_STATUS_SUCCESS) { out_fmt("DROP requested"); }
  else { out_fmt("ERR drop failed 0x%02X", r); }
}

static void handle_cmd(char *l)
{
  char *arg = l;
  while (*arg && *arg != ' ') { arg++; }
  if (*arg) { *arg++ = '\0'; while (*arg == ' ') { arg++; } }

  if (!strcmp(l, "/v"))                                { cmd_voice(arg); }
  else if (!strcmp(l, "/status") || !strcmp(l, "/s")) { cmd_status(); }
  else if (!strcmp(l, "/scan") || !strcmp(l, "/c"))   { cmd_scan(); }
  else if (!strcmp(l, "/list") || !strcmp(l, "/l"))   { print_list(); }
  else if (!strcmp(l, "/link"))                       { cmd_link(arg); }
  else if (!strcmp(l, "/drop") || !strcmp(l, "/d"))   { cmd_drop(); }
  else if (!strcmp(l, "/debug"))
  {
    if (!strcmp(arg, "on")) { s_debug = 1; } else if (!strcmp(arg, "off")) { s_debug = 0; }
    out_fmt("# debug %s", s_debug ? "on" : "off");
  }
  else if (!strcmp(l, "/info"))                       { char b[80]; ModuleCfg_Describe(b, sizeof b); out_fmt("%s", b); }
  else if (!strcmp(l, "/name") || !strcmp(l, "/pin") || !strcmp(l, "/security") || !strcmp(l, "/bridge") || !strcmp(l, "/led"))
  {
    ModCfg_Result_t r;
    if (l[1] == 'n')      r = ModuleCfg_SetName((const uint8_t *)arg, (uint16_t)strlen(arg));
    else if (l[1] == 'p') r = ModuleCfg_SetPin((const uint8_t *)arg, (uint16_t)strlen(arg));
    else if ((!strcmp(arg, "on") || !strcmp(arg, "off")) && l[1] == 'b') r = ModuleCfg_SetBridge(arg[1] == 'n');
    else if ((!strcmp(arg, "on") || !strcmp(arg, "off")) && l[1] == 'l') r = ModuleCfg_SetLed(arg[1] == 'n');
    else if (!strcmp(arg, "on") || !strcmp(arg, "off")) r = ModuleCfg_SetSecurity(arg[1] == 'n');
    else r = MODCFG_BAD_ARG;
    if (r == MODCFG_OK)        out_fmt("CFG OK saved, rebooting");
    else if (r == MODCFG_BUSY) out_fmt("ERR busy saving");
    else out_fmt("ERR bad value (name 1-16 chars, pin 6 digits, security on|off)");
  }
  else if (!strcmp(l, "/help") || !strcmp(l, "/?"))
  {
    out_fmt("# /status  /scan  /list  /link N  /drop  /debug on|off  (//text sends /text)");
    out_fmt("# /info  /name X  /pin NNNNNN  /security on|off  /bridge off (UART back to 9600 debug)");
  }
  else { out_fmt("ERR unknown command %s (try /help)", l); }
}

static void handle_line(char *l, uint16_t n)
{
  while (n && (l[n - 1] == '\r' || l[n - 1] == ' ')) { l[--n] = '\0'; }
  if (n == 0u) { return; }
  if (l[0] == '/' && !(n > 1u && l[1] == '/')) { handle_cmd(l); return; }
  if (l[0] == '/') { l++; n--; }           /* "//x" -> "/x" */

  DualRole_Context_t *ctx = DualRole_GetContext();
  if (!ctx->peer_connected) { out_fmt("ERR not linked (message dropped)"); return; }
  memcpy(s_out, l, n);
  s_out_len = n;
  s_out_pos = 0;
  s_out_msgs = 0;
  s_out_err = 0;
  s_out_last = HAL_GetTick();
  out_line("TX> ", (const uint8_t *)l, n);
}

/* ---------------------------------------------------------------- pumps */
static void send_pump(void)
{
  if (s_out_len == 0u) { return; }
  DualRole_Context_t *ctx = DualRole_GetContext();
  uint16_t rem = (uint16_t)(s_out_len - s_out_pos);
  if (!ctx->peer_connected || ctx->peer_conn_handle == 0xFFFF)
  {
    out_fmt("ERR link lost, %u bytes not sent", (unsigned)rem);
    s_out_len = 0;
    return;
  }
  if ((HAL_GetTick() - s_out_last) > BR_SEND_TIMEOUT_MS)
  {
    out_fmt("ERR send timeout (0x%02X), %u bytes not sent", s_out_err, (unsigned)rem);
    s_out_len = 0;
    return;
  }
  uint8_t n = utf8_chunk(&s_out[s_out_pos], rem);
  /* Same write the phone's ABC1 message takes in chat_server_app.c: a
   * write-without-response to the far module's chat write characteristic
   * (identical firmware -> identical handle). Works as central or peripheral. */
  tBleStatus r = aci_gatt_clt_write_without_resp(ctx->peer_conn_handle,
                                                 BLE_GATT_UNENHANCED_ATT_L2CAP_CID,
                                                 CHAT_SERVER_GetWriteCharValueHandle(),
                                                 n, &s_out[s_out_pos]);
  if (r == BLE_STATUS_SUCCESS)
  {
    s_out_pos = (uint16_t)(s_out_pos + n);
    s_out_msgs++;
    s_out_last = HAL_GetTick();
    if (s_out_pos >= s_out_len)
    {
      out_fmt("OK sent %u bytes in %u msg", (unsigned)s_out_len, (unsigned)s_out_msgs);
      s_out_len = 0;
    }
  }
  else
  {
    s_out_err = (uint8_t)r;                 /* TX buffers busy etc: retry next pass */
  }
}

static void watchers(void)
{
  DualRole_Context_t *ctx = DualRole_GetContext();
  uint32_t now = HAL_GetTick();

  /* local scan finished (or got stuck) */
  if (s_local_scan_active)
  {
    if (!scan && ctx->current_state != DUAL_STATE_SCANNING)
    {
      s_local_scan_active = 0;
      print_list();
      if (!ctx->phone_connected && !ctx->peer_connected) { s_adv_restore_at = now + BR_ADV_RESTORE_MS; if (!s_adv_restore_at) s_adv_restore_at = 1; }
    }
    else if ((now - s_local_scan_start) > BR_SCAN_TIMEOUT_MS)
    {
      s_local_scan_active = 0;
      aci_gap_terminate_proc(GAP_GENERAL_DISCOVERY_PROC);
      scan = 0;
      if (ctx->current_state == DUAL_STATE_SCANNING)
      {
        DualRole_SetState(ctx->phone_connected ? DUAL_STATE_PHONE_CONNECTED : DUAL_STATE_IDLE);
      }
      out_fmt("ERR scan timeout");
      print_list();
      if (!ctx->phone_connected) { restart_adv_if_alone(); }
    }
  }

  /* our own /link attempt */
  if (s_link_watch)
  {
    if (ctx->peer_connected)
    {
      s_link_watch = 0;
    }
    else if (!ctx->pending_peer_connection &&
             (ctx->current_state == DUAL_STATE_ERROR ||
              (ctx->current_state == DUAL_STATE_CONNECTING && (now - s_link_start) > BR_LINK_TIMEOUT_MS)))
    {
      s_link_watch = 0;
      if (ctx->current_state == DUAL_STATE_CONNECTING)
      {
        aci_gap_terminate_proc(GAP_DIRECT_CONNECTION_ESTABLISHMENT_PROC);
      }
      out_fmt("EV link failed");
      if (ctx->phone_connected)
      {
        DualRole_SetState(DUAL_STATE_PHONE_CONNECTED);
        APP_BLE_Procedure_Gap_Peripheral(PROC_GAP_PERIPH_ADVERTISE_START_FAST);
      }
      else
      {
        DualRole_SetState(DUAL_STATE_IDLE);
        restart_adv_if_alone();
      }
    }
  }

  /* after a local scan nobody linked: make sure we are discoverable again */
  if (s_adv_restore_at && (int32_t)(now - s_adv_restore_at) >= 0)
  {
    s_adv_restore_at = 0;
    if (ctx->current_state != DUAL_STATE_SCANNING && ctx->current_state != DUAL_STATE_CONNECTING)
    {
      restart_adv_if_alone();
    }
  }

  /* events */
  if (ctx->peer_connected != s_last_peer)
  {
    s_last_peer = ctx->peer_connected;
    if (s_last_peer) { out_fmt("EV peer linked name=%s", ctx->peer_name[0] ? ctx->peer_name : "-"); }
    else             { out_fmt("EV peer lost"); }
  }
  if (ctx->phone_connected != s_last_phone)
  {
    s_last_phone = ctx->phone_connected;
    out_fmt("EV phone %s", s_last_phone ? "connected" : "disconnected");
  }
  if ((uint8_t)ctx->current_state != s_last_state)
  {
    s_last_state = (uint8_t)ctx->current_state;
    out_fmt("EV state %u %s", (unsigned)s_last_state, state_name(s_last_state));
  }
}

void UartBridge_Process(void)
{
  if (!ModuleCfg_BridgeOn()) return;
  if (s_overflow) { s_overflow = 0; out_fmt("ERR uart rx overflow"); }

  while (s_out_len == 0u && s_tail != s_head)
  {
    uint8_t c = s_ring[s_tail];
    s_tail = (uint16_t)((s_tail + 1u) % BR_RX_RING);
    if (c == '\n' || c == '\r')
    {
      s_line[s_line_len] = '\0';
      handle_line(s_line, s_line_len);
      s_line_len = 0;
    }
    else if (c == 0x08u || c == 0x7Fu)
    {
      if (s_line_len) { s_line_len--; }
    }
    else if (s_line_len < BR_LINE_MAX)
    {
      s_line[s_line_len++] = (char)c;
    }
    else
    {
      s_line[s_line_len] = '\0';            /* overlong line: send what we have */
      handle_line(s_line, s_line_len);
      s_line[0] = (char)c;
      s_line_len = 1;
    }
  }

  send_pump();
  watchers();
}

#endif /* CFG_UART_CHAT_BRIDGE */
