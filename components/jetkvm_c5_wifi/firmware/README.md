# ESP32-C5 ESP-Hosted-MCU firmware

These are zlib-compressed flash images of the [ESP-Hosted-MCU](https://github.com/espressif/esp-hosted-mcu) 2.12.3 slave firmware for the Wi-Fi board's ESP32-C5 coprocessor, built with ESP-IDF 5.5.4. The network adapter image has `esp-hosted-mcu-2.12.3-sta-tx-wait.patch` applied, which makes a station frame wait up to about 100 ms for a Wi-Fi transmit buffer; the unmodified firmware drops it after 2 ms. The version must match the P4 host component `espressif/esp_hosted` 2.12.3, and the 4-bit SDIO settings in `sdkconfig.wifi.defaults` must match the build.

At boot, `jetkvm_c5_wifi.c` connects to the C5 ROM's SDIO download mode and rewrites any image whose MD5 differs. It leaves the OTA data image alone unless another image changed, because the C5 bootloader updates it.

To build the network adapter image, copy `slave/` and `common/` from the `espressif/esp_hosted` 2.12.3 component next to each other. Then run these commands in the `espressif/idf:v5.5.4` container:

```sh
patch -p1 < esp-hosted-mcu-2.12.3-sta-tx-wait.patch
echo CONFIG_ESP_SDIO_STREAMING_MODE=n > jetkvm.defaults
cd slave
export SDKCONFIG_DEFAULTS="sdkconfig.defaults;../jetkvm.defaults"
idf.py set-target esp32c5
idf.py build
```

Two builds differ only in the build time and the hashes that cover it.

To regenerate the files, install `zopfli` with `python3 -m pip install zopfli==0.2.3.post1` and run `tools/package_c5_hosted_firmware.sh /path/to/esp-hosted-mcu-build`. Set the size and MD5 that the script prints in `c5_release_segments` (`jetkvm_c5_wifi.c`). The P4 build uses the checked-in files and needs neither Zopfli nor the C5 toolchain.
