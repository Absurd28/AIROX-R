# One piece of the image being installed (topic /update/chunk), sent in
# order from offset 0 after an allowed UpdateBegin. The node acknowledges
# each on /update/status (received); a sender waits for that before the next.

uint32 offset
uint8[<=512] data
