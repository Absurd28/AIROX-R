# A request for a person's confirmation (topic /confirm/request), from the
# assistant (AIRA-R) to the operator's confirmer (scripts/airoxr-confirm.py).
# The confirmer holds the operator key; the assistant never does. If the
# operator agrees, the confirmer signs a token for exactly this action and
# target, and replies on /confirm/reply.

string<=32 id           # chosen by the requester; the reply repeats it
string<=64 action       # e.g. "base/arm"
string<=64 target       # e.g. "base"
string<=160 summary     # one line for the operator, e.g. "AIRA-R asks to arm the base to drive to the charger"
uint8 origin            # who asks: ActionRecord's ORIGIN_ASSISTANT or ORIGIN_OPERATOR
