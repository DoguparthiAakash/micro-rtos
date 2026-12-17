# Micro-RTOS Makefile
CC      ?= cc
CFLAGS  ?= -O2 -g
WARN     = -Wall -Wextra -std=c11
INC      = -Iinclude -Isrc/port
KERNEL_SRC = src/kernel.c src/sync.c src/queue.c src/timer.c
PORT_SRC   = src/port/port_posix.c
BUILD = build

.PHONY: all test demo tiny clean

all: test demo

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/libmrtos.a: $(KERNEL_SRC) $(PORT_SRC) | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(INC) -pthread -c $(KERNEL_SRC) $(PORT_SRC)
	mv -f *.o $(BUILD)/
	ar rcs $@ $(BUILD)/*.o

$(BUILD)/test: tests/test_micro_rtos.c $(BUILD)/libmrtos.a
	$(CC) $(WARN) $(CFLAGS) $(INC) -pthread $< $(BUILD)/libmrtos.a -o $@

$(BUILD)/demo: examples/demo.c $(BUILD)/libmrtos.a
	$(CC) $(WARN) $(CFLAGS) $(INC) -pthread $< $(BUILD)/libmrtos.a -o $@

test: $(BUILD)/test
	./$(BUILD)/test

demo: $(BUILD)/demo
	./$(BUILD)/demo

tiny:
	$(MAKE) clean
	$(MAKE) test CFLAGS="$(CFLAGS) -DMRTOS_PROFILE_TINY"

clean:
	rm -rf $(BUILD) *.o src/port/*.o
