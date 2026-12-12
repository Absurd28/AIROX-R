# A goal for apps/navigator (topic /nav/goal). The navigator drives the base
# with /cmd_vel until the goal is reached, fails or is cancelled, and reports
# on /nav/status. A new goal replaces the one in progress.

uint8 GOTO=0     # drive to (x, y) in the odometry frame
uint8 MOVE=1     # drive distance m straight ahead (negative: backwards)
uint8 TURN=2     # turn angle rad in place (positive: left)

string<=32 id         # chosen by the sender; /nav/status repeats it
uint8 kind
float64 x             # GOTO: m, frame "odom"
float64 y
float64 distance      # MOVE: m
float64 angle         # TURN: rad
float64 speed         # m/s (GOTO, MOVE) or rad/s (TURN); 0: the navigator's default
uint8 origin          # who asked: ActionRecord's ORIGIN_OPERATOR or ORIGIN_ASSISTANT
string<=32 label      # what the goal is called, e.g. "charger" (for logs and status)
