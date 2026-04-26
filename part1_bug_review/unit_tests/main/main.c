/*
 * Phase 1 build-only scaffold.
 *
 * The goal of this translation unit is NOT to test temperature_sensor yet —
 * it is only to drag temperature_sensor.c through the full ESP-IDF v5.x
 * Linux-preview build (with the project's CMock-based mocks for FreeRTOS,
 * driver/gpio, and hw_i2c) so we can observe what the original, unmodified
 * code does and does not compile against.
 *
 * Real unit tests will be authored in Phase 3 against the corrected driver.
 */

#include "unity.h"
#include "temperature_sensor.h"

void setUp(void)
{
}

void tearDown(void)
{
}

void testTemperatureSensorBuilds(void)
{
    /* If we link, the symbol resolves; that is all this scaffold asserts. */
    TEST_ASSERT_NOT_NULL((const void *)&temperatureSensorInit);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    UNITY_BEGIN();
    RUN_TEST(testTemperatureSensorBuilds);
    return UNITY_END();
}
