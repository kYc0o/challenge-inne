#include "temperature_sensor.h"
#include "device_config.h"
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <driver/gpio.h>
/*
 * fix(A1,A3): all I2C goes through the project's shared, mutex-protected
 * bus (i2cRead / i2cWrite from hw_i2c.h). The original code used raw
 * `i2c_master_*` from <driver/i2c.h>, which (a) bypasses the bus mutex so
 * concurrent components can corrupt each other's transactions, (b) hard-codes
 * I2C_NUM_1 instead of letting the platform layer decide, and (c) makes the
 * component impossible to unit-test against the project's CMock mocks for
 * hw_i2c.
 */
#include "hw_i2c.h"

/*
 * Host-only stubs for ESP-IDF's cross-core spinlock primitives. The Linux
 * preview FreeRTOS port does not provide `portMUX_TYPE` / `portENTER_CRITICAL`
 * (they are an Espressif extension on top of vanilla FreeRTOS). Defining
 * them globally via the force-included `unit_tests_definitions.h` would
 * break the include sequence in ESP-IDF's own components, because
 * <freertos/portable.h> uses `#ifndef portENTER_CRITICAL` as the gate to
 * pull in <freertos/portmacro.h>. Scoping the stubs to this TU and gating
 * them on PROJECT_UNIT_TESTS keeps the on-target build untouched.
 */
#ifdef PROJECT_UNIT_TESTS
#ifndef portENTER_CRITICAL
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED		0
#define portENTER_CRITICAL(mux)				((void)(mux))
#define portEXIT_CRITICAL(mux)				((void)(mux))
#endif
#endif

#define TEMP_SENSOR_I2C_ADDR		0x48
#define TEMP_REG_DATA				0x00
#define TEMP_REG_CONFIG				0x01
#define TEMP_REG_ALERT_HIGH			0x02
#define TEMP_REG_ALERT_LOW			0x03
#define TEMP_CONFIG_STANDBY			0x01
#define TEMP_CONFIG_ACTIVE			0x00

#define DEBOUNCE_TIME_MS			30

/*
 * fix(E5): replace magic numbers with named macros (per coding_rules).
 * fix(B3): TASK_STACK_SIZE was 1024 — far too small once the task body
 * does a `snprintf` of a float and several ESP_LOG calls (the ESP-IDF
 * logging path plus soft-float routinely consume 1.5–2 KB on ESP32-S3).
 * Reference/door_sensor.c uses 2560 for a strictly simpler task; that is
 * the project-wide minimum.
 */
#define TASK_STACK_SIZE				2560
#define TASK_PRIORITY				5
#define TASK_CORE					1
#define ALERT_MSG_LEN				48
#define TEMP_ALERT_HIGH_RAW			5000
#define TEMP_ALERT_LOW_RAW			(-1000)
#define TEMP_LSB_PER_DEG_C			256.0f

/*
 * fix(E1): TAG must be file-static, const, and a pointer to a const string
 * literal. The previous `char TAG[] = "..."` had external linkage (collides
 * across TUs), put the bytes in writable .data, and violated the project
 * convention `static const char *TAG = "..."` (see coding_rules and
 * reference/door_sensor.c).
 */
static const char *TAG = "temp_sensor";

static TaskHandle_t s_pTaskHandler = NULL;
static SemaphoreHandle_t s_pSemaphoreHandle = NULL;
static StaticSemaphore_t s_sSemaphoreBuffer;

/*
 * fix(C1): the cached reading and the data-ready flag are produced by the
 * task on core 1 and consumed by `temperatureSensorRead` on whatever core
 * the caller runs on. Without synchronisation a reader can observe
 * `s_isDataReady == true` while `s_wLastReading` still holds half of the
 * previous sample (the int16 store is one instruction on Xtensa, but the
 * compiler is otherwise free to reorder the two stores). A portMUX spinlock
 * is the standard ESP-IDF cross-core primitive for short critical sections
 * outside an ISR — cheaper than a mutex and safe to mix with FreeRTOS
 * scheduling. `volatile` on its own would not help: it forbids reordering
 * within a single thread but not across cores.
 *
 * fix(C2): the callback pointer is read in the task and written by
 * `temperatureSensorRegisterCallback` from arbitrary context. Snapshotting
 * it under the same lock and invoking the local copy avoids the
 * read-then-call race where the pointer could be cleared between the NULL
 * check and the call.
 */
static portMUX_TYPE s_sLock = portMUX_INITIALIZER_UNLOCKED;
static TemperatureCallback_t s_cbTempCallback = NULL;
static volatile int16_t s_wLastReading = 0;
static volatile bool s_isDataReady = false;


