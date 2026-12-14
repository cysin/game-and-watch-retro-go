CC ?= gcc
CFLAGS = -O2 -Wall -Wextra -Werror -I../../gen_core

all: gen_pack

gen_pack: gen_pack.c ../../gen_core/gen_xip_format.h
	$(CC) $(CFLAGS) gen_pack.c -o gen_pack

clean:
	rm -f gen_pack

.PHONY: all clean
