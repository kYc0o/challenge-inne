/*
 * Phase 3 — host unit tests for the ALS3000 ambient_light component.
 *
 * Mocks every external dependency (driver/gpio, FreeRTOS queues/tasks,
 * hw_i2c) via the project-provided CMock configurations. Each test uses
 * the minimum amount of mocking expressivity needed:
 *   - simple register access tests check buffer contents through a
 *     `_StubWithCallback` recorder;
 *   - the alert flow captures the ISR and task function pointers via
 *     `_StubWithCallback` and drives them directly from the test body.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "unity.h"
#include <driver/gpio.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "ambient_light.h"
#include "device_config.h"

#include "Mockgpio.h"
#include "Mockqueue.h"
#include "Mocktask.h"
#include "Mockhw_i2c.h"

/* --- ALS3000 hardware constants mirrored from ambient_light.c ------------ */

#define ALS3000_I2C_ADDR			0x29

#define ALS3000_REG_CONTROL			0x00
#define ALS3000_REG_CONFIG			0x01
#define ALS3000_REG_DATA_LOW		0x04
#define ALS3000_REG_THRESHOLD_HIGH	0x06
#define ALS3000_REG_THRESHOLD_LOW	0x07
#define ALS3000_REG_INT_STATUS		0x08

#define ALS3000_CONTROL_STANDBY		0x00
#define ALS3000_CONTROL_ACTIVE		0x01
#define ALS3000_CONFIG_INT_EN_1X	0x01

#define ALS3000_DEFAULT_THRESHOLD	1000

#define DEBOUNCE_TIME_MS			30
#define TASK_STACK_SIZE				2560
#define TASK_PRIORITY				5
#define TASK_CORE					1

/* --- Test-side recorders / state ----------------------------------------- */

static const SemaphoreHandle_t s_pFakeSemaphore = (SemaphoreHandle_t)0xA15E;

static TaskFunction_t s_pTask = NULL;
static gpio_isr_t s_pIsr = NULL;

/*
 * Ring-of-records for i2cWrite calls. Tests inspect the buffer payloads
 * via this log instead of CMock's array plugin (which is not enabled in
 * test_support/mocks/hw_i2c/mock/mock_config.yaml).
 */
#define I2C_LOG_MAX					16
typedef struct {
	uint8_t ubAddr;
	uint32_t ulSize;
	uint8_t pubBuf[8];
} I2cWriteRecord_t;

static I2cWriteRecord_t s_pI2cWrites[I2C_LOG_MAX];
static unsigned int s_uiI2cWriteCount = 0;

/* Programmable response queue for i2cRead; tests fill it before driving. */
typedef struct {
	uint8_t ubExpectedAddr;
	uint8_t ubExpectedReg;
	uint32_t ulExpectedSize;
	uint8_t pubData[4];
	esp_err_t lRet;
} I2cReadResp_t;

#define I2C_READ_QUEUE_MAX			8
static I2cReadResp_t s_pI2cReads[I2C_READ_QUEUE_MAX];
static unsigned int s_uiI2cReadHead = 0;
static unsigned int s_uiI2cReadCount = 0;

static uint16_t s_uwLastCallbackLux = 0;
static unsigned int s_uiCallbackHitCount = 0;

/* --- setUp / tearDown ---------------------------------------------------- */

static void s_resetI2cLogs(void)
{
	memset(s_pI2cWrites, 0, sizeof(s_pI2cWrites));
	memset(s_pI2cReads, 0, sizeof(s_pI2cReads));
	s_uiI2cWriteCount = 0;
	s_uiI2cReadHead = 0;
	s_uiI2cReadCount = 0;
}

