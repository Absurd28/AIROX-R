# A simulated IMU reading, published by the simulator on
# airoxr/sim/<robot>/<device>. Sensor frame, SI units.

int64 stamp_ns
float64[3] accel   # m/s^2, includes gravity
float64[3] gyro    # rad/s
