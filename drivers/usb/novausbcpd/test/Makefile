# novausbcpd host tests: make run
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -g -Wall -Wextra -Werror -Wno-unused-function
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all
FWINC ?= ../../../../../edk2-rk3588/edk2-rockchip/Platform/Ameridroid/IndiedroidNova
SRC = test.c ../fusb302.c ../udphy.c

run: $(SRC) ../fusb302.h ../udphy.h ../usbpd_dp.h ../typec_map.h
	$(CC) $(CFLAGS) $(SAN) -o test $(SRC)
	./test
	# the core as the kernel build sees it: no C library
	$(CC) -std=c99 -ffreestanding -nostdinc -fno-builtin -Wall -Wextra -Werror -c ../fusb302.c -o /dev/null
	$(CC) -std=c99 -ffreestanding -nostdinc -fno-builtin -Wall -Wextra -Werror -c ../udphy.c -o /dev/null

clean:
	rm -f test

.PHONY: run clean
