#ifndef RESET_H
#define RESET_H

/**
 * @brief Full SoC reset via the PM watchdog; reloads the bootloader from eMMC. Never returns.
 * @note See docs.md for why this exists alongside enter_bootloader().
 */
void system_hard_reset(void);

/**
 * @brief Restart into the bootloader's DFU mode. Never returns.
 * @note 32-bit jumps to the bootloader in RAM, 64-bit resets the chip; see docs.md.
 */
void enter_bootloader(void);

#endif
