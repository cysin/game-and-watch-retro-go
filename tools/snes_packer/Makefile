CC ?= gcc
CFLAGS = -O2 -Wall -Wextra -I../../snes_core

all: snes_pack

snes_pack: snes_pack.c ../../snes_core/snes_xip_format.h
	$(CC) $(CFLAGS) snes_pack.c -o snes_pack

clean:
	rm -f snes_pack

.PHONY: all clean
