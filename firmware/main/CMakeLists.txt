idf_component_register(
    SRCS "main.c" "fpga_bridge.c" "sump.c" "mcu_tools.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_uart esp_driver_usb_serial_jtag esp_driver_i2c esp_adc esp_timer
    EMBED_FILES "../../fpga/build/bitstream_spi.bin"
)