void setUp(void)
{
	/*
	 * CMock keeps Expect/Ignore/Stub registrations until explicitly reset.
	 * Without per-test _Init() the previous test's `_Ignore` would silently
	 * override this test's `_Expect`, masking real failures. Verify() then
	 * Destroy() at tearDown make leftover unmet expectations a hard error.
	 */
	Mockgpio_Init();
	Mockqueue_Init();
	Mocktask_Init();
	Mockhw_i2c_Init();

	s_pTask = NULL;
	s_pIsr = NULL;
	s_uwLastCallbackLux = 0;
	s_uiCallbackHitCount = 0;
	s_resetI2cLogs();
	ambientLightTestSetUp();
	ambientLightRegisterCallback(NULL);
}

void tearDown(void)
{
	Mockgpio_Verify();
	Mockqueue_Verify();
	Mocktask_Verify();
	Mockhw_i2c_Verify();

	Mockgpio_Destroy();
	Mockqueue_Destroy();
	Mocktask_Destroy();
	Mockhw_i2c_Destroy();
}

/* --- CMock stub callbacks ------------------------------------------------ */

static esp_err_t s_cbI2cWriteRecord(uint8_t ubAddr, uint8_t *pVal, uint32_t ulSize, int lCalls)
{
	(void)lCalls;
	TEST_ASSERT_NOT_NULL(pVal);
	TEST_ASSERT_TRUE(s_uiI2cWriteCount < I2C_LOG_MAX);
	TEST_ASSERT_TRUE(ulSize <= sizeof(s_pI2cWrites[0].pubBuf));

	I2cWriteRecord_t *pRec = &s_pI2cWrites[s_uiI2cWriteCount++];
	pRec->ubAddr = ubAddr;
	pRec->ulSize = ulSize;
	memcpy(pRec->pubBuf, pVal, ulSize);
	return ESP_OK;
}

static esp_err_t s_cbI2cReadFromQueue(uint8_t ubAddr, uint8_t ubReg, uint8_t *pVal,
                                      uint32_t ulSize, int lCalls)
{
	(void)lCalls;
	TEST_ASSERT_NOT_NULL(pVal);
	TEST_ASSERT_TRUE_MESSAGE(s_uiI2cReadHead < s_uiI2cReadCount,
		"i2cRead called more times than queued");

	I2cReadResp_t *pResp = &s_pI2cReads[s_uiI2cReadHead++];
	TEST_ASSERT_EQUAL_HEX8(pResp->ubExpectedAddr, ubAddr);
	TEST_ASSERT_EQUAL_HEX8(pResp->ubExpectedReg, ubReg);
	TEST_ASSERT_EQUAL_UINT32(pResp->ulExpectedSize, ulSize);
	memcpy(pVal, pResp->pubData, ulSize);
	return pResp->lRet;
}

static BaseType_t s_cbCaptureTask(
		TaskFunction_t pTaskCode,
		const char *const szName,
		const uint32_t ulStackDepth,
		void *const pParameters,
		UBaseType_t uxPriority,
		TaskHandle_t *const pCreatedTask,
		const BaseType_t lCoreID,
		int lCalls)
{
	(void)pParameters; (void)pCreatedTask; (void)lCalls;
	TEST_ASSERT_NOT_NULL(pTaskCode);
	TEST_ASSERT_EQUAL_STRING("ambient_light", szName);
	TEST_ASSERT_EQUAL_UINT32(TASK_STACK_SIZE, ulStackDepth);
	TEST_ASSERT_EQUAL_UINT(TASK_PRIORITY, uxPriority);
	TEST_ASSERT_EQUAL_INT(TASK_CORE, lCoreID);
	s_pTask = pTaskCode;
	return pdTRUE;
}

static BaseType_t s_cbCaptureTaskFail(
		TaskFunction_t pTaskCode,
		const char *const szName,
		const uint32_t ulStackDepth,
		void *const pParameters,
		UBaseType_t uxPriority,
		TaskHandle_t *const pCreatedTask,
		const BaseType_t lCoreID,
		int lCalls)
{
	(void)pTaskCode; (void)szName; (void)ulStackDepth; (void)pParameters;
	(void)uxPriority; (void)pCreatedTask; (void)lCoreID; (void)lCalls;
	return pdFALSE;
}

