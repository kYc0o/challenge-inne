#ifndef AMBIENT_LIGHT_H_
#define AMBIENT_LIGHT_H_

#include <stdint.h>
#include "esp_err.h"

/**
 * @brief Callback invoked from the processing task when the ALS3000 ALERT
 *        interrupt fires (i.e. the latest reading exceeded the upper
 *        threshold).
 *
 * The callback runs in the ambient-light task context. Keep it short and
 * non-blocking; do not call `ambientLightRegisterCallback` from inside it.
 *
 * @param uwLux - latest ambient-light reading in lux that triggered the alert
 */
typedef void (*AmbientLightCallback_t)(uint16_t uwLux);

/**
 * @brief Initialise the ALS3000 ambient-light sensor component.
 *
 * Steps performed:
 *   1. Create the static binary semaphore.
 *   2. Configure CONFIG_PIN_AMBIENT_LIGHT_ALERT (input, pull-up, neg-edge).
 *   3. Put the sensor in active mode (CONTROL = 0x01).
 *   4. Enable the alert interrupt (CONFIG = 0x01, gain 1x).
 *   5. Set the upper threshold to 1000 lux.
 *   6. Set the lower threshold to 0x0000.
 *   7. Clear any pending alert by reading INT_STATUS.
 *   8. Create the processing task on core 1 (stack 2560, priority 5).
 *
 * Must be called after `gpio_install_isr_service()` and `i2cInit()`. On
 * failure of any step, partially-initialised resources are rolled back
 * before returning.
 *
 * @return ESP_OK on success; ESP_FAIL or the underlying I2C/RTOS error
 *         otherwise.
 */
esp_err_t ambientLightInit(void);

/**
 * @brief Read the most recent ambient-light value cached by the task.
 *
 * @param pwLux - out: latest reading in lux. Must not be NULL.
 *
 * @return ESP_OK on success; ESP_ERR_INVALID_ARG if @p pwLux is NULL;
 *         ESP_ERR_NOT_FOUND if no alert has been processed yet.
 */
esp_err_t ambientLightRead(uint16_t *pwLux);

/**
 * @brief Programme the upper threshold register (THRESHOLD_HIGH).
 *
 * The alert pin asserts when the next reading is strictly greater than
 * @p uwThreshold. The 16-bit value is written little-endian as required by
 * the device.
 *
 * @param uwThreshold - new upper threshold in lux
 *
 * @return ESP_OK on success, otherwise the underlying I2C error.
 */
esp_err_t ambientLightSetThreshold(uint16_t uwThreshold);

/**
 * @brief Put the sensor in standby mode (CONTROL = 0x00).
 *
 * @return ESP_OK on success, otherwise the underlying I2C error.
 */
esp_err_t ambientLightSleep(void);

/**
 * @brief Put the sensor in active mode (CONTROL = 0x01).
 *
 * @return ESP_OK on success, otherwise the underlying I2C error.
 */
esp_err_t ambientLightWake(void);

/**
 * @brief Register (or unregister) a callback for threshold-alert events.
 *
 * @param cbCallback - callback to invoke from the processing task, or NULL
 *                     to unregister.
 */
void ambientLightRegisterCallback(AmbientLightCallback_t cbCallback);

#ifdef PROJECT_UNIT_TESTS
void ambientLightTestSetUp(void);
#endif

#endif /* AMBIENT_LIGHT_H_ */
