# An orientation as a quaternion. Same fields as ROS 2's
# geometry_msgs/msg/Quaternion. ROS 2 gives w a default of 1; msggen has no
# default values (they do not change the wire format or the type hash), so
# set w = 1 yourself for "no rotation".

float64 x
float64 y
float64 z
float64 w
