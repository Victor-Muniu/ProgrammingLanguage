CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -g -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter
BUILD   := build
SRCS    := $(wildcard src/*.c)
OBJS    := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS)) $(BUILD)/runtime_src.o
KODIC   := $(BUILD)/kodic

.PHONY: all clean test paye demo

all: $(KODIC)

$(KODIC): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^
	@echo "built $@"

$(BUILD)/%.o: src/%.c src/*.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

# The runtime is embedded into the compiler so kodic is a single binary.
$(BUILD)/embed: tools/embed.c | $(BUILD)
	$(CC) -O2 -o $@ $<

$(BUILD)/runtime_src.c: runtime/kodi_rt.h $(BUILD)/embed
	$(BUILD)/embed kodi_runtime_src $< $@

$(BUILD)/runtime_src.o: $(BUILD)/runtime_src.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $@

# Compile the Kenyan PAYE program written in Kodi into a native binary.
paye: $(KODIC)
	$(KODIC) -v examples/kenya_paye.kodi -o $(BUILD)/kenya_paye

demo: paye
	$(BUILD)/kenya_paye

test: $(KODIC)
	./tests/run_tests.sh

clean:
	rm -rf $(BUILD)
