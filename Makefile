# Micro-RTOS Makefile
CC      ?= cc
CFLAGS  ?= -O2 -g
WARN     = -Wall -Wextra -std=c11
INC      = -Iinclude -Isrc/port
KERNEL_SRC = src/kernel.c src/sync.c src/queue.c src/timer.c src/fault.c src/memtrack.c src/service.c src/netbus.c src/pool.c src/log.c src/trace.c src/shell.c
PORT_SRC   = src/port/port_posix.c
BUILD = build

.PHONY: all test demo tiny clean speed size net full shell trace

# Optimization: default speed (-O2); `make OPT=size` builds for footprint.
ifeq ($(OPT),size)
OPTFLAGS = -Os -ffunction-sections -fdata-sections -DMRTOS_OPT_LEVEL=1
LDFLAGS += -Wl,--gc-sections
else
OPTFLAGS = -O2 -DMRTOS_OPT_LEVEL=2
endif

# Inter-device communication bus (opt-in, off by default): add the flag
# to any target, e.g. `make net` or `make test NETBUS=1`.
ifdef NETBUS
OPTFLAGS += -DMRTOS_ENABLE_NETBUS=1
endif

# Scheduler trace (opt-in, off by default): `make trace` or `make test TRACE=1`.
ifdef TRACE
OPTFLAGS += -DMRTOS_ENABLE_TRACE=1
endif

# Diagnostics shell (opt-in, off by default): `make shell` or
# `make test SHELLMOD=1` (named SHELLMOD because make already defines
# the SHELL variable itself).
ifdef SHELLMOD
OPTFLAGS += -DMRTOS_ENABLE_SHELL=1
endif

all: test demo

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/libmrtos.a: $(KERNEL_SRC) $(PORT_SRC) | $(BUILD)
	$(CC) $(WARN) $(CFLAGS) $(OPTFLAGS) $(INC) -pthread -c $(KERNEL_SRC) $(PORT_SRC)
	mv -f *.o $(BUILD)/
	ar rcs $@ $(BUILD)/*.o

$(BUILD)/test: tests/test_micro_rtos.c $(BUILD)/libmrtos.a
	$(CC) $(WARN) $(CFLAGS) $(OPTFLAGS) $(INC) -pthread $< $(BUILD)/libmrtos.a $(LDFLAGS) -o $@

$(BUILD)/demo: examples/demo.c $(BUILD)/libmrtos.a
	$(CC) $(WARN) $(CFLAGS) $(OPTFLAGS) $(INC) -pthread $< $(BUILD)/libmrtos.a $(LDFLAGS) -o $@

test: $(BUILD)/test
	./$(BUILD)/test

demo: $(BUILD)/demo
	./$(BUILD)/demo

tiny:
	$(MAKE) clean
	$(MAKE) test CFLAGS="$(CFLAGS) -DMRTOS_PROFILE_TINY"

speed:
	$(MAKE) clean
	$(MAKE) test OPT=speed

size:
	$(MAKE) clean
	$(MAKE) test OPT=size

net:
	$(MAKE) clean
	$(MAKE) test NETBUS=1

# Everything switched on: bus + trace + shell (CI runs this matrix).
full:
	$(MAKE) clean
	$(MAKE) test NETBUS=1 TRACE=1 SHELLMOD=1

# Diagnostics shell build.
shell:
	$(MAKE) clean
	$(MAKE) test SHELLMOD=1

# Scheduler-trace build.
trace:
	$(MAKE) clean
	$(MAKE) test TRACE=1

clean:
	rm -rf $(BUILD) *.o src/port/*.o
