# One entry in the action log: what was asked, what the permission broker
# decided, and why. Entries are hash-chained, so editing or deleting one
# breaks every later hash. Written in ROS 2 .msg syntax; the code generator
# (Phase 0) will produce C++ types and CDR encoding from it.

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
string node                 # node that ran the broker
string action               # action type name, e.g. "MotorEnable"
string target               # what it acts on, e.g. "axis/0"
uint8 action_class
uint8 origin
uint8 decision
string reason               # airoxr::to_string(Reason), e.g. "needs-token"
uint8[32] prev_hash         # SHA-256 of the previous entry
uint8[32] hash              # SHA-256 of this entry with prev_hash