/*
 * fix(E3): function opening brace must be on its own line, per coding_rules
 * (see reference/door_sensor.c for the canonical style).
 *
 * fix(B1): place the ISR in IRAM. Without IRAM_ATTR a flash cache miss or an
 * in-progress flash op can stall the handler by tens of microseconds.
 *
 * fix(B2): yield only when the give actually woke a higher-priority task.
 * The original code called portYIELD_FROM_ISR() unconditionally and dropped
 * the give's return value, forcing a context switch out of every interrupt
 * (inflating IRQ latency) and silently masking missed semaphore signals.
 * Mirrors reference/door_sensor.c.
 */
static void IRAM_ATTR s_tempAlertIntrEvent(void *pArg)
{
	(void)pArg;  /* fix(E7): silence -Wunused-parameter under stricter flags. */
	/*
	 * fix(E6): BaseType_t is signed (int32_t-ish); the `ul` prefix implies
	 * uint32_t. Reference/door_sensor.c uses `ub`; matching that here.
	 */
	BaseType_t ubHigherPriorityTaskWoken = pdFALSE;

	/*
	 * Disable the interrupt immediately to prevent re-entry during debounce.
	 * The task re-arms the handler at the bottom of its loop.
	 */
	gpio_isr_handler_remove(CONFIG_PIN_TEMP_ALERT);

	BaseType_t ubRet = xSemaphoreGiveFromISR(s_pSemaphoreHandle, &ubHigherPriorityTaskWoken);
	if (pdTRUE == ubRet && pdTRUE == ubHigherPriorityTaskWoken) {
		portYIELD_FROM_ISR();
	}
}


static void s_configureGpio(void)
{
	gpio_config_t sGpioConfig = {
		.mode = GPIO_MODE_INPUT,
		.pin_bit_mask = (1ULL << CONFIG_PIN_TEMP_ALERT),
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.intr_type = GPIO_INTR_NEGEDGE,
	};
	gpio_config(&sGpioConfig);
	gpio_isr_handler_add(CONFIG_PIN_TEMP_ALERT, s_tempAlertIntrEvent, NULL);
}


static esp_err_t s_readTemperature(int16_t *pwTemperature)
{
	/*
	 * fix(E6): array-of-uint8_t parameter naming follows the pointer-style
	 * `pub` prefix per coding_rules.
	 */
	uint8_t pubData[2] = {0};

	/* fix(A1): use the abstraction; the timeout is owned by hw_i2c. */
	esp_err_t lErr = i2cRead(TEMP_SENSOR_I2C_ADDR, TEMP_REG_DATA, pubData, sizeof(pubData));

	/*
	 * fix(E4): constant on the LHS so an accidental `=` instead of `==` fails
	 * to compile. Same rationale at every comparison below.
	 */
	if (ESP_OK == lErr) {
		/* fix(E6): use a typed and prefixed variable. */
		int16_t wTemperature = (int16_t)(((uint16_t)pubData[0] << 8) | pubData[1]);
		*pwTemperature = wTemperature;
	}

	return lErr;
}


static esp_err_t s_writeConfig(uint8_t ubValue)
{
	/* fix(E6): pubTxBuff matches the pointer/array convention. */
	uint8_t pubTxBuff[2] = {TEMP_REG_CONFIG, ubValue};
	/* fix(A1): use the abstraction. */
	return i2cWrite(TEMP_SENSOR_I2C_ADDR, pubTxBuff, sizeof(pubTxBuff));
}


static void s_tempSensorTask(void *pArgs)
{
	(void)pArgs;  /* fix(E7) */
	#ifdef PROJECT_UNIT_TESTS
		bool isInfiniteLoop = false;
	#else
		bool isInfiniteLoop = true;
	#endif

	do {
		xSemaphoreTake(s_pSemaphoreHandle, portMAX_DELAY);
		ESP_LOGI(TAG, "alert triggered");

		vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

		int16_t wReading = 0;
		esp_err_t lErr = s_readTemperature(&wReading);

		if (ESP_OK != lErr) {  /* fix(E4) */
			ESP_LOGE(TAG, "read error: 0x%X", lErr);
			goto read_done;
		}

		float fResult = (float)wReading / TEMP_LSB_PER_DEG_C;  /* fix(E5,E6) */
		ESP_LOGI(TAG, "temperature: %.1f C", fResult);

		/* fix(C1,C2): publish reading and snapshot the callback atomically. */
		TemperatureCallback_t cbLocal = NULL;
		taskENTER_CRITICAL(&s_sLock);
		s_wLastReading = wReading;
		s_isDataReady = true;
		cbLocal = s_cbTempCallback;
		taskEXIT_CRITICAL(&s_sLock);

		if (NULL != cbLocal) {
			cbLocal(wReading);
		}

		/*
		 * fix(D1): the original code did `malloc(48)` unconditionally and
		 * freed only inside the alert branch, leaking 48 bytes per
		 * non-extreme reading (i.e. essentially every iteration on a
		 * working sensor). On a long-running medical device this exhausts
		 * the heap.
		 *
		 * fix(D2): if malloc returned NULL, the alert branch then printed
		 * `ESP_LOGW(TAG, "%s", pAlertMsg)` with a NULL pointer — undefined
		 * behaviour by the C standard. Memory pressure would have turned a
		 * recoverable allocation failure into a crash.
		 *
		 * fix(D3): there is no reason to use the heap on the alert hot
		 * path (potentially up to ~33 Hz given the 30 ms debounce). The
		 * task stack — sized 2560 since fix(B3) — has plenty of room for
		 * a 48-byte buffer with a clearly bounded lifetime.
		 */
		/* fix(E5): named alert thresholds. */
		if (TEMP_ALERT_HIGH_RAW < wReading || TEMP_ALERT_LOW_RAW > wReading) {
			char szAlertMsg[ALERT_MSG_LEN];
			snprintf(szAlertMsg, sizeof(szAlertMsg),
			         "temp_alert:raw=%d,c=%.1f", wReading, fResult);
			ESP_LOGW(TAG, "%s", szAlertMsg);
		}

read_done:
		gpio_isr_handler_add(CONFIG_PIN_TEMP_ALERT, s_tempAlertIntrEvent, NULL);
	} while (isInfiniteLoop);

	s_pTaskHandler = NULL;
	vTaskDelete(NULL);
}


