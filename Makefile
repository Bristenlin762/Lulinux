CC ?= cc
CFLAGS ?= -std=gnu11 -O2 -g -Wall -Wextra -Werror
SRC = src/fs.c src/kernel.c src/shell.c
lulinux: $(SRC) src/kernel.h src/fs.h
	$(CC) $(CFLAGS) $(SRC) -o $@
fs-test: tests/fs.c src/fs.c src/fs.h
	$(CC) $(CFLAGS) -Isrc tests/fs.c src/fs.c -o $@
test: lulinux fs-test
	./fs-test
	python3 tests/test.py
bench: lulinux
	python3 tests/bench.py
clean:
	rm -f lulinux fs-test
.PHONY: test bench clean
