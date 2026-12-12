# apps/navigator's progress (topic /nav/status): at 5 Hz, and at once on
# every change of state.

uint8 IDLE=0
uint8 DRIVING=1
uint8 ARRIVED=2
uint8 FAILED=3
uint8 CANCELLED=4

builtin_interfaces/Time stamp
string<=32 id          # the goal's id ("" when idle with no goal yet)
string<=32 label
uint8 state
float64 remaining      # m (GOTO, MOVE) or rad (TURN) still to go
string<=48 reason      # FAILED or CANCELLED: why, e.g. "odom-stale", "no-progress"
