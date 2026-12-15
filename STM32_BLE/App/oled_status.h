/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (see LICENSE-SIMIAN.md).
 *
 * Optional 0.96" SSD1306 OLED (128x64, I2C 0x3C or 0x3D) on CON3 (I2C2: PA14 SDA, PA13 SCL).
 * Found at boot or not at all: with no screen every call returns at once.
 */
#ifndef OLED_STATUS_H
#define OLED_STATUS_H

#include <stdint.h>

void    Oled_Init(void);                                  /* probe + init, after MX_I2C2_Init */
void    Oled_Process(void);                               /* main loop: redraw, one page per call */
void    Oled_OnChat(const uint8_t *data, uint16_t len, uint8_t from_far);
uint8_t Oled_Present(void);

#endif
