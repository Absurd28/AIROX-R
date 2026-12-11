# Start installing a firmware image on a node (apps/update_node, topic
# /update/begin). Installing is the hazardous action "update/install" whose
# target is the image's SHA-256 in lower-case hex: it needs a signed
# confirmation for exactly that image (scripts/airoxr-token.py), and where
# CONFIG_AIROXR_REQUIRE_PHYSICAL_ARM is set, the node's arm input too. An
# empty confirmation (no action) means none was given.

uint32 size                       # image bytes (an MCUboot-signed .bin)
uint8[32] sha256                  # SHA-256 of those bytes
SignedConfirmation confirmation
