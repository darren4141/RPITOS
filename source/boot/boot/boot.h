#ifndef BOOT_H
#define BOOT_H

#include <stdbool.h>
#include <stdint.h>

#include "status.h"

/**
 * @brief Initialize the boot component's internal sector counters.
 */
StatusCode boot_init();

/**
 * @brief Validate the app image in the given slot by recomputing the CRC over its firmware read back from eMMC.
 */
StatusCode boot_validate_app(uint32_t app_sector);

/**
 * @brief Check a slot's header, CRC and marker, and print the result on one line.
 * @return E_OK, or E_EMPTY, E_CRC, E_NOTSUPP (wrong marker) or E_DATA (read failed).
 */
StatusCode boot_check_slot(uint32_t slot, bool is_active);

/**
 * @brief Describe a boot_check_slot() result in words.
 */
const char *boot_check_text(StatusCode status);

/**
 * @brief Return true if the slot's image carries this architecture's app marker (DFU_APP_MAGIC); prints both values if not.
 */
bool boot_app_has_marker(uint32_t app_sector);

/**
 * @brief Load the app image from the given slot into RAM at APP_START_ADDR.
 */
StatusCode boot_load_app(uint32_t app_sector);

/**
 * @brief Drain the UART, disable interrupts, and jump to the loaded app. Never returns.
 */
void boot_jump_to_app();

#endif
