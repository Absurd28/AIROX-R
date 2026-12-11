# An update node's state (topic /update/status): after every request it
# handles, and once a second.

string<=16 state    # idle, receiving, rebooting, refused or failed
uint32 received     # image bytes written so far
string<=48 detail   # why, for refused or failed (a broker reason, or e.g. hash-mismatch)
string<=32 version  # the running image's version (CONFIG_AIROXR_UPDATE_VERSION)
bool confirmed      # the running image is confirmed with the bootloader
