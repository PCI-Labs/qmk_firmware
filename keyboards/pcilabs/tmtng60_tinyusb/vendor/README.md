# Vendored firmware components

These are the sources and headers used by this target. The build uses the local copies and the source list in `sources.mk`.

- `qmk/` contains the keyboard runtime and descriptor definitions from the firmware fork at `4bbbaed63e30b095d6d230a4375e69d6d68d454e`. Its library sources were imported from the corresponding checkout, including the GD32 flash-geometry changes in ChibiOS. The QMK checkout pins ChibiOS at `be44b3305f9a9fe5f2f49a4e7b978db322dc463e`, LUFA at `549b97320d515bfca2f95c145a67bd13be968faa` and printf at `c2e3b4e10d281e7f0f694d3ecbd9f320977288cc`.
- `tinyusb/` contains the device sources and headers used here from [TinyUSB 0.21.0](https://github.com/hathach/tinyusb/releases/tag/0.21.0), commit `dae3f9a366bfcddbf9dcf1b48d7500286a849539`.

The source files retain their copyright and license notices. License texts are included alongside the imported components.
