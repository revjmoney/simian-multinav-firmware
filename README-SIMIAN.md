# Simian MultiNav+ firmware

Simian MultiNav+ by Rev. J. Money / JMSCNC: a fork of RFOXiA's MultiNav Pro+ BLE module firmware
(STM32WB07, upstream V2.5) with:

- **Voice relay:** a dedicated GATT service (0000ABD0, up to 244 bytes per packet) carried between the two modules.
- **Module name and access code:** set over Bluetooth (`0xC1`..`0xC7` on the B_STATE characteristic) or serial. A phone or PC must send the code (default 696969) before the module accepts anything from it.
- **UART chat bridge:** 115200 baud on CON4 (PB14/PB15), saved on/off switch.
- **Optional 0.96" OLED status screen** (SSD1306 on CON3, I2C2).
- **Optional breathing status LED** on PB8 (CON3 EXTI8) that blinks on traffic.

The web page, Android app downloads, ready-built hex files and wiring notes are at
https://github.com/revjmoney/rfoxia-chat. The Simian changes are in the commits on top of RFOXiA's
history; the new files are under `STM32_BLE/App/` (`module_config.*`, `voice_server.*`,
`uart_chat_bridge.*`, `oled_status.*`, `status_led.*`).

## Building

Open the project in STM32CubeIDE and build, or build from the command line with Arm GNU Toolchain 13.3
(`arm-none-eabi-gcc`) using the same sources, include paths and linker script (`STM32WB07CCVX_FLASH.ld`)
as the `.cproject`. Flash with an ST-Link:

```
STM32_Programmer_CLI -c port=SWD -w firmware.hex -v -rst
```

## License

- RFOXiA's and ST's code keeps its own licenses (see [LICENSE](LICENSE) and the headers in each file).
- The Simian additions are under the PolyForm Noncommercial License 1.0.0 (see
  [LICENSE-SIMIAN.md](LICENSE-SIMIAN.md) and [NOTICE-SIMIAN.md](NOTICE-SIMIAN.md)). Commercial use of
  them needs a written license from Rev. J. Money / JMSCNC.

Independent community project, not made or endorsed by RFOXiA. No warranty; flash at your own risk.
