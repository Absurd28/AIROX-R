# A length of time: seconds and nanoseconds. Same fields as ROS 2's
# builtin_interfaces/msg/Duration, so the wire format matches.

int32 sec        # seconds; may be negative
uint32 nanosec   # nanoseconds, 0 to 999999999
