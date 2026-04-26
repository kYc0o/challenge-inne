# Part 1 — Bug Review: `temperature_sensor.{c,h}`

This review enumerates every defect found in
[`temperature_sensor.c`](temperature_sensor.c) and
[`temperature_sensor.h`](temperature_sensor.h), grouped by the five
categories called out in [`CHALLENGE.md`](../CHALLENGE.md). Each entry shows
the offending snippet (**What**), its consequence (**Why**), and a corrected
snippet (**Fix**). The reference component
[`reference/door_sensor.c`](../reference/door_sensor.c) and
[`coding_rules/README_C_code_rules.md`](../coding_rules/README_C_code_rules.md)
are the canonical templates against which findings are measured.

> Line numbers refer to the unmodified source as committed in this repository.

---

## A. Architecture violations

### A1. Raw ESP-IDF I2C calls bypass the `hw_i2c` abstraction

**What.** [temperature_sensor.c](temperature_sensor.c#L11):

```c
#include <driver/i2c.h>
```

[temperature_sensor.c](temperature_sensor.c#L60-L62):

```c
esp_err_t lErr = i2c_master_write_read_device(
    I2C_NUM_1, TEMP_SENSOR_I2C_ADDR, (uint8_t[]){TEMP_REG_DATA}, 1,
    data, 2, pdMS_TO_TICKS(100));
```

[temperature_sensor.c](temperature_sensor.c#L74-L76):

```c
return i2c_master_write_to_device(
    I2C_NUM_1, TEMP_SENSOR_I2C_ADDR, pTxBuff, 2, pdMS_TO_TICKS(100));
```

**Why.** The project mandates that every I2C transfer go through the shared,
mutex-protected bus exposed by `hw_i2c.h` (`i2cRead`, `i2cWrite`). Calling
`i2c_master_*` directly:

- bypasses the bus mutex, so concurrent components can corrupt each other's
  transactions;
- couples the driver to a specific `I2C_NUM_1` controller decided elsewhere;
- makes the component impossible to unit-test against the project's CMock
  mocks for `hw_i2c`.

**Fix.**

```c
#include "hw_i2c.h"
...
static esp_err_t s_readTemperature(int16_t *pwTemperature)
{
    uint8_t pubData[2] = {0};
    esp_err_t lErr = i2cRead(TEMP_SENSOR_I2C_ADDR, TEMP_REG_DATA, pubData, sizeof(pubData));
    if (ESP_OK == lErr) {
        *pwTemperature = (int16_t)(((uint16_t)pubData[0] << 8) | pubData[1]);
    }
    return lErr;
}

static esp_err_t s_writeConfig(uint8_t ubValue)
{
    uint8_t pubTxBuff[2] = { TEMP_REG_CONFIG, ubValue };
    return i2cWrite(TEMP_SENSOR_I2C_ADDR, pubTxBuff, sizeof(pubTxBuff));
}
```

(Drop the `<driver/i2c.h>` include entirely.)

---

### A2. `temperatureSensorInit()` does not clean up partially initialized resources on failure

**What.** [temperature_sensor.c](temperature_sensor.c#L132-L143):

```c
esp_err_t temperatureSensorInit() {
    s_pSemaphoreHandle = xSemaphoreCreateBinaryStatic(&s_sSemaphoreBuffer);
    s_configureGpio();

    if (!xTaskCreatePinnedToCore(s_tempSensorTask, "temp_sensor", 1024,
            NULL, 5, &s_pTaskHandler, 1)) {
        ESP_LOGE(TAG, "Error starting task");
        return ESP_FAIL;
    }
    return ESP_OK;
}
```

**Why.** When `xTaskCreatePinnedToCore` fails, the function returns `ESP_FAIL`
but leaves the GPIO configured and the ISR handler armed. The first edge on
`CONFIG_PIN_TEMP_ALERT` will then fire `s_tempAlertIntrEvent`, which calls
`xSemaphoreGiveFromISR` on a (statically-allocated but live) semaphore that
no task will ever take, and yields from an ISR for a non-existent consumer.
A second call to `temperatureSensorInit()` would also re-arm the ISR while
the previous one is still pending. Init must roll back on error.

**Fix.**

```c
esp_err_t temperatureSensorInit(void)
{
    esp_err_t lErr = ESP_OK;

    s_pSemaphoreHandle = xSemaphoreCreateBinaryStatic(&s_sSemaphoreBuffer);
    s_configureGpio();

    if (!xTaskCreatePinnedToCore(s_tempSensorTask, "temp_sensor", TASK_STACK_SIZE,
            NULL, TASK_PRIORITY, &s_pTaskHandler, TASK_CORE)) {
        ESP_LOGE(TAG, "Error starting task");
        lErr = ESP_FAIL;
        goto init_fail;
    }
    return ESP_OK;

init_fail:
    gpio_isr_handler_remove(CONFIG_PIN_TEMP_ALERT);
    gpio_reset_pin(CONFIG_PIN_TEMP_ALERT);
    s_pSemaphoreHandle = NULL;
    return lErr;
}
```

(`xSemaphoreCreateBinaryStatic` cannot fail at runtime when given a valid
buffer, so no semaphore-side cleanup is required beyond zeroing the handle.)

---

### A3. Missing `#include "hw_i2c.h"`

**What.** Headers list at top of [temperature_sensor.c](temperature_sensor.c#L1-L11) does not include `hw_i2c.h`.

**Why.** Direct corollary of **A1** — the file cannot use the official I2C
abstraction without including its header.

**Fix.** Add `#include "hw_i2c.h"`. (See A1.)

---

## B. FreeRTOS / ESP-IDF platform issues

### B1. ISR not placed in IRAM (`IRAM_ATTR` missing)

**What.** [temperature_sensor.c](temperature_sensor.c#L33):

```c
static void s_tempAlertIntrEvent(void *pArg) {
```

**Why.** ESP-IDF GPIO ISRs that are registered with `gpio_isr_handler_add`
without `ESP_INTR_FLAG_IRAM` *technically* tolerate flash-resident handlers,
but the project pattern (see
[`reference/door_sensor.c`](../reference/door_sensor.c#L26)) places every
ISR in IRAM so cache misses or flash-busy conditions cannot stall the
interrupt. Without `IRAM_ATTR`, the ISR can suffer cache-line-fill latency
(tens of µs) or, if `CONFIG_SPI_FLASH_AUTO_SUSPEND` is off and a flash op is
in progress, fail to execute on time.

**Fix.**

```c
static void IRAM_ATTR s_tempAlertIntrEvent(void *pArg)
```

---

### B2. Unconditional `portYIELD_FROM_ISR()` ignores `xSemaphoreGiveFromISR` return value

**What.** [temperature_sensor.c](temperature_sensor.c#L33-L38):

```c
static void s_tempAlertIntrEvent(void *pArg) {
    BaseType_t ulHigherPriorityTaskWoken = pdFALSE;
    gpio_isr_handler_remove(CONFIG_PIN_TEMP_ALERT);
    xSemaphoreGiveFromISR(s_pSemaphoreHandle, &ulHigherPriorityTaskWoken);
    portYIELD_FROM_ISR();
}
```

**Why.**

1. `portYIELD_FROM_ISR()` is invoked *every* time the ISR runs, even if the
   give failed (e.g. the binary semaphore was already given) or if no
   higher-priority task was unblocked. This forces a context switch out of
   the ISR for no reason and inflates interrupt latency.
2. The return value of `xSemaphoreGiveFromISR` is dropped — there is no way
   to detect a missed alert.
3. The local is named `ulHigherPriorityTaskWoken` (suggesting `uint32_t`)
   but the type is `BaseType_t`, which is signed; per the coding rules this
   should use the `b`/`l`/`ub` prefix matching the underlying type. The
   reference uses `ub` (`reference/door_sensor.c#L29`).

**Fix.** Mirror the reference:

```c
static void IRAM_ATTR s_tempAlertIntrEvent(void *pArg)
{
    BaseType_t ubHigherPriorityTaskWoken = pdFALSE;

    gpio_isr_handler_remove(CONFIG_PIN_TEMP_ALERT);

    BaseType_t ubRet = xSemaphoreGiveFromISR(s_pSemaphoreHandle, &ubHigherPriorityTaskWoken);
    if (pdTRUE == ubRet && pdTRUE == ubHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}
```

---

### B3. Task stack of 1024 bytes is too small

**What.** [temperature_sensor.c](temperature_sensor.c#L137-L138):

```c
if (!xTaskCreatePinnedToCore(s_tempSensorTask, "temp_sensor", 1024,
        NULL, 5, &s_pTaskHandler, 1)) {
```

**Why.** The task body calls `snprintf` into a 48-byte buffer, formats a
float, and uses `ESP_LOGI/W/E`. ESP-IDF's logging path plus the soft-float
library plus FreeRTOS's interrupt-stack accounting routinely consume
1.5–2 KB on ESP32-S3. The reference component uses 2560 bytes
(`reference/door_sensor.c#L11`) for a strictly *simpler* task and that is
the project-wide minimum. With 1024 bytes the task will overflow at the
first formatted log on a real ESP32-S3, manifesting as a memory-protection
panic or, worse, silent corruption of an adjacent task's stack.

**Fix.** Define a `TASK_STACK_SIZE` macro and use the project's minimum:

```c
#define TASK_STACK_SIZE  2560
#define TASK_PRIORITY    5
#define TASK_CORE        1
...
if (!xTaskCreatePinnedToCore(s_tempSensorTask, "temp_sensor",
        TASK_STACK_SIZE, NULL, TASK_PRIORITY, &s_pTaskHandler, TASK_CORE)) {
```

---

### B4. ISR yields/gives on a possibly-NULL semaphore during early init

**What.** Same ISR body as B2; combined with the fact that
`s_configureGpio()` arms the ISR *before* `xSemaphoreCreateBinaryStatic`
has assigned `s_pSemaphoreHandle` only matters if init order is reversed.
In the current code the order is `xSemaphoreCreateBinaryStatic()` *before*
`s_configureGpio()` ([line 133-135](temperature_sensor.c#L133-L135)), so this
specific race is avoided — **but** combined with the missing init cleanup
(A2), if the task creation fails, the ISR remains armed against a still-live
semaphore and a still-NULL task that will never call `xSemaphoreTake`. This
is documented under A2; flagged here so the reviewer can see the linkage.

**Fix.** Covered by A2.

---

## C. Concurrency problems

### C1. `s_wLastReading` / `s_isDataReady` are shared between task and caller without synchronization

**What.** Producer in [`s_tempSensorTask`](temperature_sensor.c#L107-L108):

```c
s_wLastReading = wReading;
s_isDataReady  = true;
```

Consumer in [`temperatureSensorRead`](temperature_sensor.c#L148-L160):

```c
if (!s_isDataReady) {
    return ESP_ERR_NOT_FOUND;
}
*pTemperature = s_wLastReading;
```

**Why.**

1. Neither variable is `volatile` and there is no memory barrier between the
   two stores. A reader on another core (the API can be called from any
   task) may observe `s_isDataReady == true` *before* the new
   `s_wLastReading` is visible, returning the previous reading. ESP32-S3 is
   dual-core; `volatile` alone does not give cross-core ordering, but the
   pair must at least be volatile so the compiler does not reorder or
   coalesce the stores.
2. The reader can be preempted between checking `s_isDataReady` and
   dereferencing `s_wLastReading`, which is harmless for a single 16-bit
   read on Xtensa but is undefined for the larger `bool`/`int16_t` pair if
   the producer updates them mid-read.
3. There is no way to distinguish "no reading yet" from "stale reading" —
   `s_isDataReady` is a sticky flag.

**Fix.** Use a critical section (or `taskENTER_CRITICAL` / portMUX) to make
the publish atomic, and `volatile` to forbid compiler reordering. A simpler
option is to drop the flag entirely and return the last reading
unconditionally after the first ISR-triggered cycle, guarded by a portMUX:

```c
static portMUX_TYPE s_sLock     = portMUX_INITIALIZER_UNLOCKED;
static volatile int16_t s_wLastReading = 0;
static volatile bool    s_isDataReady  = false;
...
// producer
taskENTER_CRITICAL(&s_sLock);
s_wLastReading = wReading;
s_isDataReady  = true;
taskEXIT_CRITICAL(&s_sLock);

// consumer
taskENTER_CRITICAL(&s_sLock);
bool isReady = s_isDataReady;
int16_t wValue = s_wLastReading;
taskEXIT_CRITICAL(&s_sLock);
if (!isReady) { return ESP_ERR_NOT_FOUND; }
*pTemperature = wValue;
```

---

### C2. Callback invoked from the sensor task without documenting context (race on `s_cbTempCallback`)

**What.** [temperature_sensor.c](temperature_sensor.c#L110-L112):

```c
if (NULL != s_cbTempCallback) {
    s_cbTempCallback(wReading);
}
```

and the setter:

```c
void temperatureSensorRegisterCallback(TemperatureCallback_t cbCallback)
{
    s_cbTempCallback = cbCallback;
}
```

**Why.** The setter writes a function pointer with no synchronization while
the task may be in the middle of dereferencing it. On 32-bit aligned
architectures the pointer write itself is atomic, so the worst case is
calling either the old or new callback — but if a caller passes `NULL` to
unregister, the task may still race past the `NULL` check and crash. The
header should also document that the callback runs in the sensor task
context (not in ISR context), so the user knows what is and isn't allowed
inside it.

**Fix.** Snapshot under a critical section, and document the context in the
header:

```c
TemperatureCallback_t cb;
taskENTER_CRITICAL(&s_sLock);
cb = s_cbTempCallback;
taskEXIT_CRITICAL(&s_sLock);
if (NULL != cb) {
    cb(wReading);
}
```

```c
/**
 * @brief Register a callback for new temperature readings.
 *
 * @note The callback is invoked from the temperature_sensor task context,
 *       not from ISR. It must not block on the same component's APIs.
 *
 * @param cbCallback - callback function, or NULL to unregister.
 */
void temperatureSensorRegisterCallback(TemperatureCallback_t cbCallback);
```

---

## D. Resource management issues

### D1. Memory leak: `pAlertMsg` is allocated unconditionally but freed only inside the alert branch

**What.** [temperature_sensor.c](temperature_sensor.c#L114-L122):

```c
char *pAlertMsg = (char *)malloc(48);
if (pAlertMsg != NULL) {
    snprintf(pAlertMsg, 48, "temp_alert:raw=%d,c=%.1f", wReading, result);
}

if (5000 < wReading || -1000 > wReading) {
    ESP_LOGW(TAG, "%s", pAlertMsg);
    free(pAlertMsg);
}
```

**Why.** Whenever the reading is in the normal range
(`-1000 <= wReading <= 5000`, i.e. essentially every iteration on a working
sensor) the `if` branch is skipped and `pAlertMsg` is leaked. Each ISR cycle
leaks 48 bytes; on a device that runs for days this exhausts the heap.

**Fix.** Either drop the heap allocation entirely (use a stack buffer — 48
bytes is trivial), or always free at the bottom:

```c
if (5000 < wReading || -1000 > wReading) {
    char szAlertMsg[48];
    snprintf(szAlertMsg, sizeof(szAlertMsg), "temp_alert:raw=%d,c=%.1f",
             wReading, result);
    ESP_LOGW(TAG, "%s", szAlertMsg);
}
```

(Stack allocation is the right call here: the task stack — once sized to
2560 — has plenty of room, and the buffer's lifetime is clearly the
warning emit, eliminating the leak class entirely.)

---

### D2. Use of `pAlertMsg` after `malloc` failure → NULL dereference

**What.** Same block as D1: when `malloc` returns `NULL`, `snprintf` is
skipped (good), but if the alert branch is entered, the code does:

```c
ESP_LOGW(TAG, "%s", pAlertMsg);   // pAlertMsg == NULL
free(pAlertMsg);                  // free(NULL) is OK
```

**Why.** `ESP_LOGW(TAG, "%s", NULL)` invokes printf with a NULL string
pointer. ESP-IDF's `vfprintf` implementation does not guarantee handling of
`%s` with `NULL` — on glibc/newlib it may print "(null)" but the C standard
makes it undefined behavior. On a memory-pressure event this turns a
recoverable allocation failure into a crash precisely when the system can
least afford it.

**Fix.** Eliminated by the stack-buffer fix in D1. If a heap version is
retained, guard the use:

```c
if (NULL != pAlertMsg) {
    ESP_LOGW(TAG, "%s", pAlertMsg);
}
free(pAlertMsg);
```

---

### D3. `malloc` on the hot path of an ISR-driven task

**What.** Same `malloc(48)` as D1.

**Why.** The sensor task runs once per alert; in a medical device the alert
rate could be high (debounced to ~30 ms in the code, so up to ~33 Hz of
allocations). ESP-IDF's heap allocator is not deterministic and can take
hundreds of µs under fragmentation, jittering the latency between alert
detection and `s_cbTempCallback` invocation. Stack allocation removes the
issue.

**Fix.** Replace heap with stack as shown in D1.

---

## E. Coding-convention violations

### E1. `TAG` is the wrong type, scope, and naming

**What.** [temperature_sensor.c](temperature_sensor.c#L24):

```c
char TAG[] = "temp_sensor";
```

**Why.** Three problems against
[`coding_rules`](../coding_rules/README_C_code_rules.md):

1. The rules require `static const char *TAG = "..."` for log tags.
2. The array form gives the symbol external linkage and consumes RW data
   (every other file declaring `extern char TAG[]` would link to it). It
   should be file-static.
3. Without `const`, the contents are writable, which is a tiny but real
   correctness/security smell on a medical device.

**Fix.**

```c
static const char *TAG = "temp_sensor";
```

---

### E2. `temperatureSensorInit()` declared as `(void)`, defined as `()`

**What.** Header [temperature_sensor.h](temperature_sensor.h#L15):

```c
esp_err_t temperatureSensorInit(void);
```

vs. source [temperature_sensor.c](temperature_sensor.c#L132):

```c
esp_err_t temperatureSensorInit() {
```

**Why.** Per the rules, an empty parameter list must be written `(void)`.
The K&R-style `()` declaration means "unspecified arguments" — the compiler
will not catch an accidental call site like `temperatureSensorInit(foo)`
inside this translation unit. The header/source mismatch is also stylistic
inconsistency with every other function in the file.

**Fix.**

```c
esp_err_t temperatureSensorInit(void)
{
    ...
}
```

---

### E3. Function opening brace on the same line as the declarator

**What.**
[temperature_sensor.c](temperature_sensor.c#L33):

```c
static void s_tempAlertIntrEvent(void *pArg) {
```

[temperature_sensor.c](temperature_sensor.c#L132):

```c
esp_err_t temperatureSensorInit() {
```

**Why.** The rules require function curly braces on a new line. Note the
other functions in the file (e.g. `s_configureGpio`, `s_readTemperature`,
`temperatureSensorRead`) already follow the rule — these two are
inconsistent.

**Fix.**

```c
static void IRAM_ATTR s_tempAlertIntrEvent(void *pArg)
{
    ...
}

esp_err_t temperatureSensorInit(void)
{
    ...
}
```

---

### E4. Comparisons with constant on the right-hand side

**What.** Multiple sites:

[temperature_sensor.c](temperature_sensor.c#L64): `if (lErr == ESP_OK)`
[temperature_sensor.c](temperature_sensor.c#L100): `if (lErr != ESP_OK)`
[temperature_sensor.c](temperature_sensor.c#L115): `if (pAlertMsg != NULL)`
[temperature_sensor.c](temperature_sensor.c#L150): `if (pTemperature == NULL)`

**Why.** The coding rules require constants on the **left** to prevent
accidental `=`/`==` typos. Compare with the file's own correct sites
(`if (NULL != s_cbTempCallback)`, `if (5000 < wReading)`).

**Fix.**

```c
if (ESP_OK == lErr) { ... }
if (ESP_OK != lErr) { ... }
if (NULL != pAlertMsg) { ... }
if (NULL == pTemperature) { ... }
```

---

### E5. Magic numbers without macro definitions

**What.** Multiple bare literals in [temperature_sensor.c](temperature_sensor.c):

- `1024` ([line 137](temperature_sensor.c#L137)) — task stack size.
- `5` ([line 138](temperature_sensor.c#L138)) — task priority.
- `1` ([line 138](temperature_sensor.c#L138)) — pinned core.
- `48` ([lines 114, 116](temperature_sensor.c#L114)) — alert buffer size
  (used twice; if one site is changed and not the other, buffer overflow).
- `100` (ms) ([lines 62, 76](temperature_sensor.c#L62)) — I2C timeout.
- `5000`, `-1000` ([line 119](temperature_sensor.c#L119)) — alert thresholds.
- `256.0f` ([line 105](temperature_sensor.c#L105)) — sensor LSB→°C scaling.

**Why.** The rules permit magic numbers only for protocol bytes (with a
comment) or array sizes. None of the above qualifies; each represents a
configurable platform/sensor parameter and should be a named macro.

**Fix.**

```c
#define TASK_STACK_SIZE         2560
#define TASK_PRIORITY           5
#define TASK_CORE               1
#define ALERT_MSG_LEN           48
#define I2C_TIMEOUT_MS          100
#define TEMP_ALERT_HIGH_RAW     5000
#define TEMP_ALERT_LOW_RAW      (-1000)
#define TEMP_LSB_PER_DEG_C      256.0f
```

---

### E6. Variable-naming prefix mismatch

**What.** [temperature_sensor.c](temperature_sensor.c#L34):

```c
BaseType_t ulHigherPriorityTaskWoken = pdFALSE;
```

[temperature_sensor.c](temperature_sensor.c#L60):

```c
uint8_t data[2] = {0};
```

[temperature_sensor.c](temperature_sensor.c#L65):

```c
int temperature = ((int16_t)data[0] << 8) | data[1];
```

[temperature_sensor.c](temperature_sensor.c#L104):

```c
float result = (float)wReading / 256.0f;
```

**Why.** The rules tie variable prefixes to types:

- `BaseType_t` is a signed `int32_t`-ish quantity → prefix `b`/`l`/`ub`
  (the reference uses `ub`); `ul` implies `uint32_t`.
- `uint8_t data[2]` should be `pubData` (array → pointer-style prefix)
  per the rules' clause #7.
- `int temperature` should be typed (avoid plain `int`) and prefixed —
  e.g. `int16_t wTemperature`.
- `float result` should be `fResult` per the `f` prefix.

**Fix.**

```c
BaseType_t ubHigherPriorityTaskWoken = pdFALSE;
...
uint8_t pubData[2] = {0};
...
int16_t wTemperature = (int16_t)(((uint16_t)pubData[0] << 8) | pubData[1]);
*pwTemperature = wTemperature;
...
float fResult = (float)wReading / TEMP_LSB_PER_DEG_C;
```

(Function-parameter `int16_t *pTemperature` should similarly become
`int16_t *pwTemperature` to encode the underlying type, but this is a
minor stylistic improvement.)

---

### E7. Unused / unintentionally external symbols

**What.** `TAG` (E1) without `static` is an external symbol. Also,
`s_tempAlertIntrEvent`'s `pArg` is unused.

**Why.** Unused parameters are not a rule violation (they are in the
function signature for the ISR registration contract), but emit a compiler
warning under `-Wunused-parameter`. Marking with `(void)pArg;` or
`__attribute__((unused))` keeps `-Werror` builds clean.

**Fix.**

```c
static void IRAM_ATTR s_tempAlertIntrEvent(void *pArg)
{
    (void)pArg;
    ...
}
```

(`TAG` fix already covered in E1.)

---

## F. Summary table

| ID  | Category               | Severity | One-line fix                                    |
|-----|------------------------|----------|-------------------------------------------------|
| A1  | Architecture           | High     | Switch all I2C to `i2cRead`/`i2cWrite`.         |
| A2  | Architecture           | High     | Roll back GPIO/ISR/semaphore on init failure.   |
| A3  | Architecture           | Low      | `#include "hw_i2c.h"`.                          |
| B1  | Platform               | High     | Add `IRAM_ATTR` to the ISR.                     |
| B2  | Platform               | High     | Yield only if give succeeded *and* woke a task. |
| B3  | Platform               | High     | Bump task stack to 2560.                        |
| B4  | Platform               | (linked) | Resolved by A2.                                 |
| C1  | Concurrency            | High     | `volatile` + critical section around publish.   |
| C2  | Concurrency            | Medium   | Snapshot callback under lock; document context. |
| D1  | Resource               | High     | Drop `malloc`; use stack buffer.                |
| D2  | Resource               | High     | Guard NULL or remove `malloc`.                  |
| D3  | Resource               | Medium   | Avoid heap on the alert hot path.               |
| E1  | Convention             | Low      | `static const char *TAG = "temp_sensor";`       |
| E2  | Convention             | Low      | `temperatureSensorInit(void)` everywhere.       |
| E3  | Convention             | Low      | Function brace on its own line.                 |
| E4  | Convention             | Low      | Constants on the left of `==`/`!=`.             |
| E5  | Convention             | Medium   | Replace magic numbers with `#define`s.          |
| E6  | Convention             | Low      | Fix variable prefixes to match types.           |
| E7  | Convention             | Trivial  | Suppress unused-parameter warning.              |

**Counts.** 19 distinct findings (B4 is a cross-reference, not a separate
defect): 3 architecture, 4 platform (one cross-referenced), 2 concurrency,
3 resource, 7 convention. Each of the five categories called out by
[`CHALLENGE.md`](../CHALLENGE.md) is represented.
