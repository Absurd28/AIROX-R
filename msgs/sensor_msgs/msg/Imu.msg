# An inertial measurement. Same fields as ROS 2's sensor_msgs/msg/Imu.
# Covariances are row-major 3x3; a first element of -1 means "not provided"
# (orientation is -1 when the IMU gives no orientation estimate).

std_msgs/Header header
geometry_msgs/Quaternion orientation
float64[9] orientation_covariance
geometry_msgs/Vector3 angular_velocity          # rad/s
float64[9] angular_velocity_covariance
geometry_msgs/Vector3 linear_acceleration       # m/s^2
float64[9] linear_acceleration_covariance
