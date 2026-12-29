#include "../../hal/imu_hal.h"

void    imu_hal_init(void) {}
void    imu_hal_tick(void) {}
uint8_t imu_hal_rotation_quadrant(void) { return 0; }

// The `motion` command (sim_platform.cpp): the board was picked up.
static bool moved = false;
void sim_inject_motion(void) { moved = true; }
bool imu_hal_take_motion(void) {
    const bool m = moved;
    moved = false;
    return m;
}
