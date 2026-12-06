CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c11 -I../../cps1_core
LDFLAGS ?= -lz

.PHONY: all test clean

all: cps1_pack

cps1_pack: cps1_pack.c ../../cps1_core/cps1_xip_format.h
	$(CC) $(CFLAGS) -o $@ cps1_pack.c $(LDFLAGS)

test_packer: test_packer.c ../../cps1_core/cps1_xip_format.h
	$(CC) $(CFLAGS) $(SANITIZE) -o $@ test_packer.c $(LDFLAGS)

test: cps1_pack test_packer
	./test_packer

clean:
	rm -f cps1_pack test_packer /tmp/test_synth*.cps1x
