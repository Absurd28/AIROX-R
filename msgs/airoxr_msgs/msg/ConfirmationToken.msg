# A person's confirmation for one action on one target, signed with Ed25519 by
# an operator key (see SignedConfirmation). The permission broker accepts it
# once, before it expires, for exactly this action and target.

string<=64 action               # action type name, e.g. "MotorEnable"
string<=64 target               # what it acts on, e.g. "axis/0"
uint8[16] nonce                 # random; a nonce is accepted only once
builtin_interfaces/Time expires # wall-clock time after which it is refused
uint8 key_id                    # which trusted operator key signed it
