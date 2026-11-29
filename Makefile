# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
# This file is part of FPKGi+. Additional terms under GPLv3 section 7
# and third-party notices: see the NOTICE file.

# FPKGi+ for PS3: the host (Linux / WSL) build, for development, tests and
# the package artwork. The console build is Makefile.ps3 (tools/build-ps3.sh).
#
#   make host          the Linux build used for development
#   make tests         unit tests (host)
#   make art           assets/ps3/ICON0.PNG and PIC1.PNG

HOST_CXX    ?= g++
HOST_CC     ?= gcc
HOST_CRYPTO_LIBS ?= -lmbedcrypto

# core/usb_ftp_none.cpp stands in for usb_ftp.cpp on the PS3 only.
APP_SOURCES := $(filter-out source/core/usb_ftp_none.cpp,$(wildcard source/core/*.cpp source/gfx/*.cpp source/ui/*.cpp)) \
               source/store/catalog.cpp source/store/covers.cpp source/store/downloads.cpp \
               source/store/installer.cpp source/store/metadata.cpp source/store/open_media.cpp source/store/prefetch.cpp source/store/homebrew_updates.cpp \
               source/store/updater.cpp source/store/ps3_install_task.cpp source/store/ps3_pkg.cpp source/store/ps3_edat.cpp source/store/ps3_psn_art.cpp \
               source/store/ps3_license.cpp source/store/ps3_license_signer.cpp \
               source/net/http.cpp source/net/url.cpp source/net/archive.cpp source/net/certificates.cpp
WEBP_SOURCES := $(wildcard third_party/libwebp/src/dec/*.c third_party/libwebp/src/dsp/*.c \
                  third_party/libwebp/src/utils/*.c)
MINIZ_SOURCES := third_party/miniz/miniz.c

INCLUDES := -I. -Isource -Ithird_party -Ithird_party/libwebp -Ithird_party/libwebp/src -Ithird_party/miniz

HOST_OBJ := build/host/obj
HOST_FLAGS := -DLIB_HOST -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers $(INCLUDES)
HOST_APP_OBJS := $(patsubst %.cpp,$(HOST_OBJ)/%.o,$(APP_SOURCES) source/net/http_host.cpp \
                   source/platform/platform_host.cpp source/store/installer_host.cpp)
HOST_LIB_OBJS := $(patsubst %.c,$(HOST_OBJ)/%.o,$(WEBP_SOURCES) $(MINIZ_SOURCES))

$(HOST_OBJ)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(HOST_CXX) -std=c++17 $(HOST_FLAGS) -MMD -c $< -o $@

$(HOST_OBJ)/third_party/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -O2 -w $(INCLUDES) -c $< -o $@

build/host/fpkgi-plus: $(HOST_APP_OBJS) $(HOST_LIB_OBJS) $(HOST_OBJ)/source/main.o
	$(HOST_CXX) $^ $(HOST_CRYPTO_LIBS) -lpthread -lm -o $@

host: build/host/fpkgi-plus

TEST_SOURCES := $(wildcard tests/*.cpp)
build/host/tests: $(HOST_APP_OBJS) $(HOST_LIB_OBJS) $(patsubst %.cpp,$(HOST_OBJ)/%.o,$(TEST_SOURCES))
	$(HOST_CXX) $^ $(HOST_CRYPTO_LIBS) -lpthread -lm -o $@

tests: build/host/tests
	./build/host/tests
	python3 tools/check_ps3_licenses.py
	python3 tools/check_tls_assets.py

# The package's artwork, drawn by the app's own renderer.
build/host/make_art: $(HOST_APP_OBJS) $(HOST_LIB_OBJS) $(HOST_OBJ)/tools/make_art.o
	$(HOST_CXX) $^ $(HOST_CRYPTO_LIBS) -lpthread -lm -o $@

art: build/host/make_art
	./build/host/make_art

build/host/preserve_theme: $(HOST_APP_OBJS) $(HOST_LIB_OBJS) $(HOST_OBJ)/tools/preserve_theme.o
	$(HOST_CXX) $^ $(HOST_CRYPTO_LIBS) -lpthread -lm -o $@

clean:
	rm -rf build/host

.PHONY: host tests art clean
-include $(shell find build/host -name '*.d' 2>/dev/null)
