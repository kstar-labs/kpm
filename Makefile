# kpm - package/workspace manager for the k* kernel libraries.
#
#   make            build build/kpm
#   make test       run the integration test suite
#   make install    install kpm to $(PREFIX)/bin and bash completion
#                   to $(PREFIX)/share/bash-completion/completions
#   make deb        build a shareable .deb under build/

CC      ?= cc
PREFIX  ?= /usr/local
BASH_COMPLETION_DIR ?= $(PREFIX)/share/bash-completion/completions
CFLAGS  ?= -O2 -g
CPPFLAGS += -Isrc
WARNFLAGS := -std=c11 -Wall -Wextra -Wpedantic -Werror
ALL_CFLAGS := $(CFLAGS) $(WARNFLAGS) -MMD -MP

BIN := build/kpm
KPM_VERSION := $(shell sed -n 's/^#define KPM_VERSION "\([^"]*\)"/\1/p' src/util.h)
DEB_ARCH ?= $(shell dpkg --print-architecture 2>/dev/null || uname -m | sed 's/x86_64/amd64/;s/aarch64/arm64/')
DEB_STAGE := build/deb/kpm
DEB_FILE := build/kpm_$(KPM_VERSION)_$(DEB_ARCH).deb
SRCS := \
	src/main.c \
	src/util.c \
	src/toml.c \
	src/sha256.c \
	src/model.c \
	src/host_contract.c \
	src/source.c \
	src/sync.c \
	src/commands.c \
	src/plan.c \
	src/project.c \
	src/registry.c \
	src/setup.c
OBJS := $(patsubst src/%.c,build/obj/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)

.PHONY: all test install clean deb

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

deb: $(BIN)
	rm -rf $(DEB_STAGE)
	install -Dm755 $(BIN) $(DEB_STAGE)/usr/bin/kpm
	install -Dm644 completion/kpm.bash \
		$(DEB_STAGE)/usr/share/bash-completion/completions/kpm
	@mkdir -p $(DEB_STAGE)/DEBIAN
	@{ \
		echo "Package: kpm"; \
		echo "Version: $(KPM_VERSION)"; \
		echo "Section: devel"; \
		echo "Priority: optional"; \
		echo "Architecture: $(DEB_ARCH)"; \
		echo "Maintainer: pengzechen <pengzechen@users.noreply.github.com>"; \
		echo "Homepage: https://github.com/kstar-labs/kpm"; \
		echo "Depends: libc6, git, curl, ca-certificates"; \
		echo "Recommends: qemu-system-x86, sudo"; \
		echo "Description: workspace and package manager for k* kernel libraries"; \
		echo " kpm manages package manifests, lockfiles, generation, incremental builds"; \
		echo " and QEMU run targets for the k* kernel library ecosystem."; \
	} > $(DEB_STAGE)/DEBIAN/control
	chmod 0644 $(DEB_STAGE)/DEBIAN/control
	dpkg-deb --root-owner-group --build $(DEB_STAGE) $(DEB_FILE)
	@echo "deb: $(DEB_FILE)"

clean:
	rm -rf build

-include $(DEPS)
