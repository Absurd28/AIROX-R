# Arm or disarm a robot base (apps/base_controller, topic /base/arm).
# Arming is a configure action: it needs a signed confirmation for action
# "base/arm" on the base's target (scripts/airoxr-token.py makes one).
# Disarming is always allowed, and the confirmation is then ignored.

bool arm
SignedConfirmation confirmation
