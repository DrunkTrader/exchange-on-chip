/*
 * Lets ESP-IDF start from an XMC XM25QH128A (RDID 20 70 18). Other chips keep
 * the stock behaviour. See D21 in docs/DECISIONS.md.
 */
#include <stdint.h>
#include "bootloader_flash_override.h"
#include "bootloader_flash_priv.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_rom_spiflash.h"

#define XM25QH128A_RDID 0x207018
#define SR1_PROTECT_BITS 0xBC /* SRP and BP3 to BP0. Bit 6 is not a protection bit. */

extern esp_err_t __real_bootloader_flash_xmc_startup(void);
extern esp_err_t bootloader_flash_unlock_default(void);

esp_err_t IRAM_ATTR __wrap_bootloader_flash_xmc_startup(void)
{
    if (g_rom_flashchip.device_id == XM25QH128A_RDID) {
        return ESP_OK;
    }
    return __real_bootloader_flash_xmc_startup();
}

/*
 * The stock version reads 35h as status register 2. This chip answers 3Fh, so
 * the stock version would write the status register on every boot. Write only
 * when SR1 really has protection bits set.
 */
esp_err_t IRAM_ATTR bootloader_flash_unlock(void)
{
    if (g_rom_flashchip.device_id != XM25QH128A_RDID) {
        return bootloader_flash_unlock_default();
    }
    esp_rom_spiflash_wait_idle(&g_rom_flashchip);
    const uint32_t sr1 = bootloader_execute_flash_command(CMD_RDSR, 0, 0, 8);
    if (sr1 & SR1_PROTECT_BITS) {
        bootloader_execute_flash_command(CMD_WREN, 0, 0, 0);
        bootloader_execute_flash_command(CMD_WRSR, sr1 & ~SR1_PROTECT_BITS, 8, 0);
        esp_rom_spiflash_wait_idle(&g_rom_flashchip);
        bootloader_execute_flash_command(CMD_WRDI, 0, 0, 0);
    }
    return ESP_OK;
}
