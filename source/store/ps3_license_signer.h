// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
#pragma once
#include <stdint.h>

namespace store::license {
// SHA-1 digest in, fixed-width big-endian R || S out. False on any crypto error.
bool sign_rif_digest(const uint8_t digest[20], uint8_t signature[40]);
}
