# SPDX-License-Identifier: GPL-2.0-only

mtk_ccci-y := mtk_ccci_main.o mtk_ccci_power.o mtk_ccci_ccif.o \
	      mtk_ccci_shm.o mtk_ccci_layout.o mtk_ccci_ring.o \
	      mtk_ccci_tags.o mtk_ccci_hs.o mtk_ccci_rpc.o \
	      mtk_ccci_files.o mtk_ccci_at.o mtk_ccci_dma.o \
	      mtk_ccci_net.o
obj-$(CONFIG_MTK_CCCI) += mtk_ccci.o

obj-$(CONFIG_MTK_CCCI_KUNIT_TEST) += mtk_ccci_test.o mtk_ccci_tags.o \
				    mtk_ccci_layout.o mtk_ccci_ring.o mtk_ccci_hs.o \
				    mtk_ccci_rpc.o mtk_ccci_dma.o
