# i.MX93 Linux Device Drivers

A collection of Linux kernel device drivers developed and tested as part of embedded Linux development on the NXP i.MX93-FRDM platform.

## Drivers

### 1. Nunchuk I2C Driver

A Linux I2C driver for the Nintendo Wii Nunchuk controller.

Features:
- I2C communication with the Nunchuk (address `0x52`).
- Linux input subsystem integration.
- Button and joystick support.

Source: [`nunchuk/`](nunchuk/)

### 2. UART Serial Driver

A Linux platform driver for the i.MX93 LPUART peripherals.

Features:
- Device Tree-based device discovery.
- Memory-mapped UART register access.
- Interrupt-driven reception.
- Character transmission and reception through a misc device.
- DMA-based transmission (work in progress, if applicable).

Source: [`serial/`](serial/)

## Hardware

- NXP i.MX93-FRDM development board
- Linux kernel
- External USB-to-UART adapter for serial testing
- Nintendo Wii Nunchuk controller

## Building

These drivers are designed to be built as external Linux kernel modules.

Example:

```bash
make -C /path/to/linux/kernel M=$PWD
```

Use the kernel source and configuration corresponding to your target board.

## Project Status

This repository contains educational and experimental Linux kernel drivers. Some features may still be under development.

## License

See the individual source files and applicable licensing terms.
