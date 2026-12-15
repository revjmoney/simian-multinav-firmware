/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (see LICENSE-SIMIAN.md).
 *
 * Status LED on PB8 (CON3 "EXTI8"): LED + 330 ohm resistor to GND.
 *  - idle: breathes forever, fading in and all the way out to off (4 s cycle)
 *  - chat or voice going in or out: fast blink while the traffic lasts
 *  - setting off (Settings tab, 0xC7, /led off): pin driven low, LED dark
 * The WB07 has only TIM1 (used by the IMU), so dimming is a first-order sigma-delta
 * run from the main loop: the loop is fast enough that it looks steady.
 * Note: PB8 is the air-quality sensor's interrupt on RFOXiA's sensor board. With that
 * board fitted, switch the LED off.
 */
#include "status_led.h"
#include "module_config.h"
#include "stm32wb0x_hal.h"

#define LED_PORT     GPIOB
#define LED_PIN      GPIO_PIN_8
#define BREATH_MS    4000U
#define ACT_HOLD_MS  150U        /* keep blinking this long after the last packet */
#define BLINK_MS     50U

static uint8_t  s_ready;
static uint16_t s_acc;
static uint32_t s_act_t;
static uint8_t  s_act;

static inline void led_set(uint8_t on)
{
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void Led_Init(void)
{
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOB_CLK_ENABLE();
  g.Pin = LED_PIN; g.Mode = GPIO_MODE_OUTPUT_PP; g.Pull = GPIO_NOPULL; g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LED_PORT, &g);
  led_set(0);
  s_ready = 1;
}

void Led_Activity(void)
{
  s_act_t = HAL_GetTick();
  s_act = 1;
}

/* 0..255 brightness for the breath, perceptually even (squared) */
static uint16_t breath_level(uint32_t now)
{
  uint32_t ph = now % BREATH_MS;
  uint32_t half = BREATH_MS * 2U / 5U;           /* 1.6 s up, 1.6 s down, 0.8 s dark */
  uint32_t lin;
  if (ph < half)            lin = (ph * 255U) / half;
  else if (ph < 2U * half)  lin = ((2U * half - ph) * 255U) / half;
  else                      lin = 0;
  return (uint16_t)((lin * lin) / 255U);
}

void Led_Process(void)
{
  if (!s_ready) return;
  if (!ModuleCfg_LedOn()) { led_set(0); return; }
  uint32_t now = HAL_GetTick();

  if (s_act) {
    if (now - s_act_t > ACT_HOLD_MS) s_act = 0;
    else { led_set(((now / BLINK_MS) & 1U) == 0U); return; }
  }

  uint16_t lvl = breath_level(now);
  s_acc = (uint16_t)(s_acc + lvl);
  if (s_acc >= 255U) { s_acc = (uint16_t)(s_acc - 255U); led_set(1); }
  else led_set(0);
}
