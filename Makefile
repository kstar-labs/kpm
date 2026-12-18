# kpm - package/workspace manager for the k* kernel libraries.
#
#   make            build build/kpm
#   make test       run the integration test suite
#   make install    install kpm to $(PREFIX)/bin and bash completion
#                   to $(PREFIX)/share/bash-completion/completions

CC      ?= cc
PREFIX  ?= /usr/local
BASH_COMPLETION_DIR ?= $(PREFIX)/share/bash-completion/completions
CFLAGS  ?= -O2 -g
CPPFLAGS += -Isrc
WARNFLAGS := -std=c11 -Wall -Wextra -Wpedantic -Werror
ALL_CFLAGS := $(CFLAGS) $(WARNFLAGS) -MMD -MP

BIN := build/kpm
SRCS := \
	src/main.c \
	src/util.c \
	src/toml.c \
	src/sha256.c \
	src/model.c \
	src/source.c \
	src/sync.c \
	src/commands.c \
	src/plan.c \
	src/project.c \
	src/registry.c \
	src/setup.c
OBJS := $(patsubst src/%.c,build/obj/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)

.PHONY: all test install clean

all: $(BIN)

$(BIN): $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -o $@ $(OBJS)

build/obj/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -c $< -o $@

test: $(BIN)
	sh tests/test_kpm.sh build/kpm

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/kpm
	install -Dm644 completion/kpm.bash $(DESTDIR)$(BASH_COMPLETION_DIR)/kpm

clean:
	rm -rf build

-include $(DEPS)
