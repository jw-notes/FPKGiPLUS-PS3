#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
# This file is part of FPKGi+. Additional terms under GPLv3 section 7
# and third-party notices: see the NOTICE file.

# Builds the PS3 package in the ps3dev build image (nightly-2026-07-26,
# PPU GCC 7.2.0):
#   tools/build-ps3.sh            -> dist/ps3/UP0001-FPKP30000_00-FPKGIPLUSPS30000.pkg
#   tools/build-ps3.sh clean
# PS3_IMAGE overrides the image name; JOBS the parallel compiles (default 4:
# -j8 has made Docker Desktop's VM drop the container, "unexpected EOF").
set -euo pipefail
cd "$(dirname "$0")/.."
IMAGE="${PS3_IMAGE:-jellyfin-ps3-build:2026-07-26}"
TARGET="${1:-pkg}"
JOBS="${JOBS:-4}"
# Git Bash on Windows would rewrite the /build path; MSYS_NO_PATHCONV stops it.
MSYS_NO_PATHCONV=1 docker run --rm --mount "type=bind,source=$(pwd -W 2>/dev/null || pwd),target=/build" \
  -w /build "$IMAGE" make -f Makefile.ps3 -j"$JOBS" "$TARGET"
