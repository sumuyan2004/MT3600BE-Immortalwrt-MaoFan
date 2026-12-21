# SPDX-License-Identifier: Apache-2.0

CFLAGS += -Wall -Wextra -Wno-unused-parameter -O2 -std=gnu11
LIBS := -lndpi -lnetfilter_queue -lnfnetlink -lmnl -luci -ljson-c -lm -lpthread

all: mtk-dpid

mtk-dpid: mtk_dpid.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS) $(LIBS)

clean:
	rm -f mtk-dpid
