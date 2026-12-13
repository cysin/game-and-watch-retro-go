CC ?= gcc
CFLAGS = -O2 -Wall -Wextra -I../../mvs_core
LDFLAGS = -lz

all: mvs_pack test_mvs_packer

mvs_pack: mvs_pack.c ../../mvs_core/mvs_xip_format.h
	$(CC) $(CFLAGS) mvs_pack.c -o mvs_pack $(LDFLAGS)

test_mvs_packer: test_mvs_packer.c ../../mvs_core/mvs_xip_format.h
	$(CC) $(CFLAGS) test_mvs_packer.c -o test_mvs_packer

test: all
	./test_mvs_packer

clean:
	rm -f mvs_pack test_mvs_packer

.PHONY: all test clean