static esp_err_t s_cbCaptureIsrAdd(gpio_num_t eGpio, gpio_isr_t pIsr,
                                   void *pArgs, int lCalls)
{
	(void)pArgs; (void)lCalls;
	TEST_ASSERT_EQUAL_INT(CONFIG_PIN_AMBIENT_LIGHT_ALERT, eGpio);
	TEST_ASSERT_NOT_NULL(pIsr);
	s_pIsr = pIsr;
	return ESP_OK;
}

static void s_appCallback(uint16_t uwLux)
{
	s_uwLastCallbackLux = uwLux;
	s_uiCallbackHitCount++;
}

/* --- Helpers ------------------------------------------------------------- */

static void s_queueI2cRead(uint8_t ubReg, uint32_t ulSize, const uint8_t *pubPayload,
                           esp_err_t lRet)
{
	TEST_ASSERT_TRUE(s_uiI2cReadCount < I2C_READ_QUEUE_MAX);
	TEST_ASSERT_TRUE(ulSize <= sizeof(s_pI2cReads[0].pubData));
	I2cReadResp_t *pResp = &s_pI2cReads[s_uiI2cReadCount++];
	pResp->ubExpectedAddr = ALS3000_I2C_ADDR;
	pResp->ubExpectedReg = ubReg;
	pResp->ulExpectedSize = ulSize;
	if (NULL != pubPayload) {
		memcpy(pResp->pubData, pubPayload, ulSize);
	}
	pResp->lRet = lRet;
}

static void s_assertI2cWrite(unsigned int uiIndex, uint8_t ubReg,
                             const uint8_t *pubPayload, uint32_t ulPayloadLen)
{
	TEST_ASSERT_TRUE_MESSAGE(uiIndex < s_uiI2cWriteCount, "missing i2cWrite call");
	const I2cWriteRecord_t *pRec = &s_pI2cWrites[uiIndex];
	TEST_ASSERT_EQUAL_HEX8(ALS3000_I2C_ADDR, pRec->ubAddr);
	TEST_ASSERT_EQUAL_UINT32(1U + ulPayloadLen, pRec->ulSize);
	TEST_ASSERT_EQUAL_HEX8(ubReg, pRec->pubBuf[0]);
	if (NULL != pubPayload) {
		TEST_ASSERT_EQUAL_HEX8_ARRAY(pubPayload, &pRec->pubBuf[1], ulPayloadLen);
	}
}

/*
 * Common happy-path init that captures the task and ISR pointers. Tests
 * exercising the alert flow start from here.
 */
static void s_initAndCapture(void)
{
	gpio_config_ExpectAnyArgsAndReturn(ESP_OK);
	gpio_isr_handler_add_StubWithCallback(s_cbCaptureIsrAdd);
	xQueueGenericCreateStatic_IgnoreAndReturn(s_pFakeSemaphore);
	i2cWrite_StubWithCallback(s_cbI2cWriteRecord);

	/* Init reads INT_STATUS once at the end; queue that response. */
	uint8_t ubStatus = 0;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);
	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	xTaskCreatePinnedToCore_StubWithCallback(s_cbCaptureTask);

	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightInit());
	TEST_ASSERT_NOT_NULL(s_pTask);
	TEST_ASSERT_NOT_NULL(s_pIsr);
}

/* ========================================================================
 *                                  Tests
 * ======================================================================== */

/* --- Init ---------------------------------------------------------------- */