/*
 * fix(E2,E3): the empty parameter list must be `(void)` — the K&R-style `()`
 * disables argument-list type checking, so an accidental call site like
 * `temperatureSensorInit(foo)` would compile silently. The header already
 * declares `(void)`; matching the definition restores prototype checking.
 *
 * fix(E3): opening brace on its own line.
 */
esp_err_t temperatureSensorInit(void)
{
	esp_err_t lErr = ESP_OK;

	s_pSemaphoreHandle = xSemaphoreCreateBinaryStatic(&s_sSemaphoreBuffer);

	s_configureGpio();

	/* fix(E5,B3): named macros and stack bumped to project minimum. */
	if (!xTaskCreatePinnedToCore(s_tempSensorTask, "temp_sensor", TASK_STACK_SIZE,
			NULL, TASK_PRIORITY, &s_pTaskHandler, TASK_CORE)) {
		ESP_LOGE(TAG, "Error starting task");
		lErr = ESP_FAIL;
		goto init_fail;
	}

	return ESP_OK;

	/*
	 * fix(A2): roll back partially-initialised resources on failure. The
	 * original code returned ESP_FAIL with the GPIO still configured and
	 * the ISR still armed against a live semaphore that no task would ever
	 * take — the first edge on CONFIG_PIN_TEMP_ALERT would then `Give`
	 * into a void and (before fix(B2)) yield from an ISR with no consumer.
	 * Removing the handler and resetting the pin returns the component to
	 * the same observable state as before init was called, so a retry is
	 * safe. The static semaphore buffer is reusable; we only zero the
	 * handle to mark the component uninitialised.
	 */
init_fail:
	gpio_isr_handler_remove(CONFIG_PIN_TEMP_ALERT);
	gpio_reset_pin(CONFIG_PIN_TEMP_ALERT);
	s_pSemaphoreHandle = NULL;
	return lErr;
}


esp_err_t temperatureSensorRead(int16_t *pwTemperature)
{
	if (NULL == pwTemperature) {  /* fix(E4) */
		return ESP_ERR_INVALID_ARG;
	}

	/* fix(C1): pair with the task-side publish so the reader sees a
	 * consistent (flag, value) tuple. */
	esp_err_t lErr = ESP_OK;
	taskENTER_CRITICAL(&s_sLock);
	if (!s_isDataReady) {
		lErr = ESP_ERR_NOT_FOUND;
	} else {
		*pwTemperature = s_wLastReading;
	}
	taskEXIT_CRITICAL(&s_sLock);

	return lErr;
}


void temperatureSensorRegisterCallback(TemperatureCallback_t cbCallback)
{
	/* fix(C2): pair with the task-side snapshot. */
	taskENTER_CRITICAL(&s_sLock);
	s_cbTempCallback = cbCallback;
	taskEXIT_CRITICAL(&s_sLock);
}


esp_err_t temperatureSensorSleep(void)
{
	return s_writeConfig(TEMP_CONFIG_STANDBY);
}


esp_err_t temperatureSensorWake(void)
{
	return s_writeConfig(TEMP_CONFIG_ACTIVE);
}


#ifdef PROJECT_UNIT_TESTS
void temperatureSensorTestSetUp(void)
{
	s_pTaskHandler = NULL;
	s_pSemaphoreHandle = NULL;
	s_cbTempCallback = NULL;
	s_wLastReading = 0;
	s_isDataReady = false;
}
#endif
