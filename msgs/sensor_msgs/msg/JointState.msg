# The state of a set of joints. Same fields as ROS 2's
# sensor_msgs/msg/JointState: name[i] goes with position[i], velocity[i]
# and effort[i]; an empty array means "not measured".

std_msgs/Header header
string[] name
float64[] position   # rad or m
float64[] velocity   # rad/s or m/s
float64[] effort     # N*m or N
