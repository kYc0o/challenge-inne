#include "ambient_light.h"
#include "device_config.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <driver/gpio.h>
#include "hw_i2c.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/*
 * Host-only stubs for ESP-IDF's cross-core spinlock primitives. The Linux
 * preview FreeRTOS port does not expose `portMUX_TYPE`/`portENTER_CRITICAL`
 * (they are an Espressif extension). Defining them globally via the
 * force-included `unit_tests_definitions.h` would break ESP-IDF's own
 * components, because <freertos/portable.h> uses `#ifndef portENTER_CRITICAL`
 * as the gate to pull in <freertos/portmacro.h>. Scoping the stubs to this
 * TU and gating them on PROJECT_UNIT_TESTS keeps the on-target build
 * untouched.
 */
#ifdef PROJECT_UNIT_TESTS
#ifndef portENTER_CRITICAL
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED		0
#define portENTER_CRITICAL(mux)				((void)(mux))
#define portEXIT_CRITICAL(mux)				((void)(mux))
#endif
#endif

/* --- ALS3000 hardware definitions ---------------------------------------- */

#define ALS3000_I2C_ADDR					0x29

/* Register map (see SPEC.md). */
#define ALS3000_REG_CONTROL					0x00
#define ALS3000_REG_CONFIG					0x01
#define ALS3000_REG_DATA_LOW				0x04
#define ALS3000_REG_THRESHOLD_HIGH			0x06
#define ALS3000_REG_THRESHOLD_LOW			0x07
#define ALS3000_REG_INT_STATUS				0x08

/* CONTROL register values. */
#define ALS3000_CONTROL_STANDBY				0x00
#define ALS3000_CONTROL_ACTIVE				0x01

/* CONFIG register: bit 0 = interrupt enable, bits 2:1 = gain (00 = 1x). */
#define ALS3000_CONFIG_INT_EN_GAIN_1X		0x01

/* Default upper threshold programmed during init (lux). */
#define ALS3000_DEFAULT_THRESHOLD			1000

/* --- Task / debounce constants ------------------------------------------- */

#define DEBOUNCE_TIME_MS					30
#define TASK_STACK_SIZE						2560
#define TASK_PRIORITY						5
#define TASK_CORE							1

/* --- File-static state --------------------------------------------------- */

static const char *TAG = "ambient_light";

static TaskHandle_t s_pTaskHandler = NULL;
static SemaphoreHandle_t s_pSemaphoreHandle = NULL;
static StaticSemaphore_t s_sSemaphoreBuffer;

/*
 * Shared state is published by the processing task and consumed by API
 * callers on potentially other cores. A portMUX spinlock is the standard
 * ESP-IDF cross-core primitive for short non-ISR critical sections, and
 * `volatile` forbids intra-thread reordering of the (flag, value) tuple.
 */
static portMUX_TYPE s_sLock = portMUX_INITIALIZER_UNLOCKED;
static AmbientLightCallback_t s_cbCallback = NULL;
static volatile uint16_t s_uwLastReading = 0;
static volatile bool s_isDataReady = false;


/* --- ISR ------------------------------------------------------------------ */

static void IRAM_ATTR s_ambientLightIntrEvent(void *pArg)
{
	(void)pArg;
	BaseType_t ubHigherPriorityTaskWoken = pdFALSE;

	/* Disarm immediately; the task re-arms after debounce + INT_STATUS read. */
	gpio_isr_handler_remove(CONFIG_PIN_AMBIENT_LIGHT_ALERT);

	BaseType_t ubRet = xSemaphoreGiveFromISR(s_pSemaphoreHandle, &ubHigherPriorityTaskWoken);
	if (pdTRUE == ubRet && pdTRUE == ubHigherPriorityTaskWoken) {
		portYIELD_FROM_ISR();
	}
}


/* --- Low-level I2C helpers ------------------------------------------------ */

static esp_err_t s_writeReg8(uint8_t ubReg, uint8_t ubValue)
{
	uint8_t pubTxBuff[2] = {ubReg, ubValue};
	return i2cWrite(ALS3000_I2C_ADDR, pubTxBuff, sizeof(pubTxBuff));
}


