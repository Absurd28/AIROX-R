# The state of a robot base (apps/base_controller, topic /base/state, 2 Hz).
# What an assistant or an operator reads before asking the base to move.

builtin_interfaces/Time stamp
bool armed
bool devices_ready       # every device found and reporting
float64 max_linear       # m/s: the speed envelope the base enforces
float64 max_angular      # rad/s
string<=48 last_event    # the last thing the base refused or stopped for, e.g. "health/deadman:no-command"
