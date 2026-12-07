/*
 * bluedroid build config for diting (BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR).
 * libbt-vendor downloads the QCA6490 firmware in USERIAL_OPEN (~3 s): give
 * the preload more than bluedroid's default 3 s.
 */
#ifndef _BDROID_BUILDCFG_H
#define _BDROID_BUILDCFG_H

#define PRELOAD_START_TIMEOUT_MS    8000
#define PRELOAD_MAX_RETRY_ATTEMPTS  0   /* a retry would reopen the UART mid-download */

#endif