void testAmbientLightInitSuccess(void)
{
	gpio_config_t sExpectedGpio = {
		.mode = GPIO_MODE_INPUT,
		.pin_bit_mask = (1ULL << CONFIG_PIN_AMBIENT_LIGHT_ALERT),
		.pull_down_en = GPIO_PULLDOWN_DISABLE,
		.pull_up_en = GPIO_PULLUP_ENABLE,
		.intr_type = GPIO_INTR_NEGEDGE,
	};
	gpio_config_ExpectAndReturn(&sExpectedGpio, ESP_OK);

	gpio_isr_handler_add_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT,
		NULL, NULL, ESP_OK);
	gpio_isr_handler_add_IgnoreArg_isr_handler();

	xQueueGenericCreateStatic_IgnoreAndReturn(s_pFakeSemaphore);

	i2cWrite_StubWithCallback(s_cbI2cWriteRecord);

	uint8_t ubStatus = 0xFF;  /* arbitrary; we only care it was read. */
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);
	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	xTaskCreatePinnedToCore_ExpectAndReturn(NULL, "ambient_light",
		TASK_STACK_SIZE, NULL, TASK_PRIORITY, NULL, TASK_CORE, pdTRUE);
	xTaskCreatePinnedToCore_IgnoreArg_pvTaskCode();
	xTaskCreatePinnedToCore_IgnoreArg_pvCreatedTask();

	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightInit());

	/* Verify the SPEC init register sequence verbatim. */
	TEST_ASSERT_EQUAL_UINT(4, s_uiI2cWriteCount);

	const uint8_t pubControl[1]    = {ALS3000_CONTROL_ACTIVE};
	const uint8_t pubConfig[1]     = {ALS3000_CONFIG_INT_EN_1X};
	const uint8_t pubThreshHi[2]   = {
		(uint8_t)(ALS3000_DEFAULT_THRESHOLD & 0xFF),
		(uint8_t)((ALS3000_DEFAULT_THRESHOLD >> 8) & 0xFF),
	};
	const uint8_t pubThreshLo[2]   = {0x00, 0x00};

	s_assertI2cWrite(0, ALS3000_REG_CONTROL,        pubControl,  1);
	s_assertI2cWrite(1, ALS3000_REG_CONFIG,         pubConfig,   1);
	s_assertI2cWrite(2, ALS3000_REG_THRESHOLD_HIGH, pubThreshHi, 2);
	s_assertI2cWrite(3, ALS3000_REG_THRESHOLD_LOW,  pubThreshLo, 2);

	TEST_ASSERT_EQUAL_UINT(1, s_uiI2cReadHead);
}

void testAmbientLightInitTaskFail(void)
{
	gpio_config_IgnoreAndReturn(ESP_OK);
	gpio_isr_handler_add_IgnoreAndReturn(ESP_OK);
	xQueueGenericCreateStatic_IgnoreAndReturn(s_pFakeSemaphore);
	i2cWrite_IgnoreAndReturn(ESP_OK);

	uint8_t ubStatus = 0;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);
	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	xTaskCreatePinnedToCore_StubWithCallback(s_cbCaptureTaskFail);

	/* Cleanup path. */
	gpio_isr_handler_remove_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT, ESP_OK);
	gpio_reset_pin_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT, ESP_OK);

	TEST_ASSERT_EQUAL_INT(ESP_FAIL, ambientLightInit());
}

void testAmbientLightInitI2cWriteFail(void)
{
	gpio_config_IgnoreAndReturn(ESP_OK);
	gpio_isr_handler_add_IgnoreAndReturn(ESP_OK);
	xQueueGenericCreateStatic_IgnoreAndReturn(s_pFakeSemaphore);

	/* First i2cWrite (CONTROL) fails — no later writes/reads/task expected. */
	i2cWrite_ExpectAnyArgsAndReturn(ESP_FAIL);

	gpio_isr_handler_remove_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT, ESP_OK);
	gpio_reset_pin_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT, ESP_OK);

	TEST_ASSERT_EQUAL_INT(ESP_FAIL, ambientLightInit());
}

/* --- Read ---------------------------------------------------------------- */

void testAmbientLightReadNullArg(void)
{
	TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, ambientLightRead(NULL));
}

void testAmbientLightReadNotReady(void)
{
	uint16_t uwLux = 0xCAFE;
	TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, ambientLightRead(&uwLux));
	TEST_ASSERT_EQUAL_HEX16(0xCAFE, uwLux);  /* untouched */
}

