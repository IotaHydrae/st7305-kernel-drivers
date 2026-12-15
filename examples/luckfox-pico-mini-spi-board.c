// SPDX-License-Identifier: GPL-2.0+
/* Built-in board registration example for a Pico Mini with a YDP290H001-V3. */
#include <linux/errno.h>
#include <linux/gpio/machine.h>
#include <linux/init.h>
#include <linux/spi/spi.h>

/* The lookup must stay available when the panel driver is rebound. */
static struct gpiod_lookup_table pico_mini_panel_gpios = {
	.dev_id = "spi0.0",
	.table = {
		GPIO_LOOKUP("gpio1", 19, "reset", GPIO_ACTIVE_HIGH), /* PC3 */
		GPIO_LOOKUP("gpio1", 20, "dc", GPIO_ACTIVE_HIGH),    /* PC4 */
		{ },
	},
};

static const struct spi_board_info pico_mini_panel __initconst = {
	.modalias = "ydp290h001-v3",
	.max_speed_hz = 10000000,
	.bus_num = 0,
	.chip_select = 0,
	.mode = SPI_MODE_0,
};

static int __init pico_mini_panel_init(void)
{
	int ret;

	if (!IS_ENABLED(CONFIG_SPI) || !IS_ENABLED(CONFIG_GPIOLIB))
		return -ENODEV;

	/* Register the wiring first: SPI registration can trigger probe. */
	gpiod_add_lookup_table(&pico_mini_panel_gpios);
	ret = spi_register_board_info(&pico_mini_panel, 1);
	if (ret)
		gpiod_remove_lookup_table(&pico_mini_panel_gpios);

	return ret;
}
arch_initcall(pico_mini_panel_init);
