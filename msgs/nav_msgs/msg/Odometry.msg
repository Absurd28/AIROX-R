# An estimate of a robot's position and velocity. Same fields as ROS 2's
# nav_msgs/msg/Odometry: the pose is in header.frame_id ("odom"), the twist
# in child_frame_id ("base_link"). apps/base_controller publishes it on /odom.

std_msgs/Header header
string child_frame_id
geometry_msgs/PoseWithCovariance pose
geometry_msgs/TwistWithCovariance twist
