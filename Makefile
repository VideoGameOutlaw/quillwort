CC ?= cc
BUILD ?= build
CFLAGS ?= -O2 -g
QW_CFLAGS = -std=gnu11 -Wall -Wextra -ffp-contract=off -Isrc $(CFLAGS)
SRCS = $(wildcard src/*.c)
OBJS = $(SRCS:src/%.c=$(BUILD)/%.o) $(BUILD)/embedded.o
LIBS = $(wildcard lib/*.scm)
LIBOBJS = $(filter-out $(BUILD)/main.o,$(OBJS))

all: $(BUILD)/quillwort

$(BUILD)/quillwort: $(BUILD)/main.o $(BUILD)/libquillwort.a
	$(CC) $(CFLAGS) -o $@ $^ -lm $(LDFLAGS)

$(BUILD)/libquillwort.a: $(LIBOBJS)
	rm -f $@
	ar rcs $@ $^

$(BUILD)/%.o: src/%.c $(wildcard src/*.h) | $(BUILD)
	$(CC) $(QW_CFLAGS) -c -o $@ $<

$(BUILD)/embed: tools/embed.c | $(BUILD)
	$(CC) -O1 -o $@ $<

$(BUILD)/embedded.c: $(BUILD)/embed $(LIBS)
	$(BUILD)/embed $@ $(LIBS)

$(BUILD)/embedded.o: $(BUILD)/embedded.c src/embedded.h
	$(CC) $(QW_CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $@

test: $(BUILD)/quillwort
	python3 tests/run.py --qw $(BUILD)/quillwort

bench: $(BUILD)/quillwort
	python3 tests/bench.py --qw $(BUILD)/quillwort

clean:
	rm -rf $(BUILD)

.PHONY: all test bench clean
