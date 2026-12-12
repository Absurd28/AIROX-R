# A pose with its uncertainty. Same fields as ROS 2's
# geometry_msgs/msg/PoseWithCovariance: the row-major 6x6 covariance of
# (x, y, z, rotation about x, about y, about z).

Pose pose
float64[36] covariance
