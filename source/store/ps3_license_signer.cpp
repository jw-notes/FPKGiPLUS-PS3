// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
//
// RIF signing through mbedTLS (Apache-2.0). The PS3's fixed curve parameters
// and public NPDRM signing key are format constants, not an ECDSA implementation.
// No code from PKGi's GPLv2-only ecdsa.c is used here.
#include "store/ps3_license_signer.h"

#include <cstring>
#include <mbedtls/ecdsa.h>
#include <mbedtls/hmac_drbg.h>

// Point coordinates became private-named fields in mbedTLS 3.x.
#ifndef MBEDTLS_PRIVATE
#define MBEDTLS_PRIVATE(field) field
#endif

namespace store::license {
namespace {
struct Signer {
    mbedtls_ecp_group group;
    mbedtls_ecp_point public_key;
    mbedtls_mpi private_key, r, s;
    mbedtls_hmac_drbg_context blinding;

    Signer() {
        mbedtls_ecp_group_init(&group);
        mbedtls_ecp_point_init(&public_key);
        mbedtls_mpi_init(&private_key);
        mbedtls_mpi_init(&r);
        mbedtls_mpi_init(&s);
        mbedtls_hmac_drbg_init(&blinding);
    }
    ~Signer() {
        mbedtls_hmac_drbg_free(&blinding);
        mbedtls_mpi_free(&s);
        mbedtls_mpi_free(&r);
        mbedtls_mpi_free(&private_key);
        mbedtls_ecp_point_free(&public_key);
        mbedtls_ecp_group_free(&group);
    }
    Signer(const Signer&) = delete;
    Signer& operator=(const Signer&) = delete;
};
}

bool sign_rif_digest(const uint8_t digest[20], uint8_t signature[40]) {
    std::memset(signature, 0, 40);
    Signer ctx;
    auto hex = [](mbedtls_mpi& out, const char* value) {
        return mbedtls_mpi_read_string(&out, 16, value) == 0;
    };
    auto& g = ctx.group;
    // A custom short Weierstrass group; leave the initialized group ID and
    // reduction callbacks alone so mbedTLS uses its generic arithmetic.
    if (!hex(g.P, "FFFFFFFFFFFFFFFF00000001FFFFFFFFFFFFFFFF") ||
        !hex(g.A, "FFFFFFFFFFFFFFFF00000001FFFFFFFFFFFFFFFC") ||
        !hex(g.B, "A68BEDC33418029C1D3CE33B9A321FCCBB9E0F0B") ||
        !hex(g.N, "FFFFFFFFFFFFFFFEFFFFB5AE3C523E63944F2127") ||
        !hex(g.G.MBEDTLS_PRIVATE(X), "128EC4256487FD8FDF64E2437BC0A1F6D5AFDE2C") ||
        !hex(g.G.MBEDTLS_PRIVATE(Y), "5958557EB1DB001260425524DBC379D5AC5F4ADF") ||
        mbedtls_mpi_lset(&g.G.MBEDTLS_PRIVATE(Z), 1) != 0 ||
        !hex(ctx.private_key, "BF21224B041F29549DB25E9AADE19E720A1FE0F1") ||
        !hex(ctx.public_key.MBEDTLS_PRIVATE(X), "948DA13E8CAFD5BA0E90CE434461BB327FE7E080") ||
        !hex(ctx.public_key.MBEDTLS_PRIVATE(Y), "475EAA0AD3AD4F5B6247A7FDA86DF69790196773") ||
        mbedtls_mpi_lset(&ctx.public_key.MBEDTLS_PRIVATE(Z), 1) != 0) return false;
    g.pbits = mbedtls_mpi_bitlen(&g.P);
    g.nbits = mbedtls_mpi_bitlen(&g.N);
    if (mbedtls_ecp_check_pubkey(&g, &g.G) != 0 ||
        mbedtls_ecp_check_pubkey(&g, &ctx.public_key) != 0 ||
        mbedtls_ecp_check_privkey(&g, &ctx.private_key) != 0) return false;

    // RFC 6979 nonce generation belongs entirely to mbedTLS. Its separate
    // blinding stream is deterministic too: this format uses an already
    // public signing key, so there is no secret key to protect from side
    // channels and no dependency on a console entropy device.
    uint8_t seed[52] = {};
    std::memcpy(seed, "RIF blinding", 12);
    std::memcpy(seed + 12, digest, 20);
    if (mbedtls_mpi_write_binary(&ctx.private_key, seed + 32, 20) != 0) return false;
    const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md || mbedtls_hmac_drbg_seed_buf(&ctx.blinding, md, seed, sizeof(seed)) != 0 ||
        mbedtls_ecdsa_sign_det_ext(&g, &ctx.r, &ctx.s, &ctx.private_key,
                                   digest, 20, MBEDTLS_MD_SHA256,
                                   mbedtls_hmac_drbg_random, &ctx.blinding) != 0 ||
        mbedtls_ecdsa_verify(&g, digest, 20, &ctx.public_key, &ctx.r, &ctx.s) != 0) return false;

    uint8_t encoded[40];
    if (mbedtls_mpi_write_binary(&ctx.r, encoded, 20) != 0 ||
        mbedtls_mpi_write_binary(&ctx.s, encoded + 20, 20) != 0) return false;
    std::memcpy(signature, encoded, sizeof(encoded));
    return true;
}
}
