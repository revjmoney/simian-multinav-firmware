/* Simian MultiNav+ addition. Copyright (c) 2026 Rev. J. Money / JMSCNC.
 * Licensed under the PolyForm Noncommercial License 1.0.0 (see LICENSE-SIMIAN.md).
 * Breathing status LED on PB8 (CON3 EXTI8); blinks on chat/voice traffic. */
#ifndef STATUS_LED_H
#define STATUS_LED_H

void Led_Init(void);
void Led_Process(void);     /* call every main-loop pass */
void Led_Activity(void);    /* any packet in or out */

#endif
