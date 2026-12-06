# A point in time: seconds and nanoseconds since an epoch (usually the
# Unix epoch, or the start of a simulation). Same fields as ROS 2's
# builtin_interfaces/msg/Time, so the wire format matches.

int32 sec        # seconds; may be negative
uint32 nanosec   # nanoseconds, 0 to 999999999
