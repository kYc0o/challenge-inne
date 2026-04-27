/*
 * Phase 2 build-only scaffold.
 *
 * Confirms ambient_light.c compiles and links against the project's mocks
 * (FreeRTOS, driver/gpio, hw_i2c) on the Linux preview target. Real unit
 * tests live under part3_unit_tests/ and exercise the public API against
 * the same mocks.
 */

#include "unity.h"
#include "ambient_light.h"

void setUp(void)
{
}

void tearDown(void)
{
}

void testAmbientLightBuilds(void)
{
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightInit);
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightRead);
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightSetThreshold);
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightSleep);
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightWake);
    TEST_ASSERT_NOT_NULL((const void *)&ambientLightRegisterCallback);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    UNITY_BEGIN();
    RUN_TEST(testAmbientLightBuilds);
    return UNITY_END();
}
