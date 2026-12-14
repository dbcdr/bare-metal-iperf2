CC      ?= cc
CSTD    := $(shell echo 'int main(void){return 0;}' | $(CC) -std=c23 -x c - -o /dev/null 2>/dev/null && echo c23 || echo c2x)
WARN    := -Wall -Wextra -Werror
CFLAGS  ?= -O2
override CFLAGS += -std=$(CSTD) $(WARN) -Iinclude
SAN     := -fsanitize=address,undefined -fno-omit-frame-pointer -g

SRCS    := $(wildcard src/*.c)
OBJS    := $(patsubst src/%.c,build/obj/%.o,$(SRCS))
TESTS   := $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))
TESTSUP := $(filter-out tests/test_%.c,$(wildcard tests/*.c))
# The same tests again, built with a compile-time RX buffer size.
TESTS_FIXED := $(patsubst build/tests/%,build/tests/rxbuf512/%,$(TESTS))

.PHONY: all test tap pcap template tidy clean

all: build/libbmiperf.a

build/obj/%.o: src/%.c $(wildcard src/*.h) include/bmiperf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/libbmiperf.a: $(OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

build/tests/%: tests/%.c $(SRCS) $(TESTSUP) $(wildcard src/*.h tests/*.h) include/bmiperf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SAN) -Isrc -Itests $< $(SRCS) $(TESTSUP) -lm -o $@

build/tests/rxbuf512/%: tests/%.c $(SRCS) $(TESTSUP) $(wildcard src/*.h tests/*.h) include/bmiperf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(SAN) -DBMI_RX_BUF_SIZE=512 -Isrc -Itests $< $(SRCS) $(TESTSUP) -lm -o $@

test: $(TESTS) $(TESTS_FIXED)
	@set -e; for t in $(TESTS); do ./$$t; done; \
	echo "-- with -DBMI_RX_BUF_SIZE=512"; for t in $(TESTS_FIXED); do ./$$t; done; echo "ALL TESTS PASSED"

tap: build/bmi-tap

build/bmi-tap: port/linux-tap/bmi_tap.c build/libbmiperf.a
	$(CC) $(CFLAGS) $< build/libbmiperf.a -o $@

pcap: build/bmi-pcap

build/bmi-pcap: port/pcap/bmi_pcap.c build/libbmiperf.a
	$(CC) $(CFLAGS) $< build/libbmiperf.a -o $@

template: port/template/port.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o build/port_template.o

TIDY    ?= clang-tidy
TIDYSRC := $(SRCS) port/linux-tap/bmi_tap.c port/pcap/bmi_pcap.c port/template/port.c $(wildcard tests/*.c)

tidy:
	$(TIDY) --quiet $(TIDYSRC) -- -std=c23 -Iinclude -Isrc -Itests

clean:
	rm -rf build