static esp_err_t s_writeReg16LE(uint8_t ubReg, uint16_t uwValue)
{
	/* Device expects little-endian: low byte first. */
	uint8_t pubTxBuff[3] = {
		ubReg,
		(uint8_t)(uwValue & 0xFFU),
		(uint8_t)((uwValue >> 8) & 0xFFU),
	};
	return i2cWrite(ALS3000_I2C_ADDR, pubTxBuff, sizeof(pubTxBuff));
}


static esp_err_t s_readReg8(uint8_t ubReg, uint8_t *pubValue)
{
	return i2cRead(ALS3000_I2C_ADDR, ubReg, pubValue, 1);
}


static esp_err_t s_readSensorData(uint16_t *puwLux)
{
	/*
	 * Read DATA_LOW + DATA_HIGH in one transaction. The device returns
	 * [DATA_LOW, DATA_HIGH]; combine with DATA_HIGH as MSB.
	 */
	uint8_t pubData[2] = {0};
	esp_err_t lErr = i2cRead(ALS3000_I2C_ADDR, ALS3000_REG_DATA_LOW, pubData, sizeof(pubData));

	if (ESP_OK == lErr) {
		*puwLux = (uint16_t)(((uint16_t)pubData[1] << 8) | pubData[0]);
	}

	return lErr;
}


/* --- GPIO configuration --------------------------------------------------- */

static void s_configureGpio(void)
{
	gpio_config_t sGpioConfig = {
		.mode = GPIO_MODE_INPUT,
		.pin_bit_mask = (1ULL << CONFIG_PIN_AMBIENT_LIGHT_ALERT),
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.intr_type = GPIO_INTR_NEGEDGE,
	};
	gpio_config(&sGpioConfig);
	gpio_isr_handler_add(CONFIG_PIN_AMBIENT_LIGHT_ALERT, s_ambientLightIntrEvent, NULL);
}


/* --- Processing task ------------------------------------------------------ */

static void s_ambientLightTask(void *pArgs)
{
	(void)pArgs;
	#ifdef PROJECT_UNIT_TESTS
		bool isInfiniteLoop = false;
	#else
		bool isInfiniteLoop = true;
	#endif

	do {
		xSemaphoreTake(s_pSemaphoreHandle, portMAX_DELAY);
		ESP_LOGI(TAG, "alert triggered");

		vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

		/* Reading INT_STATUS clears the ALERT pin per the device contract. */
		uint8_t ubStatus = 0;
		esp_err_t lErr = s_readReg8(ALS3000_REG_INT_STATUS, &ubStatus);
		if (ESP_OK != lErr) {
			ESP_LOGE(TAG, "INT_STATUS read failed: 0x%X", lErr);
			goto rearm;
		}

		uint16_t uwLux = 0;
		lErr = s_readSensorData(&uwLux);
		if (ESP_OK != lErr) {
			ESP_LOGE(TAG, "data read failed: 0x%X", lErr);
			goto rearm;
		}

		ESP_LOGI(TAG, "ambient light: %u lux", (unsigned int)uwLux);

		/* Publish reading and snapshot the callback atomically. */
		AmbientLightCallback_t cbLocal = NULL;
		taskENTER_CRITICAL(&s_sLock);
		s_uwLastReading = uwLux;
		s_isDataReady = true;
		cbLocal = s_cbCallback;
		taskEXIT_CRITICAL(&s_sLock);

		if (NULL != cbLocal) {
			cbLocal(uwLux);
		}

rearm:
		gpio_isr_handler_add(CONFIG_PIN_AMBIENT_LIGHT_ALERT, s_ambientLightIntrEvent, NULL);
	} while (isInfiniteLoop);

	s_pTaskHandler = NULL;
	vTaskDelete(NULL);
}


/* --- Public API ----------------------------------------------------------- */

