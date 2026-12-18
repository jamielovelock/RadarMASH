// RadarMASH - open firmware for the GeekMagic Radar 360.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Four-wire flash reads at run time (see flash_mode.h).
#include "flash_mode.h"

#include <esp_attr.h>
#include <esp_flash.h>
#include <esp_private/cache_utils.h>
#include <esp_rom_spiflash.h>
#include <soc/soc.h>
#include <soc/spi_mem_reg.h>

extern "C" esp_err_t esp_flash_get_io_mode(esp_flash_t* chip, bool* qe);

namespace flash_mode {
namespace {
// The same ROM call the IDF bootloader makes for QIO; it does not touch the status register. Caches off, other core held.
IRAM_ATTR __attribute__((noinline)) void apply(bool quad) {   // noinline: inlined, it ran from flash
  spi_flash_disable_interrupts_caches_and_other_cpu();
  esp_rom_spiflash_config_readmode(quad ? ESP_ROM_SPIFLASH_QIO_MODE : ESP_ROM_SPIFLASH_DIO_MODE);
  spi_flash_enable_interrupts_caches_and_other_cpu();
}
}  // namespace

bool set(bool quad) {
  bool qe = false;
  if (quad && (esp_flash_get_io_mode(nullptr, &qe) != ESP_OK || !qe)) return false;
  apply(quad);
  return true;
}
bool fourWire() { return REG_READ(SPI_MEM_CTRL_REG(0)) & SPI_MEM_FREAD_QIO; }
}  // namespace flash_mode
