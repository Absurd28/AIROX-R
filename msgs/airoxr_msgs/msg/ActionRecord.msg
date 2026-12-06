# One entry in the action log: what was asked, what the permission broker
# decided, and why. Entries are hash-chained, so editing or deleting one
# breaks every later hash. hash = SHA-256 of this entry's CDR encoding (header
# included) with hash set to zeros; prev_hash is part of what is hashed.

# Action classes (match airoxr::ActionClass)
uint8 CLASS_READ=0
uint8 CLASS_ACTUATE=1
uint8 CLASS_CONFIGURE=2
uint8 CLASS_HAZARDOUS=3

# Decisions (match airoxr::Decision)
uint8 DECISION_ALLOW=0
uint8 DECISION_NEEDS_CONFIRMATION=1
uint8 DECISION_DENY=2

# Who asked
uint8 ORIGIN_LOCAL=0       # code on this node
uint8 ORIGIN_OPERATOR=1    # a person, through a console or a higher tier
uint8 ORIGIN_ASSISTANT=2   # the AI assistant (AIRA-R)

uint64 sequence             # increases by one per entry on this node
builtin_interfaces/Time stamp
string<=32 node             # node that ran the broker
string<=64 action           # action type name, e.g. "MotorEnable"
string<=64 target           # what it acts on, e.g. "axis/0"
uint8 action_class
uint8 origin
uint8 decision
string<=48 reason           # airoxr::to_string(Reason), e.g. "needs-token"
uint8[32] prev_hash         # SHA-256 of the previous entry
uint8[32] hash              # SHA-256 of this entry (see above)