esp_err_t ambientLightInit(void)
{
	esp_err_t lErr = ESP_OK;

	s_pSemaphoreHandle = xSemaphoreCreateBinaryStatic(&s_sSemaphoreBuffer);
	if (NULL == s_pSemaphoreHandle) {
		ESP_LOGE(TAG, "semaphore create failed");
		lErr = ESP_FAIL;
		goto init_fail;
	}

	s_configureGpio();

	lErr = s_writeReg8(ALS3000_REG_CONTROL, ALS3000_CONTROL_ACTIVE);
	if (ESP_OK != lErr) {
		ESP_LOGE(TAG, "CONTROL write failed: 0x%X", lErr);
		goto init_fail;
	}

	lErr = s_writeReg8(ALS3000_REG_CONFIG, ALS3000_CONFIG_INT_EN_GAIN_1X);
	if (ESP_OK != lErr) {
		ESP_LOGE(TAG, "CONFIG write failed: 0x%X", lErr);
		goto init_fail;
	}

	lErr = s_writeReg16LE(ALS3000_REG_THRESHOLD_HIGH, ALS3000_DEFAULT_THRESHOLD);
	if (ESP_OK != lErr) {
		ESP_LOGE(TAG, "THRESHOLD_HIGH write failed: 0x%X", lErr);
		goto init_fail;
	}

	lErr = s_writeReg16LE(ALS3000_REG_THRESHOLD_LOW, 0);
	if (ESP_OK != lErr) {
		ESP_LOGE(TAG, "THRESHOLD_LOW write failed: 0x%X", lErr);
		goto init_fail;
	}

	/* Clear any pending interrupt latched while we were configuring. */
	uint8_t ubStatus = 0;
	lErr = s_readReg8(ALS3000_REG_INT_STATUS, &ubStatus);
	if (ESP_OK != lErr) {
		ESP_LOGE(TAG, "INT_STATUS clear failed: 0x%X", lErr);
		goto init_fail;
	}

	if (!xTaskCreatePinnedToCore(s_ambientLightTask, "ambient_light", TASK_STACK_SIZE,
			NULL, TASK_PRIORITY, &s_pTaskHandler, TASK_CORE)) {
		ESP_LOGE(TAG, "task create failed");
		lErr = ESP_FAIL;
		goto init_fail;
	}

	return ESP_OK;

	/*
	 * Roll back partial initialisation. Order is the reverse of the happy
	 * path: tear down the GPIO/ISR (it was the first hardware-visible side
	 * effect after the semaphore) and zero the semaphore handle so a retry
	 * sees a clean slate. The static semaphore buffer is reusable; we only
	 * forget the handle. The sensor itself is left in whatever state it
	 * reached — without a working bus we cannot reliably command it back to
	 * standby, and the caller is expected to power-cycle on init failure.
	 */
init_fail:
	gpio_isr_handler_remove(CONFIG_PIN_AMBIENT_LIGHT_ALERT);
	gpio_reset_pin(CONFIG_PIN_AMBIENT_LIGHT_ALERT);
	s_pSemaphoreHandle = NULL;
	return lErr;
}


esp_err_t ambientLightRead(uint16_t *pwLux)
{
	if (NULL == pwLux) {
		return ESP_ERR_INVALID_ARG;
	}

	esp_err_t lErr = ESP_OK;
	taskENTER_CRITICAL(&s_sLock);
	if (!s_isDataReady) {
		lErr = ESP_ERR_NOT_FOUND;
	} else {
		*pwLux = s_uwLastReading;
	}
	taskEXIT_CRITICAL(&s_sLock);

	return lErr;
}


esp_err_t ambientLightSetThreshold(uint16_t uwThreshold)
{
	return s_writeReg16LE(ALS3000_REG_THRESHOLD_HIGH, uwThreshold);
}


esp_err_t ambientLightSleep(void)
{
	return s_writeReg8(ALS3000_REG_CONTROL, ALS3000_CONTROL_STANDBY);
}


esp_err_t ambientLightWake(void)
{
	return s_writeReg8(ALS3000_REG_CONTROL, ALS3000_CONTROL_ACTIVE);
}


void ambientLightRegisterCallback(AmbientLightCallback_t cbCallback)
{
	taskENTER_CRITICAL(&s_sLock);
	s_cbCallback = cbCallback;
	taskEXIT_CRITICAL(&s_sLock);
}


#ifdef PROJECT_UNIT_TESTS
void ambientLightTestSetUp(void)
{
	s_pTaskHandler = NULL;
	s_pSemaphoreHandle = NULL;
	s_cbCallback = NULL;
	s_uwLastReading = 0;
	s_isDataReady = false;
}
#endif
