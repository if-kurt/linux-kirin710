# SPDX-License-Identifier: GPL-2.0
#
# Kara Kutu: iTrustee TEE client port. Only files of the core cluster are
# listed; agent_rpmb, tui, tlogger, tee_rdr, tzdebug, dynamic_mem, cmdmonitor
# and the CFC generator are deliberately absent.

ccflags-y += -I$(src) -include $(src)/kk-tz-kopru.h

obj-$(CONFIG_KK_TZDRIVER) += kk-tzdriver.o
obj-$(CONFIG_KK_MODEM_M4) += kk-modem-m4.o

kk-tzdriver-y := tc_client_driver.o smc_smp.o gp_ops.o teek_client_api.o \
		agent.o tz_spi_notify.o mailbox_mempool.o mem.o \
		security_auth_enhance.o kk-securec.o kk-tz-baslat.o kk-tz-modem.o kk-tz-a30.o kk-tz-icc.o
