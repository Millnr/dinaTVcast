orlp/ed25519 (https://github.com/orlp/ed25519), zlib licence (see LICENSE).

Altered for FireMirror Personal: `ed25519_sign`/`ed25519_verify` renamed to
`ed25519_sign_orlp`/`ed25519_verify_orlp` to avoid clashing with the RPiPlay
crypto API; seed.c, key_exchange.c and add_scalar.c removed (unused).