/* --- Threshold / Sleep / Wake -------------------------------------------- */

void testAmbientLightSetThreshold(void)
{
	i2cWrite_StubWithCallback(s_cbI2cWriteRecord);

	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightSetThreshold(0xBEEF));

	const uint8_t pubExpect[2] = {0xEF, 0xBE};
	s_assertI2cWrite(0, ALS3000_REG_THRESHOLD_HIGH, pubExpect, 2);
	TEST_ASSERT_EQUAL_UINT(1, s_uiI2cWriteCount);
}

void testAmbientLightSleep(void)
{
	i2cWrite_StubWithCallback(s_cbI2cWriteRecord);

	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightSleep());

	const uint8_t pubExpect[1] = {ALS3000_CONTROL_STANDBY};
	s_assertI2cWrite(0, ALS3000_REG_CONTROL, pubExpect, 1);
}

void testAmbientLightWake(void)
{
	i2cWrite_StubWithCallback(s_cbI2cWriteRecord);

	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightWake());

	const uint8_t pubExpect[1] = {ALS3000_CONTROL_ACTIVE};
	s_assertI2cWrite(0, ALS3000_REG_CONTROL, pubExpect, 1);
}

/* --- ISR ----------------------------------------------------------------- */

void testAmbientLightIsr(void)
{
	s_initAndCapture();

	gpio_isr_handler_remove_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT, ESP_OK);
	xQueueGiveFromISR_ExpectAndReturn(s_pFakeSemaphore, NULL, pdTRUE);
	xQueueGiveFromISR_IgnoreArg_pxHigherPriorityTaskWoken();

	BaseType_t ubWoken = pdTRUE;
	xQueueGiveFromISR_ReturnThruPtr_pxHigherPriorityTaskWoken(&ubWoken);

	s_pIsr(NULL);
}

/* --- Task / alert flow --------------------------------------------------- */

void testAmbientLightAlertFlow(void)
{
	ambientLightRegisterCallback(s_appCallback);
	s_initAndCapture();
	s_resetI2cLogs();  /* discard the init INT_STATUS read for clarity. */

	/* Task body expectations. */
	xQueueSemaphoreTake_ExpectAndReturn(s_pFakeSemaphore, portMAX_DELAY, pdTRUE);
	vTaskDelay_Expect(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

	/*
	 * INT_STATUS read (clears alert) followed by 2-byte data read. The
	 * device sends [DATA_LOW, DATA_HIGH]; the driver combines as
	 * (high << 8) | low.
	 */
	uint8_t ubStatus = 0x01;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);

	const uint8_t pubData[2] = {0x34, 0x12};  /* low=0x34, high=0x12 → 0x1234 */
	s_queueI2cRead(ALS3000_REG_DATA_LOW, 2, pubData, ESP_OK);

	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	gpio_isr_handler_add_ExpectAndReturn(CONFIG_PIN_AMBIENT_LIGHT_ALERT,
		NULL, NULL, ESP_OK);
	gpio_isr_handler_add_IgnoreArg_isr_handler();

	vTaskDelete_Expect(NULL);

	s_pTask(NULL);

	TEST_ASSERT_EQUAL_UINT(1, s_uiCallbackHitCount);
	TEST_ASSERT_EQUAL_HEX16(0x1234, s_uwLastCallbackLux);

	/* The cached read should now reflect the published value. */
	uint16_t uwOut = 0;
	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightRead(&uwOut));
	TEST_ASSERT_EQUAL_HEX16(0x1234, uwOut);
}

