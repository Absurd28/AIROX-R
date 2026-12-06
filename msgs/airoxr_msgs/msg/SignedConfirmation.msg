# A ConfirmationToken and its Ed25519 signature (RFC 8032). The signature
# covers the token's own CDR encoding, header included: the bytes
# airoxr::serialize(token) produces. scripts/airoxr-token.py makes these.

ConfirmationToken token
uint8[64] signature
