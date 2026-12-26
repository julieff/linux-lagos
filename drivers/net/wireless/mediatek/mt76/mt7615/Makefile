# SPDX-License-Identifier: BSD-3-Clause-Clear

obj-$(CONFIG_MT7615_COMMON) += mt7615-common.o
obj-$(CONFIG_MT7615_MMIO_COMMON) += mt7615-mmio-common.o
obj-$(CONFIG_MT7615E) += mt7615e.o
obj-$(CONFIG_MT6768_WMAC) += mt6768-wmac.o
obj-$(CONFIG_MT6768_WMAC_KUNIT_TEST) += mt6768_fw_test.o mt6768_power_test.o mt6768_sta_test.o mt6768_scan_test.o
obj-$(CONFIG_MT7663_USB_SDIO_COMMON) += mt7663-usb-sdio-common.o
obj-$(CONFIG_MT7663U) += mt7663u.o
obj-$(CONFIG_MT7663S) += mt7663s.o

CFLAGS_trace.o := -I$(src)

mt7615-common-y := main.o init.o mcu.o eeprom.o mac.o \
		   debugfs.o trace.o
mt7615-common-$(CONFIG_NL80211_TESTMODE) += testmode.o

mt7615-mmio-common-y := pci_init.o dma.o pci_mac.o mmio.o

mt7615e-y := pci.o
mt7615e-$(CONFIG_MT7622_WMAC) += soc.o

mt6768-wmac-y := mt6768.o

mt7663-usb-sdio-common-y := usb_sdio.o
mt7663u-y := usb.o usb_mcu.o
mt7663s-y := sdio.o sdio_mcu.o
