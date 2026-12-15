# Register a panel by SPI ID on Luckfox Pico Mini

[luckfox-pico-mini-spi-board.c](luckfox-pico-mini-spi-board.c) is an alternative
to the panel's Device Tree node, not a replacement for the board's DT. It
registers a YDP290H001-V3 on SPI0/CS0 and supplies its GPIOs by consumer name.

1. In the board DT, keep SPI0 enabled and its SPI pins muxed. Disable or remove
   any enabled CS0 child (`st7305@0`, `spidev@0`, or `fbtft@0`). Ensure PC3 and
   PC4 are available for GPIO use and not claimed by another peripheral.
2. Copy the example into a board-specific directory in the Luckfox kernel
   tree and add `obj-y += luckfox-pico-mini-spi-board.o` to that directory's
   Kbuild Makefile. Enable it only for the board image with this wiring.
   The example requires SPI and GPIOLIB and is not a loadable module:
   `spi_register_board_info()` is not exported to modules in Luckfox 5.10.
3. Rebuild and boot the board kernel and load the ST7305 driver. Check that
   `/sys/bus/spi/devices/spi0.0/modalias` reports `spi:ydp290h001-v3`, that
   the device's `driver` link points to `st7305`, and that it can display a
   known image through DRM or fbdev.

`spi0.0` is the device name (bus 0, CS0), not the modalias. `gpio1` is the
GPIO chip label; 19 and 20 are offsets within that chip. Verify both names
on the target if adapting the example. The example uses SPI mode 0 and an
example clock limit of 10 MHz. It omits TE; if wired as in the Pico Mini DTS,
add `GPIO_LOOKUP("gpio1", 21, "te", GPIO_ACTIVE_HIGH)` to the table.
