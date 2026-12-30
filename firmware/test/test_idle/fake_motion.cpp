// In a file of its own, over idle.cpp's weak default.
#include "../../src/hal/imu_hal.h"

bool moved = false;
bool imu_hal_take_motion(void) {
    const bool m = moved;
    moved = false;
    return m;
}