void testAmbientLightAlertFlowNoCallback(void)
{
	/* Same as above but no callback registered → no crash, value still cached. */
	s_initAndCapture();
	s_resetI2cLogs();

	xQueueSemaphoreTake_ExpectAndReturn(s_pFakeSemaphore, portMAX_DELAY, pdTRUE);
	vTaskDelay_Expect(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

	uint8_t ubStatus = 0x01;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);

	const uint8_t pubData[2] = {0xE8, 0x03};  /* 0x03E8 = 1000 lux */
	s_queueI2cRead(ALS3000_REG_DATA_LOW, 2, pubData, ESP_OK);

	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	gpio_isr_handler_add_ExpectAnyArgsAndReturn(ESP_OK);
	vTaskDelete_Expect(NULL);

	s_pTask(NULL);

	TEST_ASSERT_EQUAL_UINT(0, s_uiCallbackHitCount);

	uint16_t uwOut = 0;
	TEST_ASSERT_EQUAL_INT(ESP_OK, ambientLightRead(&uwOut));
	TEST_ASSERT_EQUAL_HEX16(0x03E8, uwOut);
}

void testAmbientLightTaskIntStatusReadFail(void)
{
	ambientLightRegisterCallback(s_appCallback);
	s_initAndCapture();
	s_resetI2cLogs();

	xQueueSemaphoreTake_ExpectAndReturn(s_pFakeSemaphore, portMAX_DELAY, pdTRUE);
	vTaskDelay_Expect(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

	/* INT_STATUS read fails — task must skip the data read and the callback. */
	uint8_t ubStatus = 0;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_FAIL);
	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	gpio_isr_handler_add_ExpectAnyArgsAndReturn(ESP_OK);
	vTaskDelete_Expect(NULL);

	s_pTask(NULL);

	TEST_ASSERT_EQUAL_UINT(0, s_uiCallbackHitCount);
	TEST_ASSERT_EQUAL_UINT(1, s_uiI2cReadHead);  /* exactly one read attempted */

	uint16_t uwOut = 0;
	TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, ambientLightRead(&uwOut));
}

void testAmbientLightTaskDataReadFail(void)
{
	ambientLightRegisterCallback(s_appCallback);
	s_initAndCapture();
	s_resetI2cLogs();

	xQueueSemaphoreTake_ExpectAndReturn(s_pFakeSemaphore, portMAX_DELAY, pdTRUE);
	vTaskDelay_Expect(pdMS_TO_TICKS(DEBOUNCE_TIME_MS));

	/* INT_STATUS read OK, then data read fails — no callback, no publish. */
	uint8_t ubStatus = 0x01;
	s_queueI2cRead(ALS3000_REG_INT_STATUS, 1, &ubStatus, ESP_OK);

	const uint8_t pubData[2] = {0xFF, 0xFF};
	s_queueI2cRead(ALS3000_REG_DATA_LOW, 2, pubData, ESP_FAIL);

	i2cRead_StubWithCallback(s_cbI2cReadFromQueue);

	gpio_isr_handler_add_ExpectAnyArgsAndReturn(ESP_OK);
	vTaskDelete_Expect(NULL);

	s_pTask(NULL);

	TEST_ASSERT_EQUAL_UINT(0, s_uiCallbackHitCount);

	uint16_t uwOut = 0;
	TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, ambientLightRead(&uwOut));
}

/* ========================================================================
 *                              Test runner
 * ======================================================================== */

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

	UNITY_BEGIN();

	RUN_TEST(testAmbientLightInitSuccess);
	RUN_TEST(testAmbientLightInitTaskFail);
	RUN_TEST(testAmbientLightInitI2cWriteFail);

	RUN_TEST(testAmbientLightReadNullArg);
	RUN_TEST(testAmbientLightReadNotReady);

	RUN_TEST(testAmbientLightSetThreshold);
	RUN_TEST(testAmbientLightSleep);
	RUN_TEST(testAmbientLightWake);

	RUN_TEST(testAmbientLightIsr);

	RUN_TEST(testAmbientLightAlertFlow);
	RUN_TEST(testAmbientLightAlertFlowNoCallback);
	RUN_TEST(testAmbientLightTaskIntStatusReadFail);
	RUN_TEST(testAmbientLightTaskDataReadFail);

	return UNITY_END();
}
