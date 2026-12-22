/* ============================================================================
 * main.c  --  STM32F411CEU6 + 5 x INMP441  :  clap TDOA / DOA
 *
 * Wiring (UNCHANGED):
 *   I2S1 / SPI1 : PA5 CK, PA7 SD, PA15 WS   -> left slot  = Mic 5
 *   I2S2 / SPI2 : PB10 CK, PB15 SD, PB12 WS -> left = Mic 1, right = Mic 2
 *   I2S3 / SPI3 : PB3 CK, PB5 SD, PA4 WS    -> left = Mic 3, right = Mic 4
 *
 * Processing chain:
 *   3 x circular DMA (started with one simultaneous I2SE write)
 *   -> block sequencing by DMA event counters (detects lost/torn blocks)
 *   -> 24-bit frame decode -> slot-to-mic map -> continuous 100 Hz high-pass
 *   -> 1024-sample ring buffer + sample-accurate clap detector
 *   -> freeze ring (no printing while streaming)
 *   -> onset search, impulsiveness check
 *   -> 256-sample Tukey window starting 48 samples before onset
 *   -> 5 spectra (3 FFTs), 10 x GCC-PHAT (normalised so perfect coherence = 1)
 *   -> GCC curves interpolated 4x (0.25-sample lag grid)
 *   -> SRP-PHAT: search v = cos(elev)[cos az, sin az], |v| <= 1, maximising the
 *      mean GCC of all 10 pairs at the predicted lags (joint, resolves
 *      per-pair ambiguity), runner-up check
 *   -> each pair snapped to its GCC peak within 0.75 sample of the prediction
 *   -> weighted least squares on the snapped lags, outlier removal,
 *      residual / azimuth uncertainty, triangle closure diagnostic
 *
 * Sign convention (verified):
 *   forward FFT uses exp(-j...), inverse uses exp(+j...)/N.
 *   r[tau] = IFFT{ conj(Xa) Xb } = sum_n a[n] b[n+tau]
 *   b[n] = a[n-D]  ->  peak at tau = +D.
 *   lag(a,b) > 0  <=>  mic b receives the sound LATER than mic a.
 *   Plane wave from unit direction u: t_i = t0 - p_i.u / c
 *   -> lag(a,b) = -(p_b - p_a).v * fs / c,   v = horizontal part of u.
 * ========================================================================== */

#include "main.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define PI_F ((float)M_PI)

/* ============================================================================
 * CONFIGURATION
 * ========================================================================== */

/* ---------------- Application mode ---------------------------------------- */
#define APP_CALIBRATION_MODE          0     /* 1 = centre-axis calibration run */
#define DEBUG_PRINT_CAPTURE           0     /* 1 = dump 1024-sample CSV per event */

/* ---------------- Clock tree (single source of truth) ---------------------- */
/* PLLI2S input = HSE / PLLI2S_M. I2SxCLK = HSE / M * N / R = 96 MHz.          */
#define PLLI2S_M_VALUE                25U
#define PLLI2S_N_VALUE                192U
#define PLLI2S_R_VALUE                2U

/* ---------------- Acquisition --------------------------------------------- */
#define NUM_MICS                      5U
#define NUM_PAIRS                     10U
#define NUM_STREAMS                   3U
#define NUM_SLOTS                     6U    /* I2S2 L/R, I2S3 L/R, I2S1 L/R */
#define I2S_WORDS_PER_FRAME           4U    /* L(hi,lo) R(hi,lo) halfwords */
#define HALF_FRAMES                   256U  /* frames per DMA half-buffer  */
#define DMA_HALF_SIZE                 (HALF_FRAMES * I2S_WORDS_PER_FRAME)
#define DMA_BUFFER_SIZE               (2U * DMA_HALF_SIZE)   /* 2048 halfwords */

#define HP_CUTOFF_HZ                  100.0f
#define SAMPLE_FULL_SCALE             8388607.0f
#define SAMPLE_CLIP_LEVEL             (0.98f * SAMPLE_FULL_SCALE)

/* ---------------- Capture ring -------------------------------------------- */
#define RING_LEN                      1024U                 /* power of two */
#define RING_MASK                     (RING_LEN - 1U)
#define CAPTURE_POST_SAMPLES          640U
#define CAPTURE_TRIGGER_INDEX         (RING_LEN - CAPTURE_POST_SAMPLES)  /* 384 */
#define NOISE_EST_SAMPLES             256U

/* ---------------- Clap detector (sample accurate) -------------------------- */
#define DET_ENERGY_ALPHA              (1.0f / 16.0f)    /* 1 ms energy smoother  */
#define DET_FLOOR_ALPHA               (1.0f / 8000.0f)  /* 0.5 s noise floor     */
#define DET_WARMUP_ALPHA              (1.0f / 1000.0f)
#define DET_WARMUP_SAMPLES            8000U             /* 0.5 s                 */
#define DET_FLOOR_MIN                 (500.0f * 500.0f) /* ~ INMP441 self noise  */
#define DET_FLOOR_GATE                4.0f              /* learn floor only if E < 4 x floor */
#define DET_FLOOR_SLOW_FACTOR         0.1f              /* 10x slower above gate */
#define DET_TRIGGER_RATIO             100.0f            /* +20 dB above floor    */
#define DET_MIC_MIN_ABS               50000.0f          /* ~ -44 dBFS per mic    */
#define DET_MIN_MICS                  4U
#define DET_COINCIDENCE_SAMPLES       32U               /* 2 ms >> 8.3-sample max TDOA */
#define DET_HOLDOFF_SAMPLES           4000U             /* 250 ms, > RING_LEN    */
#define DET_REARM_RATIO               4.0f
#define DET_REARM_QUIET_SAMPLES       1600U             /* 100 ms continuous quiet */

/* ---------------- Event validation ---------------------------------------- */
#define EVENT_ONSET_SEARCH_BEFORE     96U
#define EVENT_ONSET_SEARCH_AFTER      64U
#define EVENT_ONSET_PEAK_FRACTION     0.20f
#define EVENT_ONSET_NOISE_FACTOR      8.0f
#define EVENT_IMPULSE_SHORT_SAMPLES   160U              /* 10 ms */
#define EVENT_IMPULSE_LONG_SAMPLES    576U              /* 36 ms */
#define EVENT_MIN_IMPULSE_RATIO       0.45f

/* ---------------- GCC-PHAT ------------------------------------------------ */
#define GCC_FFT_SIZE                  512U
#define GCC_UPSAMPLE                  4U        /* lag resolution 0.25 sample */
#define GCC_UP_SIZE                   (GCC_FFT_SIZE * GCC_UPSAMPLE)
#define GCC_CURVE_MAX_LAG             12        /* samples kept per pair (> 7.9 + margins) */
#define GCC_CURVE_HALF                (GCC_CURVE_MAX_LAG * (int32_t)GCC_UPSAMPLE)
#define GCC_CURVE_LEN                 (2 * GCC_CURVE_HALF + 1)
#define GCC_WINDOW_SAMPLES            256U
#define GCC_PRE_ONSET_SAMPLES         48U
#define GCC_TAPER_SAMPLES             32U
/* Early (precedence) window: -1 ms .. +3 ms around the onset. A reflection
 * with >= 1 m extra path arrives >= 2.9 ms later and is mostly outside it,
 * so this window is dominated by the direct sound. Used only to choose
 * between candidate directions, never for the TDOA values themselves.      */
#define GCC_EARLY_WINDOW_SAMPLES      64U
#define GCC_EARLY_PRE_SAMPLES         16U
#define GCC_EARLY_TAPER_SAMPLES       8U
#define GCC_LOW_FREQ_HZ               300.0f
#define GCC_HIGH_FREQ_HZ              6500.0f   /* INMP441 decimator passband ~0.42 fs */
#define GCC_BIN_REL_FLOOR             1.0e-3f   /* bins 30 dB below band max excluded */
#define GCC_MIN_BINS                  32U
#define GCC_EPSILON                   1.0e-20f
#define GCC_LAG_TOLERANCE_SAMPLES     0.5f      /* see GCC_Pair() */
#define GCC_PHAT_BETA                 1.0f      /* 1 = full PHAT, <1 = partial whitening */
#define GCC_BG_GUARD_SAMPLES          2
#define GCC_MAX_PEAK_FOR_WEIGHT       0.95f

/* ---------------- SRP-PHAT direction search -------------------------------- */
/* Score(v) = mean over all pairs of the normalised GCC-PHAT at the lag that
 * direction v predicts. Individual pairs may be ambiguous; the direction is
 * where all ten agree.                                                       */
#define SRP_MAX_V                     1.05f     /* search |v| <= 1 (+5 % geometry margin) */
#define SRP_COARSE_STEP               0.025f    /* ~0.2 sample on the longest baseline */
#define SRP_FINE_STEP                 0.0025f
#define SRP_FINE_SPAN                 0.03f
#define SRP_EXCLUSION_RADIUS          0.35f     /* for the runner-up direction        */
#define SRP_MIN_SCORE                 0.12f     /* noise level: max of SRP on pure noise
                                                   ~0.07 (per-pair sigma = 1/sqrt(398 bins)
                                                   = 0.05, averaged over 10 pairs, max over
                                                   ~3500 grid points)                     */
#define SRP_NUM_CANDIDATES            3U        /* directions tested as plane waves   */
#define SRP_AMBIGUITY_RATIO           0.90f     /* rival's early score within 90 % -> ambiguous */
#define SRP_SNAP_SAMPLES              0.75f     /* pair peak must lie this close      */
#define SRP_PAIR_MIN_PEAK             0.15f     /* pair GCC at its snapped peak       */

/* ---------------- DOA refinement / acceptance ------------------------------ */
#define SOUND_SPEED_MPS               343.0f
#define DOA_INLIER_TOL_SAMPLES        1.0f
#define DOA_MIN_PAIRS                 5U
#define DOA_MIN_MICS                  4U
#define DOA_MAX_RMS_SAMPLES           0.5f
#define DOA_MAX_V_NORM                1.15f
#define DOA_MIN_V_NORM                0.25f     /* below: source within ~15 deg of axis */
#define DOA_MAX_AZ_STD_DEG            10.0f

/* ---------------- Stream calibration --------------------------------------- */
/* Constant electrical offset of each bus relative to I2S2, in samples.
 * Model: lag_measured(a,b) = lag_acoustic(a,b) + off(bus b) - off(bus a).
 * Obtain from APP_CALIBRATION_MODE = 1; leave 0.0f until measured.            */
#define CAL_OFFSET_I2S3_SAMPLES       0.0f
#define CAL_OFFSET_I2S1_SAMPLES       0.0f
#define CAL_NUM_EVENTS                8U
#define CAL_MIN_VALID_PER_PAIR        5U
#define CAL_MAX_PAIR_MAD              0.25f
#define CAL_MAX_INTRABUS_SAMPLES      0.30f

// ===== STEPPER CONTROL =====
#define STEPPER_FULL_STEPS_PER_REV    200U
#define STEPPER_MICROSTEPS            1U       // M0=M1=M2 -> GND = full step
#define STEPPER_GEAR_RATIO            1.3f

#define STEPPER_ANGLE_OFFSET_DEG      0.0f
#define STEPPER_DIR_INVERT            0
#define STEPPER_EN_ACTIVE_LOW         1
#define STEPPER_DISABLE_WHEN_IDLE     0
#define STEPPER_CONTINUOUS_ROTATION   1
#define STEPPER_ARRAY_ON_TURRET       0

#define STEPPER_MIN_MOVE_DEG          5.0f

// ---- SPEED / ACCELERATION ----
#define STEPPER_MAX_SPEED_SPS         200.0f
#define STEPPER_MIN_SPEED_SPS          30.0f
#define STEPPER_ACCEL_SPS2            100.0f

#define STEPPER_PULSE_US              5U
#define STEPPER_DIR_SETUP_US          20U

#define STEPPER_SETTLE_MS             250U
#define STEPPER_IRQ_PRIORITY          5U

#define STEPPER_STEPS_PER_TURRET_REV  ((float)STEPPER_FULL_STEPS_PER_REV * \
                                       (float)STEPPER_MICROSTEPS * \
                                       STEPPER_GEAR_RATIO)

// ===== END STEPPER CONTROL =====

_Static_assert((RING_LEN & RING_MASK) == 0U, "RING_LEN must be a power of two");
_Static_assert((GCC_FFT_SIZE & (GCC_FFT_SIZE - 1U)) == 0U, "FFT size must be 2^n");
_Static_assert(GCC_FFT_SIZE >= 2U * GCC_WINDOW_SAMPLES, "FFT must hold 2x window");
_Static_assert(GCC_PRE_ONSET_SAMPLES >= GCC_TAPER_SAMPLES + 12U, "onset inside taper");
_Static_assert(GCC_EARLY_PRE_SAMPLES >= GCC_EARLY_TAPER_SAMPLES + 8U, "early onset inside taper");
_Static_assert(DET_HOLDOFF_SAMPLES > RING_LEN, "hold-off must flush the ring");
_Static_assert(CAPTURE_TRIGGER_INDEX + EVENT_ONSET_SEARCH_AFTER
               + EVENT_IMPULSE_LONG_SAMPLES <= RING_LEN, "capture too short");

/* ============================================================================
 * MICROPHONE GEOMETRY  --  THE ONLY GEOMETRY DEFINITION
 * Regular pentagon, R = 0.08935 m, origin at centre.
 * Azimuth 0 deg = +x (towards Mic 5), counter-clockwise towards Mic 3.
 * ========================================================================== */
static const float mic_x[NUM_MICS] = { -0.07228f, -0.07228f,  0.02763f,  0.02763f, 0.08935f };
static const float mic_y[NUM_MICS] = {  0.05248f, -0.05248f,  0.08499f, -0.08499f, 0.00000f };

/* ============================================================================
 * SLOT -> MICROPHONE MAP  (fix a swapped L/R here, never in the wiring)
 * ========================================================================== */
enum { SLOT_I2S2_L = 0, SLOT_I2S2_R, SLOT_I2S3_L, SLOT_I2S3_R, SLOT_I2S1_L, SLOT_I2S1_R };
enum { BUS_I2S2 = 0, BUS_I2S3 = 1, BUS_I2S1 = 2 };

static const uint8_t mic_slot[NUM_MICS] =
{
    SLOT_I2S2_L,   /* Mic 1 */
    SLOT_I2S2_R,   /* Mic 2 */
    SLOT_I2S3_L,   /* Mic 3 */
    SLOT_I2S3_R,   /* Mic 4 */
    SLOT_I2S1_L    /* Mic 5 */
};

static const char *const bus_name[NUM_STREAMS] = { "I2S2", "I2S3", "I2S1" };

/* ============================================================================
 * TYPES
 * ========================================================================== */
typedef struct
{
    float alpha;
    float prev_in;
    float prev_out;
} HighPassFilter;

typedef enum
{
    DET_WARMUP = 0,
    DET_ARMED,
    DET_CAPTURING,
    DET_FROZEN,
    DET_HOLDOFF
} DetState;

typedef enum
{
    PAIR_SUPPORTED = 0,
    PAIR_NO_SIGNAL,
    PAIR_NO_PEAK_NEAR,
    PAIR_WEAK,
    PAIR_RANGE,
    PAIR_OUTLIER,
    PAIR_NOT_EVALUATED
} PairStatus;

typedef struct
{
    /* independent per-pair diagnostics (not used for decisions) */
    float      own_lag;    /* strongest peak inside the physical range */
    float      own_peak;
    float      z;          /* robust z-score of that peak             */
    float      sec_ratio;  /* strongest other local max / own peak    */
    /* after SRP direction search */
    float      lag;        /* calibrated lag snapped near prediction  */
    float      peak;       /* normalised GCC at that lag              */
    float      weight;
    float      residual;   /* lag - model, samples                    */
    PairStatus status;
    uint8_t    inlier;
} PairResult;

typedef struct
{
    uint8_t     solved;
    uint8_t     accepted;
    float       srp_score;
    uint32_t    winner;
    float       vx;
    float       vy;
    float       vnorm;
    float       az_deg;
    float       el_deg;
    float       rms;
    float       max_abs;
    float       az_std_deg;
    uint32_t    n_supported;
    uint32_t    n_inliers;
    uint32_t    n_mics;
    const char *verdict;
} DoaResult;

typedef struct
{
    float      vx_srp;
    float      vy_srp;
    float      score;
    float      early;      /* SRP score in the early (direct-sound) window */
    uint8_t    fit_ok;
    PairResult pr[NUM_PAIRS];
    DoaResult  d;
} DoaCandidate;

/* ============================================================================
 * PERIPHERAL HANDLES (names used by stm32f4xx_hal_msp.c / stm32f4xx_it.c)
 * ========================================================================== */
UART_HandleTypeDef huart1;

/* One-byte command from the Python GO detector.
 * 'G' means: GO was detected by the CNN on the PC.
 */
#define GO_COMMAND_BYTE            ((uint8_t)'G')

/* Blackpill onboard LED: PC13 is active-low. */
#define GO_LED_PIN                 GPIO_PIN_13
#define GO_LED_ON_STATE            GPIO_PIN_RESET
#define GO_LED_OFF_STATE           GPIO_PIN_SET
#define GO_LED_PULSE_MS            200U

/* ---------------- Pump (PA3 -> 220R -> MOSFET gate; PA3 HIGH = pump ON) ---- */
#define PUMP_PORT                  GPIOA
#define PUMP_PIN                   GPIO_PIN_3
#define PUMP_PIN_NUM               3U
#define PUMP_ON_LEVEL              GPIO_PIN_SET     /* HIGH = MOSFET on = pump on */
#define PUMP_OFF_LEVEL             GPIO_PIN_RESET

#define PUMP_SPRAY_MS 1000U
#define PUMP_MAX_PULSE_MS          2000U    /* hard safety clamp on any pulse       */
#define PUMP_MIN_INTERVAL_MS       2000U    /* min time between spray STARTS        */
#define PUMP_GO_ENABLED            1U       /* spray when GO ('G') is received      */
#define PUMP_GO_DELAY_MS           0U       /* wait after GO before spraying        */
#define PUMP_STEPPER_ENABLED       1U       /* spray when a turret move starts      */
#define PUMP_STEPPER_DELAY_MS      0U       /* wait after move start before spraying*/
#define PUMP_STEPPER_NEEDS_GO_MS   0U       /* 0 = spray on every accepted move;
                                               N = only if a GO arrived <= N ms ago */
#define PUMP_DETECTOR_BLOCK        1U       /* 1 = clap detector ignores pump noise */
#define PUMP_DETECTOR_SETTLE_MS    150U     /* extra quiet time after pump stops    */
#define PUMP_TEST_MODE             0U       /* 0 off, 1 = one pulse at boot,
                                               2 = PA3 HIGH for PUMP_TEST_HOLD_MS   */
#define PUMP_TEST_HOLD_MS          5000U
#define GO_POLL_DURING_PRINT       1U       /* poll UART for 'G' while printf runs  */

_Static_assert((PUMP_SPRAY_MS > 0U) && (PUMP_SPRAY_MS <= PUMP_MAX_PULSE_MS), "bad pump pulse");
_Static_assert(PUMP_MIN_INTERVAL_MS >= PUMP_SPRAY_MS + PUMP_GO_DELAY_MS, "interval < GO pulse");
_Static_assert(PUMP_MIN_INTERVAL_MS >= PUMP_SPRAY_MS + PUMP_STEPPER_DELAY_MS, "interval < stepper pulse");

static volatile uint8_t go_command_received = 0U;
static volatile uint8_t uart_rx_byte = 0U;
static volatile uint8_t go_led_active = 0U;
static uint32_t go_led_off_tick = 0U;
/* Pump controller state: owned ONLY by the Pump_* functions (and read by
 * Pump_BlocksDetector). Nothing else touches PA3. */
static volatile uint8_t  pump_active = 0U;
static volatile uint8_t  pump_off_event = 0U;   /* set by Pump_Stop, printed by main loop */
static uint32_t pump_off_tick = 0U;
static uint8_t  pump_pending = 0U;              /* delayed pulse waiting to start */
static uint32_t pump_pending_tick = 0U;
static uint32_t pump_pending_ms = 0U;
static uint32_t pump_last_ms = 0U;
static uint32_t pump_last_req_tick = 0U;
static uint8_t  pump_requested_once = 0U;
static uint32_t pump_stop_tick = 0U;
static uint8_t  pump_has_run = 0U;
static uint8_t  go_seen = 0U;                   /* for PUMP_STEPPER_NEEDS_GO_MS */
static uint32_t go_last_tick = 0U;
I2S_HandleTypeDef hi2s1;
I2S_HandleTypeDef hi2s2;
I2S_HandleTypeDef hi2s3;

DMA_HandleTypeDef hdma_spi1_rx;
DMA_HandleTypeDef hdma_spi2_rx;
DMA_HandleTypeDef hdma_spi3_rx;

/* ============================================================================
 * DMA BUFFERS AND STREAM SEQUENCING
 * ========================================================================== */
uint16_t mic_buffer_i2s2[DMA_BUFFER_SIZE];
uint16_t mic_buffer_i2s3[DMA_BUFFER_SIZE];
uint16_t mic_buffer_i2s1[DMA_BUFFER_SIZE];

enum { STREAM_I2S2 = 0, STREAM_I2S3 = 1, STREAM_I2S1 = 2 };

static volatile uint32_t dma_half_events[NUM_STREAMS];
static volatile uint32_t dma_error_flags = 0U;

static uint32_t blocks_processed     = 0U;
static uint32_t acq_discontinuities  = 0U;
static uint32_t acq_fatal            = 0U;   /* bit0..2 OVR, bit3 desync, bit4 DMA err */
static uint32_t acq_fatal_reported   = 0U;

#define ACQ_FATAL_OVR(s)    (1UL << (s))
#define ACQ_FATAL_DESYNC    (1UL << 3)
#define ACQ_FATAL_DMA       (1UL << 4)

/* ============================================================================
 * DERIVED GEOMETRY / RATES (computed once at start-up)
 * ========================================================================== */
static float   g_fs = 16000.0f;                 /* actual I2S frame rate */
static float   g_samples_per_m = 16000.0f / SOUND_SPEED_MPS;
static uint8_t mic_bus[NUM_MICS];
static float   mic_offset[NUM_MICS];            /* calibration, samples */
static uint8_t pair_a[NUM_PAIRS];
static uint8_t pair_b[NUM_PAIRS];
static int8_t  pair_index[NUM_MICS][NUM_MICS];
static float   pair_dist[NUM_PAIRS];
static float   pair_max_lag[NUM_PAIRS];
static float   pair_hx[NUM_PAIRS];
static float   pair_hy[NUM_PAIRS];
static float   pair_off[NUM_PAIRS];             /* offset(b) - offset(a), samples */
static uint32_t gcc_k_lo = 1U;
static uint32_t gcc_k_hi = 1U;

/* ============================================================================
 * SIGNAL STATE
 * ========================================================================== */
static HighPassFilter hp[NUM_MICS];
static uint8_t        hp_reseed = 1U;

static float    ring[NUM_MICS][RING_LEN];
static uint32_t ring_write     = 0U;
static uint32_t capture_end    = 0U;
static uint32_t capture_start  = 0U;
static uint32_t capture_clip[NUM_MICS];

static DetState det_state          = DET_WARMUP;
static uint32_t det_state_samples  = 0U;
static uint32_t det_quiet_run      = 0U;
static float    det_energy[NUM_MICS];
static float    det_floor[NUM_MICS];
static uint32_t det_last_hot[NUM_MICS];
static uint8_t  det_hot_valid[NUM_MICS];
static uint32_t det_aborted_captures = 0U;
static uint32_t event_count          = 0U;

/* ============================================================================
 * ANALYSIS BUFFERS
 * ========================================================================== */
static float      mic_spec[NUM_MICS][GCC_FFT_SIZE / 2U + 1U][2];
static float      fft_work[2U * GCC_FFT_SIZE];
static float      gcc_up[2U * GCC_UP_SIZE];               /* 16 KB, reused per pair */
static float      gcc_curve[NUM_PAIRS][GCC_CURVE_LEN];     /* lags -12..+12, 0.25 step */
static float      gcc_curve_early[NUM_PAIRS][GCC_CURVE_LEN];
static uint8_t    pair_ok_main[NUM_PAIRS];
static uint8_t    pair_ok_early[NUM_PAIRS];
static PairResult pair_res[NUM_PAIRS];
static DoaResult  doa;
static DoaCandidate doa_cand[SRP_NUM_CANDIDATES];
static uint32_t   doa_n_cand = 0U;

#if APP_CALIBRATION_MODE
static float    cal_lags[CAL_NUM_EVENTS][NUM_PAIRS];
static uint8_t  cal_valid[CAL_NUM_EVENTS][NUM_PAIRS];
static uint32_t cal_events = 0U;
#endif

// ===== STEPPER CONTROL =====
#define STEP_PIN    GPIO_PIN_0      /* PA0 */
#define DIR_PIN     GPIO_PIN_1      /* PA1 */
#define EN_PIN      GPIO_PIN_2      /* PA2 */

static volatile int32_t  stp_pos = 0;          /* absolute position, steps, + = CCW */
static volatile uint32_t stp_remaining = 0U;   /* steps left in current move        */
static volatile int32_t  stp_dir = 1;          /* +1 CCW, -1 CW                     */
static volatile uint8_t  stp_running = 0U;
static volatile uint8_t  stp_step_high = 0U;
static volatile float    stp_speed = STEPPER_MIN_SPEED_SPS;
static volatile uint32_t stp_stop_tick = 0U;
static uint8_t           stp_enabled = 0U;

static void    Stepper_Init(void);
static void    Stepper_SetEnable(uint8_t on);
static void    Stepper_StartMove(int32_t steps);
static void    Stepper_TimerISR(void);
static uint8_t Stepper_DetectorAllowed(void);
static void    Stepper_OnDoa(const DoaResult *d);
static void    Stepper_Service(void);
static float   Stepper_PositionDeg(void);
static float   Wrap360(float a);
static float   Wrap180(float a);
// ===== END STEPPER CONTROL =====

/* ============================================================================
 * PROTOTYPES
 * ========================================================================== */
void SystemClock_Config(void);
void PeriphCommonClock_Config(void);

static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_USART1_UART_Init(void);
static void UART_Command_Service(void);
static void GO_LED_Service(void);
static void    Pump_Init(void);
static void    Pump_SetOutput(uint8_t on);
static void    Pump_Begin(uint32_t duration_ms);
static uint8_t Pump_StartPulse(uint32_t duration_ms);
static uint8_t Pump_Request(uint32_t delay_ms, uint32_t duration_ms);
static void    Pump_Stop(void);
static void    Pump_Service(void);
static void    Pump_ReportService(void);
static void    Pump_OnStepperMove(void);
static uint8_t Pump_BlocksDetector(void);
static void    Pump_PrintStatus(void);
static void    Pump_BootTest(void);
static void GO_HandleCommand(void);
static void MX_I2S1_Init(void);
static void MX_I2S2_Init(void);
static void MX_I2S3_Init(void);

static int32_t MakeSample(uint16_t high, uint16_t low);
static void    HighPass_Init(HighPassFilter *f, float fc, float fs);
static void    HighPass_Seed(HighPassFilter *f, float x);
static float   HighPass_Process(HighPassFilter *f, float x);

static void VerifyI2SClocks(void);
static void InitGeometry(void);
static void StartSynchronizedStreams(void);
static void DMA_RxEventCallback(DMA_HandleTypeDef *hdma);
static void DMA_RxErrorCallback(DMA_HandleTypeDef *hdma);
static void ReadStreamCounters(uint32_t *c_min, uint32_t *c_max);
static void CheckOverrun(void);
static void Acq_Service(void);
static void Acq_ResyncAfterAnalysis(void);
static void ReportAcquisitionFaults(void);

static void ProcessBlock(const uint16_t *buf2, const uint16_t *buf3, const uint16_t *buf1);
static void Detector_EnterState(DetState s);
static void Detector_UpdateFloors(void);
static void Detector_ProcessSample(const float x[NUM_MICS], const int32_t raw[NUM_MICS]);
static void Detector_Discontinuity(void);

static float Cap(uint32_t m, uint32_t i);
static void  AnalyzeCapture(void);
static void  FFT(float *data, uint32_t n, uint8_t inverse);
static float TukeyWindow(uint32_t n, uint32_t len, uint32_t taper);
static void  ComputeSpectra(uint32_t win_start, uint32_t len, uint32_t taper);
static float GccUp(int32_t idx, float scale);
static float SelectKth(float *a, uint32_t n, uint32_t k);
static void  GCC_Pair(uint32_t p);
static float CurveAt(const float (*cv)[GCC_CURVE_LEN], uint32_t p, float lag_meas);
static float SRP_ScoreOn(const float (*cv)[GCC_CURVE_LEN], const uint8_t *ok, float vx, float vy);
static float PairLag(uint32_t a, uint32_t b);
static void  PrintTriangleClosure(void);
static uint8_t DOA_WLS(const PairResult *pr, const uint8_t *mask, float *vx, float *vy,
                       float *i11, float *i12, float *i22);
static float SRP_FindPeak(const DoaCandidate *prev, uint32_t n_prev, float *ovx, float *ovy);
static void  DOA_EvaluateCandidate(DoaCandidate *c);
static void  DOA_Solve(void);
static void  PrintResults(void);
static const char *PairStatusText(PairStatus s);

#if APP_CALIBRATION_MODE
static float SmallMedian(const float *v, uint32_t n);
static void  Calibration_AddEvent(void);
static void  Calibration_Finish(void);
#endif

#if DEBUG_PRINT_CAPTURE
static void PrintCapture(void);
#endif

/* ============================================================================
 * 24-BIT SAMPLE RECONSTRUCTION
 * DR delivers the 32-bit slot as two halfwords: high = bits 31..16,
 * low = bits 15..0 (low byte always 0 for 24-bit data). Arithmetic >> 8 gives
 * the signed 24-bit sample. Same result as the verified original; the shift is
 * now done on an unsigned value (left-shifting a negative int is UB in C).
 * ========================================================================== */
static int32_t MakeSample(uint16_t high, uint16_t low)
{
    const uint32_t word = ((uint32_t)high << 16) | (uint32_t)low;
    return ((int32_t)word) >> 8;
}

/* ============================================================================
 * FIRST-ORDER HIGH-PASS (identical on every channel -> cancels in TDOA)
 * ========================================================================== */
static void HighPass_Init(HighPassFilter *f, float fc, float fs)
{
    const float dt = 1.0f / fs;
    const float rc = 1.0f / (2.0f * PI_F * fc);

    f->alpha    = rc / (rc + dt);
    f->prev_in  = 0.0f;
    f->prev_out = 0.0f;
}

static void HighPass_Seed(HighPassFilter *f, float x)
{
    /* Start from the current input with zero output: no start-up step. */
    f->prev_in  = x;
    f->prev_out = 0.0f;
}

static float HighPass_Process(HighPassFilter *f, float x)
{
    const float y = f->alpha * (f->prev_out + x - f->prev_in);

    f->prev_in  = x;
    f->prev_out = y;
    return y;
}

/* ============================================================================
 * CLOCK VERIFICATION
 * All three I2S masters are clocked by the single PLLI2S. If their I2SPR
 * dividers are identical, their frame clocks are frequency-locked (zero
 * relative drift). The only remaining inter-bus error is a constant start
 * phase, minimised by StartSynchronizedStreams().
 * ========================================================================== */
static void VerifyI2SClocks(void)
{
    SPI_TypeDef *const spi[NUM_STREAMS] = { SPI2, SPI3, SPI1 };
    const float i2s_clk = ((float)HSE_VALUE / (float)PLLI2S_M_VALUE)
                        * (float)PLLI2S_N_VALUE / (float)PLLI2S_R_VALUE;
    uint32_t pr0 = spi[0]->I2SPR;
    uint8_t  locked = 1U;

    printf("I2S kernel clock  = %.0f Hz (PLLI2S, shared by all three)\r\n", i2s_clk);

    for (uint32_t s = 0U; s < NUM_STREAMS; s++)
    {
        const uint32_t pr   = spi[s]->I2SPR;
        const uint32_t div  = pr & SPI_I2SPR_I2SDIV;
        const uint32_t odd  = ((pr & SPI_I2SPR_ODD) != 0U) ? 1U : 0U;
        const uint32_t mck  = ((pr & SPI_I2SPR_MCKOE) != 0U) ? 1U : 0U;
        const uint32_t ch32 = ((spi[s]->I2SCFGR & SPI_I2SCFGR_CHLEN) != 0U) ? 1U : 0U;
        const float    den  = (float)((2U * div) + odd);
        float fs;

        if (mck != 0U)
        {
            fs = i2s_clk / (256.0f * den);
        }
        else
        {
            fs = i2s_clk / ((ch32 ? 64.0f : 32.0f) * den);
        }

        printf("%s: I2SDIV=%lu ODD=%lu -> Fs = %.2f Hz\r\n",
               bus_name[s], (unsigned long)div, (unsigned long)odd, fs);

        if (pr != pr0)
        {
            locked = 0U;
        }
        if (s == 0U)
        {
            g_fs = fs;
        }
    }

    printf("Frequency locked  = %s\r\n",
           locked ? "YES (identical dividers, zero drift)" : "NO  (!!! dividers differ)");
}

/* ============================================================================
 * GEOMETRY: every distance / limit / model row derived from mic_x, mic_y
 * ========================================================================== */
static void InitGeometry(void)
{
    uint32_t p = 0U;

    g_samples_per_m = g_fs / SOUND_SPEED_MPS;

    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        mic_bus[m] = (uint8_t)(mic_slot[m] / 2U);
        HighPass_Init(&hp[m], HP_CUTOFF_HZ, g_fs);
    }

#if APP_CALIBRATION_MODE
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        mic_offset[m] = 0.0f;               /* calibrate from raw lags */
    }
#else
    {
        const float bus_off[NUM_STREAMS] =
        {
            0.0f, CAL_OFFSET_I2S3_SAMPLES, CAL_OFFSET_I2S1_SAMPLES
        };
        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            mic_offset[m] = bus_off[mic_bus[m]];
        }
    }
#endif

    for (uint32_t a = 0U; a < NUM_MICS; a++)
    {
        for (uint32_t b = 0U; b < NUM_MICS; b++)
        {
            pair_index[a][b] = -1;
        }
    }

    printf("Pair  distance[m]  max|lag|[samples]\r\n");

    for (uint32_t a = 0U; a < NUM_MICS; a++)
    {
        for (uint32_t b = a + 1U; b < NUM_MICS; b++)
        {
            const float dx = mic_x[b] - mic_x[a];
            const float dy = mic_y[b] - mic_y[a];

            pair_a[p] = (uint8_t)a;
            pair_b[p] = (uint8_t)b;
            pair_index[a][b] = (int8_t)p;
            pair_index[b][a] = (int8_t)p;
            pair_dist[p]    = sqrtf(dx * dx + dy * dy);
            pair_max_lag[p] = pair_dist[p] * g_samples_per_m;
            pair_hx[p]      = -dx * g_samples_per_m;
            pair_hy[p]      = -dy * g_samples_per_m;
            pair_off[p]     = mic_offset[b] - mic_offset[a];

            printf("M%lu-M%lu   %.4f       %.2f\r\n",
                   (unsigned long)(a + 1U), (unsigned long)(b + 1U),
                   pair_dist[p], pair_max_lag[p]);
            p++;
        }
    }

    {
        float k_lo = ceilf(GCC_LOW_FREQ_HZ * (float)GCC_FFT_SIZE / g_fs);
        float k_hi = floorf(GCC_HIGH_FREQ_HZ * (float)GCC_FFT_SIZE / g_fs);

        if (k_lo < 1.0f)
        {
            k_lo = 1.0f;
        }
        if (k_hi > (float)(GCC_FFT_SIZE / 2U - 1U))
        {
            k_hi = (float)(GCC_FFT_SIZE / 2U - 1U);
        }
        gcc_k_lo = (uint32_t)k_lo;
        gcc_k_hi = (uint32_t)k_hi;
    }
}

/* ============================================================================
 * STREAM START
 * All three DMA streams are armed first, then the three I2SE bits are set in
 * three consecutive register writes with interrupts disabled. Inter-bus start
 * skew is a few bus cycles (< 0.1 us = 0.002 sample), instead of the several
 * microseconds between three sequential HAL_I2S_Receive_DMA() calls.
 * Requires __HAL_LINKDMA(hi2s, hdmarx, ...) in HAL_I2S_MspInit (already present).
 * ========================================================================== */
static void StartSynchronizedStreams(void)
{
    I2S_HandleTypeDef *const h[NUM_STREAMS] = { &hi2s2, &hi2s3, &hi2s1 };
    uint16_t *const buf[NUM_STREAMS] = { mic_buffer_i2s2, mic_buffer_i2s3, mic_buffer_i2s1 };

    for (uint32_t s = 0U; s < NUM_STREAMS; s++)
    {
        dma_half_events[s] = 0U;

        if (h[s]->hdmarx == NULL)
        {
            printf("ERROR: %s has no linked RX DMA handle\r\n", bus_name[s]);
            Error_Handler();
        }

        __HAL_I2S_DISABLE(h[s]);
        __HAL_I2S_CLEAR_OVRFLAG(h[s]);

        h[s]->hdmarx->XferHalfCpltCallback = DMA_RxEventCallback;
        h[s]->hdmarx->XferCpltCallback     = DMA_RxEventCallback;
        h[s]->hdmarx->XferErrorCallback    = DMA_RxErrorCallback;

        if (HAL_DMA_Start_IT(h[s]->hdmarx,
                             (uint32_t)&h[s]->Instance->DR,
                             (uint32_t)buf[s],
                             DMA_BUFFER_SIZE) != HAL_OK)
        {
            printf("ERROR: %s DMA start failed\r\n", bus_name[s]);
            Error_Handler();
        }

        SET_BIT(h[s]->Instance->CR2, SPI_CR2_RXDMAEN);
    }

    blocks_processed = 0U;

    __disable_irq();
    SPI2->I2SCFGR |= SPI_I2SCFGR_I2SE;
    SPI3->I2SCFGR |= SPI_I2SCFGR_I2SE;
    SPI1->I2SCFGR |= SPI_I2SCFGR_I2SE;
    __enable_irq();
}

/* Half-transfer and transfer-complete both mean "one more half-buffer done". */
static void DMA_RxEventCallback(DMA_HandleTypeDef *hdma)
{
    if (hdma == hi2s2.hdmarx)
    {
        dma_half_events[STREAM_I2S2]++;
    }
    else if (hdma == hi2s3.hdmarx)
    {
        dma_half_events[STREAM_I2S3]++;
    }
    else if (hdma == hi2s1.hdmarx)
    {
        dma_half_events[STREAM_I2S1]++;
    }
}

static void DMA_RxErrorCallback(DMA_HandleTypeDef *hdma)
{
    (void)hdma;
    dma_error_flags = 1U;
}

static void ReadStreamCounters(uint32_t *c_min, uint32_t *c_max)
{
    uint32_t c[NUM_STREAMS];

    __disable_irq();
    c[0] = dma_half_events[0];
    c[1] = dma_half_events[1];
    c[2] = dma_half_events[2];
    __enable_irq();
    __DMB();

    *c_min = c[0];
    *c_max = c[0];
    for (uint32_t s = 1U; s < NUM_STREAMS; s++)
    {
        if (c[s] < *c_min) { *c_min = c[s]; }
        if (c[s] > *c_max) { *c_max = c[s]; }
    }
}

static void CheckOverrun(void)
{
    SPI_TypeDef *const spi[NUM_STREAMS] = { SPI2, SPI3, SPI1 };

    for (uint32_t s = 0U; s < NUM_STREAMS; s++)
    {
        if ((spi[s]->SR & SPI_SR_OVR) != 0U)
        {
            acq_fatal |= ACQ_FATAL_OVR(s);   /* a frame was lost: bus slipped */
        }
    }
    if (dma_error_flags != 0U)
    {
        acq_fatal |= ACQ_FATAL_DMA;
    }
}

/* ============================================================================
 * BLOCK SEQUENCING
 * Block k lives in half (k & 1). It is safe to read while no stream has
 * completed block k+1's successor (count <= k+1). Falling behind or being
 * overtaken during processing is detected and handled as a discontinuity.
 * ========================================================================== */
static void Acq_Service(void)
{
    while (det_state != DET_FROZEN)
    {
        uint32_t c_min;
        uint32_t c_max;

        ReadStreamCounters(&c_min, &c_max);

        if ((c_max - c_min) > 1U)
        {
            acq_fatal |= ACQ_FATAL_DESYNC;
        }

        if (blocks_processed >= c_min)
        {
            break;
        }

        if ((c_min - blocks_processed) > 1U)
        {
            blocks_processed = c_min - 1U;
            acq_discontinuities++;
            Detector_Discontinuity();
        }

        {
            const uint32_t off = (blocks_processed & 1U) * DMA_HALF_SIZE;

            ProcessBlock(&mic_buffer_i2s2[off],
                         &mic_buffer_i2s3[off],
                         &mic_buffer_i2s1[off]);
        }

        ReadStreamCounters(&c_min, &c_max);
        if (c_max >= blocks_processed + 2U)
        {
            acq_discontinuities++;             /* block was overwritten while read */
            Detector_Discontinuity();
        }

        blocks_processed++;
    }

    CheckOverrun();
}

static void Acq_ResyncAfterAnalysis(void)
{
    uint32_t c_min;
    uint32_t c_max;

    ReadStreamCounters(&c_min, &c_max);
    blocks_processed = c_min;                  /* skip everything that is stale */

    hp_reseed = 1U;
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        det_energy[m] = det_floor[m];
    }
    Detector_EnterState(DET_HOLDOFF);
}

static void ReportAcquisitionFaults(void)
{
    const uint32_t fresh = acq_fatal & ~acq_fatal_reported;

    if (fresh == 0U)
    {
        return;
    }
    acq_fatal_reported |= fresh;

    printf("\r\n!!! ACQUISITION FAULT:");
    for (uint32_t s = 0U; s < NUM_STREAMS; s++)
    {
        if ((fresh & ACQ_FATAL_OVR(s)) != 0U)
        {
            printf(" %s-OVERRUN", bus_name[s]);
        }
    }
    if ((fresh & ACQ_FATAL_DESYNC) != 0U) { printf(" STREAM-DESYNC"); }
    if ((fresh & ACQ_FATAL_DMA) != 0U)    { printf(" DMA-ERROR"); }
    printf("\r\n    Inter-bus alignment is no longer guaranteed. Results suppressed.\r\n"
           "    Reset the board.\r\n");
}

/* ============================================================================
 * PER-BLOCK PROCESSING (no printing here: real-time path)
 * ========================================================================== */
static void ProcessBlock(const uint16_t *buf2, const uint16_t *buf3, const uint16_t *buf1)
{
    int32_t slot[NUM_SLOTS];
    int32_t raw[NUM_MICS];
    float   x[NUM_MICS];

    for (uint32_t f = 0U; f < HALF_FRAMES; f++)
    {
        const uint32_t b = f * I2S_WORDS_PER_FRAME;

        if (det_state == DET_FROZEN)
        {
            break;
        }

        slot[SLOT_I2S2_L] = MakeSample(buf2[b + 0U], buf2[b + 1U]);
        slot[SLOT_I2S2_R] = MakeSample(buf2[b + 2U], buf2[b + 3U]);
        slot[SLOT_I2S3_L] = MakeSample(buf3[b + 0U], buf3[b + 1U]);
        slot[SLOT_I2S3_R] = MakeSample(buf3[b + 2U], buf3[b + 3U]);
        slot[SLOT_I2S1_L] = MakeSample(buf1[b + 0U], buf1[b + 1U]);
        slot[SLOT_I2S1_R] = MakeSample(buf1[b + 2U], buf1[b + 3U]);

        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            raw[m] = slot[mic_slot[m]];
        }

        if (hp_reseed != 0U)
        {
            for (uint32_t m = 0U; m < NUM_MICS; m++)
            {
                HighPass_Seed(&hp[m], (float)raw[m]);
            }
            hp_reseed = 0U;
        }

        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            x[m] = HighPass_Process(&hp[m], (float)raw[m]);
        }

        Detector_ProcessSample(x, raw);
    }
}

/* ============================================================================
 * CLAP DETECTOR
 * Per mic: 1 ms smoothed energy E_m and a gated 0.5 s noise floor F_m.
 * A mic is "hot" when E_m > 100 F_m (+20 dB) and |x_m| > 50k (-44 dBFS).
 * Trigger when >= 4 mics were hot within the last 2 ms (coincidence).
 * Capture = 384 samples before + 640 samples after the trigger sample.
 * Re-arm only after 250 ms hold-off AND 100 ms of all-mic quiet.
 * ========================================================================== */
static void Detector_EnterState(DetState s)
{
    det_state         = s;
    det_state_samples = 0U;
    det_quiet_run     = 0U;

    if (s == DET_ARMED)
    {
        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            det_hot_valid[m] = 0U;
        }
    }
}

static void Detector_UpdateFloors(void)
{
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        float a = DET_FLOOR_ALPHA;

        if (det_energy[m] > DET_FLOOR_GATE * det_floor[m])
        {
            a *= DET_FLOOR_SLOW_FACTOR;
        }
        det_floor[m] += a * (det_energy[m] - det_floor[m]);
        if (det_floor[m] < DET_FLOOR_MIN)
        {
            det_floor[m] = DET_FLOOR_MIN;
        }
    }
}

static void Detector_ProcessSample(const float x[NUM_MICS], const int32_t raw[NUM_MICS])
{
    uint32_t n;

    if (det_state == DET_FROZEN)
    {
        return;
    }

    n = ring_write;
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        ring[m][n & RING_MASK] = x[m];
        det_energy[m] += DET_ENERGY_ALPHA * (x[m] * x[m] - det_energy[m]);
    }
    ring_write = n + 1U;
    det_state_samples++;

    switch (det_state)
    {
        case DET_WARMUP:
            for (uint32_t m = 0U; m < NUM_MICS; m++)
            {
                det_floor[m] += DET_WARMUP_ALPHA * (det_energy[m] - det_floor[m]);
                if (det_floor[m] < DET_FLOOR_MIN)
                {
                    det_floor[m] = DET_FLOOR_MIN;
                }
            }
            if (det_state_samples >= DET_WARMUP_SAMPLES)
            {
                Detector_EnterState(DET_ARMED);
            }
            break;

        case DET_ARMED:
        {
            uint32_t hot = 0U;

            Detector_UpdateFloors();

            // ===== STEPPER CONTROL =====
            if (!Stepper_DetectorAllowed())
            {
                break;                     /* motor running / settling: no trigger */
            }
            // ===== END STEPPER CONTROL =====

            for (uint32_t m = 0U; m < NUM_MICS; m++)
            {
                if ((det_energy[m] > DET_TRIGGER_RATIO * det_floor[m]) &&
                    (fabsf(x[m]) >= DET_MIC_MIN_ABS))
                {
                    det_last_hot[m]  = n;
                    det_hot_valid[m] = 1U;
                }
                if ((det_hot_valid[m] != 0U) &&
                    ((n - det_last_hot[m]) < DET_COINCIDENCE_SAMPLES))
                {
                    hot++;
                }
            }

            if (hot >= DET_MIN_MICS)
            {
                capture_end = n + CAPTURE_POST_SAMPLES;
                for (uint32_t m = 0U; m < NUM_MICS; m++)
                {
                    capture_clip[m] = 0U;
                }
                Detector_EnterState(DET_CAPTURING);
            }
            break;
        }

        case DET_CAPTURING:
            for (uint32_t m = 0U; m < NUM_MICS; m++)
            {
                if (fabsf((float)raw[m]) >= SAMPLE_CLIP_LEVEL)
                {
                    capture_clip[m]++;
                }
            }
            if (ring_write == capture_end)
            {
                capture_start = capture_end - RING_LEN;
                Detector_EnterState(DET_FROZEN);
            }
            break;

        case DET_HOLDOFF:
        {
            uint8_t quiet = 1U;

            Detector_UpdateFloors();

            for (uint32_t m = 0U; m < NUM_MICS; m++)
            {
                if (det_energy[m] > DET_REARM_RATIO * det_floor[m])
                {
                    quiet = 0U;
                }
            }
            det_quiet_run = quiet ? (det_quiet_run + 1U) : 0U;

            if ((det_state_samples >= DET_HOLDOFF_SAMPLES) &&
                (det_quiet_run >= DET_REARM_QUIET_SAMPLES))
            {
                Detector_EnterState(DET_ARMED);
            }
            break;
        }

        default:
            break;
    }
}

static void Detector_Discontinuity(void)
{
    hp_reseed = 1U;
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        det_energy[m] = det_floor[m];
    }

    if (det_state == DET_WARMUP)
    {
        Detector_EnterState(DET_WARMUP);
    }
    else
    {
        if ((det_state == DET_CAPTURING) || (det_state == DET_FROZEN))
        {
            det_aborted_captures++;
        }
        Detector_EnterState(DET_HOLDOFF);
    }
}

/* ============================================================================
 * FFT (radix-2, in place, interleaved re/im). Verified: forward exp(-j),
 * inverse exp(+j) with 1/N scaling. Unchanged.
 * ========================================================================== */
static void FFT(float *data, uint32_t n, uint8_t inverse)
{
    uint32_t j = 0U;

    for (uint32_t i = 1U; i < n; i++)
    {
        uint32_t bit = n >> 1U;

        while ((j & bit) != 0U)
        {
            j ^= bit;
            bit >>= 1U;
        }
        j ^= bit;

        if (i < j)
        {
            float t;

            t = data[2U * i];      data[2U * i]      = data[2U * j];      data[2U * j]      = t;
            t = data[2U * i + 1U]; data[2U * i + 1U] = data[2U * j + 1U]; data[2U * j + 1U] = t;
        }
    }

    for (uint32_t len = 2U; len <= n; len <<= 1U)
    {
        const float ang  = (inverse ? 2.0f : -2.0f) * PI_F / (float)len;
        const float wl_r = cosf(ang);
        const float wl_i = sinf(ang);
        const uint32_t half = len >> 1U;

        for (uint32_t i0 = 0U; i0 < n; i0 += len)
        {
            float w_r = 1.0f;
            float w_i = 0.0f;

            for (uint32_t k = 0U; k < half; k++)
            {
                const uint32_t e = 2U * (i0 + k);
                const uint32_t o = 2U * (i0 + k + half);
                const float t_r = w_r * data[o] - w_i * data[o + 1U];
                const float t_i = w_r * data[o + 1U] + w_i * data[o];
                const float nw_r = w_r * wl_r - w_i * wl_i;
                const float nw_i = w_r * wl_i + w_i * wl_r;

                data[o]      = data[e] - t_r;
                data[o + 1U] = data[e + 1U] - t_i;
                data[e]      += t_r;
                data[e + 1U] += t_i;

                w_r = nw_r;
                w_i = nw_i;
            }
        }
    }

    if (inverse)
    {
        const float scale = 1.0f / (float)n;

        for (uint32_t i = 0U; i < 2U * n; i++)
        {
            data[i] *= scale;
        }
    }
}

/* ============================================================================
 * CAPTURE ACCESS
 * ========================================================================== */
static float Cap(uint32_t m, uint32_t i)
{
    return ring[m][(capture_start + i) & RING_MASK];
}

/* Tukey window of length len with cosine tapers of 'taper' samples. The
 * onset lies in the flat part, so the direct arrival is not attenuated.   */
static float TukeyWindow(uint32_t n, uint32_t len, uint32_t taper)
{
    if (n < taper)
    {
        return 0.5f * (1.0f - cosf(PI_F * (float)n / (float)taper));
    }
    if (n >= len - taper)
    {
        const uint32_t r = len - 1U - n;
        return 0.5f * (1.0f - cosf(PI_F * (float)r / (float)taper));
    }
    return 1.0f;
}

/* ============================================================================
 * SPECTRA: two real channels per complex FFT (z = a + j b).
 *   A_k = (Z_k + conj(Z_{N-k})) / 2,   B_k = (Z_k - conj(Z_{N-k})) / (2j)
 * Identical window and indices for all mics.
 * ========================================================================== */
static void ComputeSpectra(uint32_t win_start, uint32_t len, uint32_t taper)
{
    for (uint32_t pr = 0U; pr < 3U; pr++)
    {
        const uint32_t ma = 2U * pr;
        const uint32_t mb = 2U * pr + 1U;
        const uint8_t  has_b = (mb < NUM_MICS) ? 1U : 0U;

        memset(fft_work, 0, sizeof(fft_work));

        for (uint32_t n = 0U; n < len; n++)
        {
            const float w = TukeyWindow(n, len, taper);

            fft_work[2U * n] = Cap(ma, win_start + n) * w;
            if (has_b)
            {
                fft_work[2U * n + 1U] = Cap(mb, win_start + n) * w;
            }
        }

        FFT(fft_work, GCC_FFT_SIZE, 0U);

        for (uint32_t k = 0U; k <= GCC_FFT_SIZE / 2U; k++)
        {
            const uint32_t km = (GCC_FFT_SIZE - k) & (GCC_FFT_SIZE - 1U);
            const float zr = fft_work[2U * k];
            const float zi = fft_work[2U * k + 1U];
            const float mr = fft_work[2U * km];
            const float mi = fft_work[2U * km + 1U];

            mic_spec[ma][k][0] = 0.5f * (zr + mr);
            mic_spec[ma][k][1] = 0.5f * (zi - mi);

            if (has_b)
            {
                mic_spec[mb][k][0] = 0.5f * (zi + mi);
                mic_spec[mb][k][1] = 0.5f * (mr - zr);
            }
        }
    }
}

/* Value of the up-sampled GCC (gcc_up after IFFT) at up-sampled lag index. */
static float GccUp(int32_t idx, float scale)
{
    const uint32_t i = (uint32_t)(idx + (int32_t)GCC_UP_SIZE) & (GCC_UP_SIZE - 1U);
    return gcc_up[2U * i] * scale;
}

/* Hoare quickselect, in place. Returns the k-th smallest (0-based). */
static float SelectKth(float *a, uint32_t n, uint32_t k)
{
    int32_t lo = 0;
    int32_t hi = (int32_t)n - 1;

    while (lo < hi)
    {
        const float pivot = a[(lo + hi) / 2];
        int32_t i = lo;
        int32_t j = hi;

        while (i <= j)
        {
            while (a[i] < pivot) { i++; }
            while (a[j] > pivot) { j--; }
            if (i <= j)
            {
                const float t = a[i];
                a[i] = a[j];
                a[j] = t;
                i++;
                j--;
            }
        }

        if ((int32_t)k <= j)
        {
            hi = j;
        }
        else if ((int32_t)k >= i)
        {
            lo = i;
        }
        else
        {
            return a[k];
        }
    }
    return a[k];
}

/* ============================================================================
 * GCC-PHAT FOR ONE PAIR
 *
 * Cross spectrum G = conj(A) B, PHAT-weighted, placed in a 4x zero-padded
 * IFFT (exact band-limited interpolation, 0.25-sample lag grid).
 * Normalisation: K unit-magnitude bins -> IFFT peak <= K / N_up. Scaling by
 * N_up / K makes perfect coherence = 1.0 independent of FFT size and band.
 *
 * The curve for lags -12..+12 is stored for the joint SRP search.
 * The single strongest peak inside the physical range, its robust Z-score and
 * the strongest competing local maximum are computed for DIAGNOSTICS ONLY:
 * on real recordings a pair's own strongest peak is often a reflection lobe,
 * so no decision is taken per pair here.
 *
 * Physical limit: |lag| <= d/c * fs + 0.5 sample. The 0.5 covers speed of
 * sound +-2 % (0-35 C) -> 0.16 sample on 7.9; mic placement +-2 mm -> 0.09;
 * interpolation bias ~0.05; residual calibration ~0.1.
 * ========================================================================== */
static void GCC_Pair(uint32_t p)
{
    const uint32_t a = pair_a[p];
    const uint32_t b = pair_b[p];
    PairResult *const res = &pair_res[p];
    float max_mag = 0.0f;
    float scale;
    uint32_t used = 0U;

    memset(res, 0, sizeof(*res));
    res->status = PAIR_NO_SIGNAL;
    memset(gcc_curve[p], 0, sizeof(gcc_curve[p]));
    memset(gcc_up, 0, sizeof(gcc_up));

    /* ---- 1. cross spectrum in band -------------------------------------- */
    for (uint32_t k = gcc_k_lo; k <= gcc_k_hi; k++)
    {
        const float ar = mic_spec[a][k][0];
        const float ai = mic_spec[a][k][1];
        const float br = mic_spec[b][k][0];
        const float bi = mic_spec[b][k][1];
        const float gr = ar * br + ai * bi;
        const float gi = ar * bi - ai * br;
        const float mag = sqrtf(gr * gr + gi * gi);

        gcc_up[2U * k]      = gr;
        gcc_up[2U * k + 1U] = gi;
        fft_work[k] = mag;
        if (mag > max_mag)
        {
            max_mag = mag;
        }
    }

    if (max_mag <= GCC_EPSILON)
    {
        return;
    }

    /* ---- 2. PHAT-beta weighting, noise-bin gate, Hermitian mirror ------- */
    float wsum = 0.0f;
    {
        const float gate = GCC_BIN_REL_FLOOR * max_mag;

        for (uint32_t k = gcc_k_lo; k <= gcc_k_hi; k++)
        {
            const float mag = fft_work[k];

            if ((mag > gate) && (mag > GCC_EPSILON))
            {
                const float magn = mag / max_mag;               /* 0..1, avoids overflow */
                const float den  = (GCC_PHAT_BETA >= 1.0f) ? magn : powf(magn, GCC_PHAT_BETA);
                const float gr = (gcc_up[2U * k] / max_mag) / den;
                const float gi = (gcc_up[2U * k + 1U] / max_mag) / den;

                wsum += magn / den;                             /* |weighted bin| */

                gcc_up[2U * k]                       = gr;
                gcc_up[2U * k + 1U]                  = gi;
                gcc_up[2U * (GCC_UP_SIZE - k)]       = gr;
                gcc_up[2U * (GCC_UP_SIZE - k) + 1U]  = -gi;
                used++;
            }
            else
            {
                gcc_up[2U * k]      = 0.0f;
                gcc_up[2U * k + 1U] = 0.0f;
            }
        }
    }

    if (used < GCC_MIN_BINS)
    {
        return;
    }

    /* ---- 3. up-sampled lag domain, normalised ---------------------------- */
    FFT(gcc_up, GCC_UP_SIZE, 1U);
    scale = (float)GCC_UP_SIZE / (2.0f * wsum);         /* perfect coherence = 1 */

    for (int32_t j = -GCC_CURVE_HALF; j <= GCC_CURVE_HALF; j++)
    {
        gcc_curve[p][j + GCC_CURVE_HALF] = GccUp(j, scale);
    }
    res->status = PAIR_NOT_EVALUATED;

    /* ---- 4. diagnostics: own strongest peak in the physical window ------- */
    {
        const float   up    = (float)GCC_UPSAMPLE;
        const float   limit = pair_max_lag[p] + GCC_LAG_TOLERANCE_SAMPLES;
        int32_t lo = (int32_t)ceilf((-limit + pair_off[p]) * up);
        int32_t hi = (int32_t)floorf((limit + pair_off[p]) * up);
        int32_t best;
        float   best_val;
        float   sec = 0.0f;
        uint32_t cnt = 0U;

        if (lo < -GCC_CURVE_HALF + 1) { lo = -GCC_CURVE_HALF + 1; }
        if (hi >  GCC_CURVE_HALF - 1) { hi =  GCC_CURVE_HALF - 1; }

        best = lo;
        best_val = gcc_curve[p][lo + GCC_CURVE_HALF];
        for (int32_t j = lo + 1; j <= hi; j++)
        {
            const float v = gcc_curve[p][j + GCC_CURVE_HALF];
            if (v > best_val)
            {
                best_val = v;
                best = j;
            }
        }
        res->own_peak = best_val;
        res->own_lag  = (float)best / up - pair_off[p];

        /* strongest other local maximum at least 1.5 samples away */
        for (int32_t j = lo; j <= hi; j++)
        {
            const float v = gcc_curve[p][j + GCC_CURVE_HALF];

            if ((fabsf((float)(j - best)) >= 1.5f * up) &&
                (v > gcc_curve[p][j - 1 + GCC_CURVE_HALF]) &&
                (v >= gcc_curve[p][j + 1 + GCC_CURVE_HALF]) &&
                (v > sec))
            {
                sec = v;
            }
        }
        res->sec_ratio = (best_val > 0.0f) ? (sec / best_val) : 1.0f;

        /* robust background over integer lags outside the window */
        for (int32_t lag = -(int32_t)(GCC_FFT_SIZE / 2U);
             lag < (int32_t)(GCC_FFT_SIZE / 2U);
             lag++)
        {
            if (((float)lag < -limit + pair_off[p] - (float)GCC_BG_GUARD_SAMPLES) ||
                ((float)lag >  limit + pair_off[p] + (float)GCC_BG_GUARD_SAMPLES))
            {
                fft_work[cnt++] = fabsf(GccUp(lag * (int32_t)GCC_UPSAMPLE, scale));
            }
        }
        {
            const float med   = SelectKth(fft_work, cnt, cnt / 2U);
            const float sigma = med / 0.6745f;      /* |N(0,s)| median = 0.6745 s */

            res->z = (sigma > GCC_EPSILON) ? (best_val / sigma) : 0.0f;
        }
    }
}

/* Linear interpolation on a 0.25-sample curve (measured-lag coordinates). */
static float CurveAt(const float (*cv)[GCC_CURVE_LEN], uint32_t p, float lag_meas)
{
    const float x = lag_meas * (float)GCC_UPSAMPLE + (float)GCC_CURVE_HALF;
    int32_t i;
    float f;

    if ((x < 0.0f) || (x > (float)(GCC_CURVE_LEN - 1)))
    {
        return 0.0f;
    }
    i = (int32_t)x;
    if (i >= GCC_CURVE_LEN - 1)
    {
        i = GCC_CURVE_LEN - 2;
    }
    f = x - (float)i;
    return cv[p][i] + f * (cv[p][i + 1] - cv[p][i]);
}

/* SRP-PHAT score: mean normalised GCC of all usable pairs at the lags that the
 * horizontal slowness vector v predicts (bus offsets included).            */
static float SRP_ScoreOn(const float (*cv)[GCC_CURVE_LEN], const uint8_t *ok, float vx, float vy)
{
    float s = 0.0f;
    uint32_t n = 0U;

    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        if (!ok[p])
        {
            continue;
        }
        s += CurveAt(cv, p, pair_hx[p] * vx + pair_hy[p] * vy + pair_off[p]);
        n++;
    }
    return (n > 0U) ? (s / (float)n) : 0.0f;
}

/* Signed calibrated lag between any two mics. */
static float PairLag(uint32_t a, uint32_t b)
{
    const uint32_t p = (uint32_t)pair_index[a][b];

    return (a < b) ? pair_res[p].lag : -pair_res[p].lag;
}

/* ============================================================================
 * TRIANGLE CLOSURE (diagnostic only) over triangles whose three pairs are
 * inliers of the final solution. Constant bus offsets and wrong mic labels
 * cancel in closure.
 * ========================================================================== */
static void PrintTriangleClosure(void)
{
    uint32_t n = 0U;
    float sum2 = 0.0f;
    float worst = 0.0f;

    for (uint32_t a = 0U; a < NUM_MICS; a++)
    {
        for (uint32_t b = a + 1U; b < NUM_MICS; b++)
        {
            for (uint32_t c = b + 1U; c < NUM_MICS; c++)
            {
                if (!pair_res[pair_index[a][b]].inlier ||
                    !pair_res[pair_index[b][c]].inlier ||
                    !pair_res[pair_index[a][c]].inlier)
                {
                    continue;
                }
                {
                    const float e = PairLag(a, b) + PairLag(b, c) - PairLag(a, c);

                    sum2 += e * e;
                    if (fabsf(e) > worst)
                    {
                        worst = fabsf(e);
                    }
                    n++;
                }
            }
        }
    }

    if (n == 0U)
    {
        printf("Triangle closure : no triangle of inlier pairs\r\n");
    }
    else
    {
        printf("Triangle closure : %lu triangles, RMS %.3f, worst %.3f samples\r\n",
               (unsigned long)n, sqrtf(sum2 / (float)n), worst);
    }
}

/* ============================================================================
 * DOA
 * Model (linear in v):  lag_p = h_p . v,  h_p = -(p_b - p_a) * fs / c,
 *                       v = cos(elev) [cos(az), sin(az)],  |v| <= 1.
 * 1. SRP-PHAT: coarse grid over the disc |v| <= 1.05 (step 0.025), then fine
 *    grid (step 0.0025). Joint search: a pair whose strongest peak is a
 *    reflection lobe still contributes its true-path lobe here.
 * 2. Runner-up: best score outside a 0.35 radius around the solution.
 * 3. Each pair is snapped to the GCC local maximum within 0.75 sample of the
 *    SRP prediction (parabolic refinement on the 0.25 grid).
 * 4. Weighted LS on supported pairs; pairs with |residual| > 1 sample are
 *    removed one at a time (worst first) and the fit is repeated.
 * 5. RMS = sqrt(sum w r^2 / sum w) over the final inliers of THIS solution.
 * ========================================================================== */
static uint8_t DOA_WLS(const PairResult *pr, const uint8_t *mask, float *vx, float *vy,
                       float *i11, float *i12, float *i22)
{
    float a11 = 0.0f, a12 = 0.0f, a22 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    float det;

    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        if (mask[p] == 0U)
        {
            continue;
        }
        {
            const float w = pr[p].weight;
            const float hx = pair_hx[p];
            const float hy = pair_hy[p];
            const float y = pr[p].lag;

            a11 += w * hx * hx;
            a12 += w * hx * hy;
            a22 += w * hy * hy;
            b1  += w * hx * y;
            b2  += w * hy * y;
        }
    }

    det = a11 * a22 - a12 * a12;
    if (det <= 1.0e-6f * (a11 + a22) * (a11 + a22))
    {
        return 0U;
    }

    *i11 =  a22 / det;
    *i12 = -a12 / det;
    *i22 =  a11 / det;
    *vx = (*i11) * b1 + (*i12) * b2;
    *vy = (*i12) * b1 + (*i22) * b2;
    return 1U;
}

/* Best SRP point on the coarse grid that is at least SRP_EXCLUSION_RADIUS
 * away from every earlier candidate, then refined on the fine grid.        */
static float SRP_FindPeak(const DoaCandidate *prev, uint32_t n_prev, float *ovx, float *ovy)
{
    const int32_t nc = (int32_t)(SRP_MAX_V / SRP_COARSE_STEP);
    const int32_t nf = (int32_t)(SRP_FINE_SPAN / SRP_FINE_STEP);
    const float   r2 = SRP_EXCLUSION_RADIUS * SRP_EXCLUSION_RADIUS;
    float best = -1.0e30f;
    float bvx = 0.0f;
    float bvy = 0.0f;

    for (int32_t iy = -nc; iy <= nc; iy++)
    {
        for (int32_t ix = -nc; ix <= nc; ix++)
        {
            const float tx = (float)ix * SRP_COARSE_STEP;
            const float ty = (float)iy * SRP_COARSE_STEP;
            uint8_t excluded = 0U;

            if ((tx * tx + ty * ty) > (SRP_MAX_V * SRP_MAX_V))
            {
                continue;
            }
            for (uint32_t c = 0U; c < n_prev; c++)
            {
                const float dx = tx - prev[c].vx_srp;
                const float dy = ty - prev[c].vy_srp;
                if ((dx * dx + dy * dy) < r2)
                {
                    excluded = 1U;
                }
            }
            if (excluded)
            {
                continue;
            }
            {
                const float sc = SRP_ScoreOn(gcc_curve, pair_ok_main, tx, ty);
                if (sc > best)
                {
                    best = sc;
                    bvx = tx;
                    bvy = ty;
                }
            }
        }
    }

    {
        const float cx = bvx;
        const float cy = bvy;

        for (int32_t iy = -nf; iy <= nf; iy++)
        {
            for (int32_t ix = -nf; ix <= nf; ix++)
            {
                const float tx = cx + (float)ix * SRP_FINE_STEP;
                const float ty = cy + (float)iy * SRP_FINE_STEP;

                if ((tx * tx + ty * ty) > (SRP_MAX_V * SRP_MAX_V))
                {
                    continue;
                }
                {
                    const float sc = SRP_ScoreOn(gcc_curve, pair_ok_main, tx, ty);
                    if (sc > best)
                    {
                        best = sc;
                        bvx = tx;
                        bvy = ty;
                    }
                }
            }
        }
    }

    *ovx = bvx;
    *ovy = bvy;
    return best;
}

/* Snap every pair near the candidate's predicted lags, then weighted LS with
 * worst-first outlier removal. Fills c->pr and c->d. Does not decide on
 * score/ambiguity (done across candidates in DOA_Solve).                    */
static void DOA_EvaluateCandidate(DoaCandidate *c)
{
    PairResult *const pr = c->pr;
    DoaResult  *const d  = &c->d;
    uint8_t  mask[NUM_PAIRS];
    uint32_t n_sup = 0U;
    float    vx = 0.0f, vy = 0.0f, i11 = 0.0f, i12 = 0.0f, i22 = 0.0f;

    memcpy(pr, pair_res, sizeof(pair_res));        /* GCC results + diagnostics */
    memset(d, 0, sizeof(*d));
    d->srp_score = c->score;
    d->verdict = "not solved";

    /* ---- snap ------------------------------------------------------------- */
    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        PairResult *const r = &pr[p];
        const float up = (float)GCC_UPSAMPLE;
        const float pred = pair_hx[p] * c->vx_srp + pair_hy[p] * c->vy_srp + pair_off[p];
        const float x0 = pred * up;
        int32_t lo = (int32_t)ceilf(x0 - SRP_SNAP_SAMPLES * up);
        int32_t hi = (int32_t)floorf(x0 + SRP_SNAP_SAMPLES * up);
        int32_t jb = 0;
        float   vb = -1.0e30f;
        uint8_t found = 0U;

        r->inlier = 0U;
        r->residual = 0.0f;
        r->weight = 0.0f;
        r->peak = 0.0f;

        if (r->status == PAIR_NO_SIGNAL)
        {
            continue;
        }

        if (lo < -GCC_CURVE_HALF + 1) { lo = -GCC_CURVE_HALF + 1; }
        if (hi >  GCC_CURVE_HALF - 1) { hi =  GCC_CURVE_HALF - 1; }

        for (int32_t j = lo; j <= hi; j++)
        {
            const float v = gcc_curve[p][j + GCC_CURVE_HALF];

            if ((v >= gcc_curve[p][j - 1 + GCC_CURVE_HALF]) &&
                (v >= gcc_curve[p][j + 1 + GCC_CURVE_HALF]) &&
                (v > vb))
            {
                vb = v;
                jb = j;
                found = 1U;
            }
        }

        if (!found)
        {
            r->status = PAIR_NO_PEAK_NEAR;
            r->lag = pred - pair_off[p];
            continue;
        }

        {
            const float y1 = gcc_curve[p][jb - 1 + GCC_CURVE_HALF];
            const float y2 = vb;
            const float y3 = gcc_curve[p][jb + 1 + GCC_CURVE_HALF];
            const float den = y1 - 2.0f * y2 + y3;
            float delta = 0.0f;

            if (den < -GCC_EPSILON)
            {
                delta = 0.5f * (y1 - y3) / den;
                if (delta > 0.5f)  { delta = 0.5f; }
                if (delta < -0.5f) { delta = -0.5f; }
            }
            r->lag  = ((float)jb + delta) / up - pair_off[p];
            r->peak = vb;
        }

        if (r->peak < SRP_PAIR_MIN_PEAK)
        {
            r->status = PAIR_WEAK;
        }
        else if (fabsf(r->lag) > pair_max_lag[p] + GCC_LAG_TOLERANCE_SAMPLES)
        {
            r->status = PAIR_RANGE;
        }
        else
        {
            const float rho = (r->peak < GCC_MAX_PEAK_FOR_WEIGHT)
                            ? r->peak : GCC_MAX_PEAK_FOR_WEIGHT;

            r->weight = (rho * rho) / (1.0f - rho * rho);   /* ~ 1 / var(tau) */
            r->status = PAIR_SUPPORTED;
            n_sup++;
        }
    }
    d->n_supported = n_sup;
    d->vx = c->vx_srp;
    d->vy = c->vy_srp;
    d->vnorm = sqrtf(d->vx * d->vx + d->vy * d->vy);

    if (n_sup < DOA_MIN_PAIRS)
    {
        d->verdict = "fewer than 5 pairs support this direction";
        return;
    }

    /* ---- weighted LS, worst-first outlier removal ------------------------ */
    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        mask[p] = (pr[p].status == PAIR_SUPPORTED) ? 1U : 0U;
    }

    for (;;)
    {
        uint32_t worst_p = NUM_PAIRS;
        float    worst_r = 0.0f;
        uint32_t count = 0U;

        if (DOA_WLS(pr, mask, &vx, &vy, &i11, &i12, &i22) == 0U)
        {
            d->verdict = "pair geometry degenerate";
            return;
        }

        for (uint32_t p = 0U; p < NUM_PAIRS; p++)
        {
            if (mask[p] == 0U)
            {
                continue;
            }
            count++;
            {
                const float r = pr[p].lag - (pair_hx[p] * vx + pair_hy[p] * vy);
                if (fabsf(r) > worst_r)
                {
                    worst_r = fabsf(r);
                    worst_p = p;
                }
            }
        }

        if ((worst_r <= DOA_INLIER_TOL_SAMPLES) || (count <= DOA_MIN_PAIRS))
        {
            break;
        }
        mask[worst_p] = 0U;
        pr[worst_p].status = PAIR_OUTLIER;
    }

    /* ---- statistics -------------------------------------------------------- */
    {
        float    sw = 0.0f, swr2 = 0.0f, max_abs = 0.0f;
        uint32_t n_in = 0U;
        uint8_t  mic_used[NUM_MICS] = { 0U, 0U, 0U, 0U, 0U };

        for (uint32_t p = 0U; p < NUM_PAIRS; p++)
        {
            if ((pr[p].status != PAIR_SUPPORTED) && (pr[p].status != PAIR_OUTLIER))
            {
                continue;
            }
            pr[p].residual = pr[p].lag - (pair_hx[p] * vx + pair_hy[p] * vy);
            pr[p].inlier = mask[p];

            if (mask[p] != 0U)
            {
                const float r = pr[p].residual;

                sw   += pr[p].weight;
                swr2 += pr[p].weight * r * r;
                if (fabsf(r) > max_abs)
                {
                    max_abs = fabsf(r);
                }
                mic_used[pair_a[p]] = 1U;
                mic_used[pair_b[p]] = 1U;
                n_in++;
            }
        }

        d->solved    = 1U;
        d->vx        = vx;
        d->vy        = vy;
        d->vnorm     = sqrtf(vx * vx + vy * vy);
        d->az_deg    = atan2f(vy, vx) * 180.0f / PI_F;
        if (d->az_deg < 0.0f)
        {
            d->az_deg += 360.0f;
        }
        d->el_deg    = acosf((d->vnorm < 1.0f) ? d->vnorm : 1.0f) * 180.0f / PI_F;
        d->rms       = (sw > 0.0f) ? sqrtf(swr2 / sw) : 999.0f;
        d->max_abs   = max_abs;
        d->n_inliers = n_in;
        d->n_mics    = 0U;
        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            d->n_mics += mic_used[m];
        }

        if ((n_in > 2U) && (d->vnorm > 1.0e-3f))
        {
            const float sigma2 = swr2 / (float)(n_in - 2U);
            const float tx = -vy / d->vnorm;
            const float ty =  vx / d->vnorm;
            const float var_t = sigma2 * (tx * tx * i11 + 2.0f * tx * ty * i12 + ty * ty * i22);

            d->az_std_deg = sqrtf((var_t > 0.0f) ? var_t : 0.0f) / d->vnorm * 180.0f / PI_F;
        }
        else
        {
            d->az_std_deg = 999.0f;
        }
    }

    /* ---- is this a physically valid plane-wave fit? ----------------------- */
    if (d->n_inliers < DOA_MIN_PAIRS)
    {
        d->verdict = "fewer than 5 consistent pairs";
    }
    else if (d->n_mics < DOA_MIN_MICS)
    {
        d->verdict = "inliers cover fewer than 4 mics";
    }
    else if (d->vnorm > DOA_MAX_V_NORM)
    {
        d->verdict = "|v| > 1 (TDOAs too large for this geometry)";
    }
    else if (d->rms > DOA_MAX_RMS_SAMPLES)
    {
        d->verdict = "model residual too large";
    }
    else
    {
        c->fit_ok = 1U;
        d->verdict = "consistent plane wave";
    }
}

/* ============================================================================
 * DOA DECISION
 * 1. SRP on the main window proposes up to 3 well-separated directions.
 * 2. Each is tested as a plane wave (snap + WLS): >= 5 consistent pairs over
 *    >= 4 mics, RMS <= 0.5 sample, |v| <= 1.15.
 * 3. A reflection is ALSO a consistent plane wave, so consistency cannot pick
 *    the direct path. Precedence does: the direct sound arrives first. The
 *    valid candidate with the highest SRP score in the early window
 *    (-1..+3 ms around onset) wins.
 * 4. Ambiguous if another valid candidate reaches >= 90 % of that early score.
 * ========================================================================== */
static void DOA_Solve(void)
{
    int32_t win = -1;

    memset(&doa, 0, sizeof(doa));
    doa.verdict = "not solved";

    for (uint32_t k = 0U; k < SRP_NUM_CANDIDATES; k++)
    {
        DoaCandidate *const c = &doa_cand[k];

        memset(c, 0, sizeof(*c));
        c->score = SRP_FindPeak(doa_cand, k, &c->vx_srp, &c->vy_srp);
        DOA_EvaluateCandidate(c);
        c->early = SRP_ScoreOn(gcc_curve_early, pair_ok_early,
                               c->d.solved ? c->d.vx : c->vx_srp,
                               c->d.solved ? c->d.vy : c->vy_srp);
    }
    doa_n_cand = SRP_NUM_CANDIDATES;

    for (uint32_t k = 0U; k < doa_n_cand; k++)
    {
        if (doa_cand[k].fit_ok &&
            ((win < 0) || (doa_cand[k].early > doa_cand[win].early)))
        {
            win = (int32_t)k;
        }
    }

    if (win < 0)
    {
        memcpy(pair_res, doa_cand[0].pr, sizeof(pair_res));
        doa = doa_cand[0].d;
        doa.solved = 0U;
        doa.verdict = "REJECTED: no candidate direction is a consistent plane wave";
        return;
    }

    memcpy(pair_res, doa_cand[win].pr, sizeof(pair_res));
    doa = doa_cand[win].d;
    doa.winner = (uint32_t)win;

    for (uint32_t k = 0U; k < doa_n_cand; k++)
    {
        if (((int32_t)k != win) && doa_cand[k].fit_ok &&
            (doa_cand[k].early >= SRP_AMBIGUITY_RATIO * doa_cand[win].early))
        {
            doa.verdict = "REJECTED: two directions arrive equally early (ambiguous)";
            return;
        }
    }

    if (doa.srp_score < SRP_MIN_SCORE)
    {
        doa.verdict = "REJECTED: SRP score at noise level";
    }
    else if (doa.vnorm < DOA_MIN_V_NORM)
    {
        doa.verdict = "NO AZIMUTH: source within ~15 deg of array axis";
    }
    else if (doa.az_std_deg > DOA_MAX_AZ_STD_DEG)
    {
        doa.verdict = "REJECTED: azimuth uncertainty too large";
    }
    else
    {
        doa.accepted = 1U;
        doa.verdict  = "ACCEPTED";
    }
}

static const char *PairStatusText(PairStatus s)
{
    switch (s)
    {
        case PAIR_SUPPORTED:     return "used";
        case PAIR_NO_SIGNAL:     return "no-signal";
        case PAIR_NO_PEAK_NEAR:  return "no-peak-near";
        case PAIR_WEAK:          return "weak";
        case PAIR_RANGE:         return "lag>physical";
        case PAIR_OUTLIER:       return "OUTLIER";
        case PAIR_NOT_EVALUATED: return "-";
        default:                 return "?";
    }
}

static void PrintResults(void)
{
    printf("\r\n       | own strongest peak (diag) | at SRP direction\r\n");
    printf("Pair   max  | lag     peak   Z    sec  | lag     peak   status        res\r\n");

    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        const PairResult *r = &pair_res[p];

        printf("M%u-M%u %4.2f | %+6.2f  %5.3f %5.1f  %4.2f | %+6.3f  %5.3f  %-12s ",
               (unsigned)(pair_a[p] + 1U), (unsigned)(pair_b[p] + 1U),
               pair_max_lag[p], r->own_lag, r->own_peak, r->z, r->sec_ratio,
               r->lag, r->peak, PairStatusText(r->status));

        if (doa.solved && ((r->status == PAIR_SUPPORTED) || (r->status == PAIR_OUTLIER)))
        {
            printf("%+6.3f\r\n", r->residual);
        }
        else
        {
            printf("   -\r\n");
        }
    }

    PrintTriangleClosure();

    printf("\r\n---------------- DOA ----------------\r\n");
    printf("Candidates (SRP proposes, plane-wave fit decides):\r\n");
    for (uint32_t k = 0U; k < doa_n_cand; k++)
    {
        const DoaCandidate *c = &doa_cand[k];
        const float az = atan2f(c->vy_srp, c->vx_srp) * 180.0f / PI_F;

        printf("  #%lu az %5.1f |v| %.2f score %.3f early %.3f  inliers %lu  rms %.3f  %s\r\n",
               (unsigned long)(k + 1U), (az < 0.0f) ? az + 360.0f : az,
               sqrtf(c->vx_srp * c->vx_srp + c->vy_srp * c->vy_srp), c->score, c->early,
               (unsigned long)c->d.n_inliers, c->d.rms, c->d.verdict);
    }
    printf("SRP score        : %.3f (min %.2f)\r\n", doa.srp_score, SRP_MIN_SCORE);
    printf("Supporting pairs : %lu\r\n", (unsigned long)doa.n_supported);

    if (doa.solved)
    {
        printf("Inliers          : %lu pairs, %lu mics\r\n",
               (unsigned long)doa.n_inliers, (unsigned long)doa.n_mics);
        printf("Azimuth          : %.1f deg  (+- %.1f deg 1-sigma)\r\n",
               doa.az_deg, doa.az_std_deg);
        printf("|v| / elevation  : %.2f  /  %.0f deg from array plane\r\n",
               doa.vnorm, doa.el_deg);
        printf("Residual         : RMS %.3f, max %.3f samples (inliers)\r\n",
               doa.rms, doa.max_abs);
    }
    printf("Result           : %s\r\n", doa.verdict);
    printf("-------------------------------------\r\n");
}

/* ============================================================================
 * EVENT ANALYSIS (runs with the ring frozen; printing is allowed here)
 * ========================================================================== */
static void AnalyzeCapture(void)
{
    float    noise_rms[NUM_MICS];
    float    peak[NUM_MICS];
    uint32_t onset_m[NUM_MICS];
    uint32_t n_onsets = 0U;
    uint32_t onset;
    uint32_t win_start;
    const uint32_t s0 = CAPTURE_TRIGGER_INDEX - EVENT_ONSET_SEARCH_BEFORE;
    const uint32_t s1 = CAPTURE_TRIGGER_INDEX + EVENT_ONSET_SEARCH_AFTER;

    event_count++;
    printf("\r\n============================================================\r\n");
    printf("EVENT %lu   (stream discontinuities so far: %lu, aborted: %lu)\r\n",
           (unsigned long)event_count, (unsigned long)acq_discontinuities,
           (unsigned long)det_aborted_captures);
    printf("============================================================\r\n");

    /* ---- 1. noise, peak, onset per mic ----------------------------------- */
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        float s2 = 0.0f;
        float thr;

        for (uint32_t i = 0U; i < NOISE_EST_SAMPLES; i++)
        {
            const float v = Cap(m, i);
            s2 += v * v;
        }
        noise_rms[m] = sqrtf(s2 / (float)NOISE_EST_SAMPLES);

        peak[m] = 0.0f;
        for (uint32_t i = s0; i < CAPTURE_TRIGGER_INDEX + 256U; i++)
        {
            const float v = fabsf(Cap(m, i));
            if (v > peak[m])
            {
                peak[m] = v;
            }
        }

        thr = EVENT_ONSET_PEAK_FRACTION * peak[m];
        if (thr < EVENT_ONSET_NOISE_FACTOR * noise_rms[m])
        {
            thr = EVENT_ONSET_NOISE_FACTOR * noise_rms[m];
        }

        onset_m[m] = UINT32_MAX;
        for (uint32_t i = s0; i <= s1; i++)
        {
            if (fabsf(Cap(m, i)) >= thr)
            {
                onset_m[m] = i;
                break;
            }
        }
    }

    printf("Mic  peak[dBFS]  noise[dBFS]  onset  clipped\r\n");
    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        printf("M%lu   %6.1f      %6.1f      ",
               (unsigned long)(m + 1U),
               20.0f * log10f((peak[m] + 1.0f) / SAMPLE_FULL_SCALE),
               20.0f * log10f((noise_rms[m] + 1.0f) / SAMPLE_FULL_SCALE));
        if (onset_m[m] == UINT32_MAX)
        {
            printf("  -    ");
        }
        else
        {
            printf("%4lu   ", (unsigned long)onset_m[m]);
        }
        printf("%lu\r\n", (unsigned long)capture_clip[m]);

        if ((onset_m[m] != UINT32_MAX) && (onset_m[m] > s0))
        {
            n_onsets++;
        }
    }

    /* Event onset = second-earliest clean mic onset (robust to one noisy mic). */
    {
        uint32_t first = UINT32_MAX;
        uint32_t second = UINT32_MAX;

        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            const uint32_t o = onset_m[m];

            if ((o == UINT32_MAX) || (o <= s0))
            {
                continue;                     /* no onset, or sound already present */
            }
            if (o < first)
            {
                second = first;
                first = o;
            }
            else if (o < second)
            {
                second = o;
            }
        }

        if ((n_onsets < 2U) || (second == UINT32_MAX))
        {
            printf("REJECTED: no clean onset (sound already present before trigger)\r\n");
            return;
        }
        onset = second;
    }

    /* ---- 2. impulsiveness: energy in first 10 ms / first 36 ms ----------- */
    {
        float e_short = 0.0f;
        float e_long = 0.0f;
        float ratio;

        for (uint32_t m = 0U; m < NUM_MICS; m++)
        {
            const float norm = (peak[m] > 1.0f) ? (1.0f / (peak[m] * peak[m])) : 0.0f;

            for (uint32_t i = 0U; i < EVENT_IMPULSE_LONG_SAMPLES; i++)
            {
                const float v = Cap(m, onset + i);
                const float e = v * v * norm;

                e_long += e;
                if (i < EVENT_IMPULSE_SHORT_SAMPLES)
                {
                    e_short += e;
                }
            }
        }
        ratio = (e_long > 0.0f) ? (e_short / e_long) : 0.0f;

        printf("Onset sample     : %lu   impulsiveness %.2f (min %.2f)\r\n",
               (unsigned long)onset, ratio, EVENT_MIN_IMPULSE_RATIO);

        if (ratio < EVENT_MIN_IMPULSE_RATIO)
        {
            printf("REJECTED: not an impulsive event\r\n");
            return;
        }
    }

    /* ---- 3. GCC-PHAT on a direct-path-dominated window ------------------- */
    win_start = onset - GCC_PRE_ONSET_SAMPLES;
    printf("GCC window       : %lu..%lu (%u samples, FFT %u, %.0f-%.0f Hz)\r\n",
           (unsigned long)win_start,
           (unsigned long)(win_start + GCC_WINDOW_SAMPLES - 1U),
           (unsigned)GCC_WINDOW_SAMPLES, (unsigned)GCC_FFT_SIZE,
           GCC_LOW_FREQ_HZ, GCC_HIGH_FREQ_HZ);

    /* early (direct-sound) window first; its curves are kept separately */
    ComputeSpectra(onset - GCC_EARLY_PRE_SAMPLES, GCC_EARLY_WINDOW_SAMPLES, GCC_EARLY_TAPER_SAMPLES);
    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        GCC_Pair(p);
        pair_ok_early[p] = (pair_res[p].status != PAIR_NO_SIGNAL) ? 1U : 0U;
    }
    memcpy(gcc_curve_early, gcc_curve, sizeof(gcc_curve));

    /* main window: TDOA values and candidate directions */
    ComputeSpectra(win_start, GCC_WINDOW_SAMPLES, GCC_TAPER_SAMPLES);
    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        GCC_Pair(p);
        pair_ok_main[p] = (pair_res[p].status != PAIR_NO_SIGNAL) ? 1U : 0U;
    }

    /* ---- 4. DOA (also run in calibration mode for information) ----------- */
    DOA_Solve();
    PrintResults();

    // ===== STEPPER CONTROL =====
#if !APP_CALIBRATION_MODE
    Stepper_OnDoa(&doa);           /* final DOA (doa.az_deg) -> turret */
#endif
    // ===== END STEPPER CONTROL =====

#if APP_CALIBRATION_MODE
    Calibration_AddEvent();
#endif

#if DEBUG_PRINT_CAPTURE
    PrintCapture();
#endif
}

/* ============================================================================
 * CALIBRATION (APP_CALIBRATION_MODE = 1)
 * Source on the array axis (above the centre) -> true TDOA = 0 for all pairs.
 * Then lag_measured(a,b) = off(bus b) - off(bus a). Over CAL_NUM_EVENTS claps:
 * per-pair median (robust), MAD check, then least squares for the two unknown
 * bus offsets (I2S3, I2S1 relative to I2S2) using cross-bus pairs only.
 * Intra-bus pairs (M1-M2, M3-M4) have no electrical offset by construction
 * (same WS frame) and are used as a placement check.
 * ========================================================================== */
#if APP_CALIBRATION_MODE
static float SmallMedian(const float *v, uint32_t n)
{
    float t[CAL_NUM_EVENTS];

    for (uint32_t i = 0U; i < n; i++)
    {
        float x = v[i];
        int32_t j = (int32_t)i - 1;

        while ((j >= 0) && (t[j] > x))
        {
            t[j + 1] = t[j];
            j--;
        }
        t[j + 1] = x;
    }
    return ((n & 1U) != 0U) ? t[n / 2U] : 0.5f * (t[n / 2U - 1U] + t[n / 2U]);
}

static void Calibration_AddEvent(void)
{
    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        cal_lags[cal_events][p]  = pair_res[p].lag;
        cal_valid[cal_events][p] = ((pair_res[p].status == PAIR_SUPPORTED) && pair_res[p].inlier) ? 1U : 0U;
    }
    cal_events++;

    printf("CALIBRATION: event %lu / %lu stored\r\n",
           (unsigned long)cal_events, (unsigned long)CAL_NUM_EVENTS);

    if (cal_events >= CAL_NUM_EVENTS)
    {
        Calibration_Finish();
        cal_events = 0U;
    }
}

static void Calibration_Finish(void)
{
    float    med[NUM_PAIRS];
    float    mad[NUM_PAIRS];
    uint32_t cnt[NUM_PAIRS];
    float    n11 = 0.0f, n12 = 0.0f, n22 = 0.0f, r1 = 0.0f, r2 = 0.0f;
    uint32_t rows = 0U;
    uint8_t  placement_ok = 1U;

    printf("\r\n================ CALIBRATION RESULT ================\r\n");
    printf("Pair   n   median   MAD    buses\r\n");

    for (uint32_t p = 0U; p < NUM_PAIRS; p++)
    {
        float vals[CAL_NUM_EVENTS];
        float dev[CAL_NUM_EVENTS];

        cnt[p] = 0U;
        for (uint32_t e = 0U; e < CAL_NUM_EVENTS; e++)
        {
            if (cal_valid[e][p] != 0U)
            {
                vals[cnt[p]++] = cal_lags[e][p];
            }
        }

        med[p] = 0.0f;
        mad[p] = 999.0f;
        if (cnt[p] > 0U)
        {
            med[p] = SmallMedian(vals, cnt[p]);
            for (uint32_t i = 0U; i < cnt[p]; i++)
            {
                dev[i] = fabsf(vals[i] - med[p]);
            }
            mad[p] = SmallMedian(dev, cnt[p]);
        }

        printf("M%u-M%u  %lu  %+7.3f  %5.3f  %s-%s\r\n",
               (unsigned)(pair_a[p] + 1U), (unsigned)(pair_b[p] + 1U),
               (unsigned long)cnt[p], med[p], mad[p],
               bus_name[mic_bus[pair_a[p]]], bus_name[mic_bus[pair_b[p]]]);

        if (mic_bus[pair_a[p]] == mic_bus[pair_b[p]])
        {
            if ((cnt[p] < CAL_MIN_VALID_PER_PAIR) || (fabsf(med[p]) > CAL_MAX_INTRABUS_SAMPLES))
            {
                placement_ok = 0U;
            }
            continue;
        }

        if ((cnt[p] >= CAL_MIN_VALID_PER_PAIR) && (mad[p] <= CAL_MAX_PAIR_MAD))
        {
            const float c3 = (float)(mic_bus[pair_b[p]] == BUS_I2S3) - (float)(mic_bus[pair_a[p]] == BUS_I2S3);
            const float c1 = (float)(mic_bus[pair_b[p]] == BUS_I2S1) - (float)(mic_bus[pair_a[p]] == BUS_I2S1);

            n11 += c3 * c3;
            n12 += c3 * c1;
            n22 += c1 * c1;
            r1  += c3 * med[p];
            r2  += c1 * med[p];
            rows++;
        }
    }

    if (!placement_ok)
    {
        printf("CALIBRATION REJECTED: an intra-bus pair (no electrical offset possible)\r\n"
               "is not ~0 or not valid often enough. The source was not on the array\r\n"
               "axis, or a slot/label mapping is wrong. Re-centre and repeat.\r\n");
        return;
    }

    {
        const float det = n11 * n22 - n12 * n12;

        if ((rows < 3U) || (det < 1.0e-3f))
        {
            printf("CALIBRATION REJECTED: not enough consistent cross-bus pairs (%lu)\r\n",
                   (unsigned long)rows);
            return;
        }

        {
            const float o3 = ( n22 * r1 - n12 * r2) / det;
            const float o1 = (-n12 * r1 + n11 * r2) / det;
            float ss = 0.0f;
            float se3;
            float se1;

            for (uint32_t p = 0U; p < NUM_PAIRS; p++)
            {
                if ((mic_bus[pair_a[p]] == mic_bus[pair_b[p]]) ||
                    (cnt[p] < CAL_MIN_VALID_PER_PAIR) || (mad[p] > CAL_MAX_PAIR_MAD))
                {
                    continue;
                }
                {
                    const float c3 = (float)(mic_bus[pair_b[p]] == BUS_I2S3) - (float)(mic_bus[pair_a[p]] == BUS_I2S3);
                    const float c1 = (float)(mic_bus[pair_b[p]] == BUS_I2S1) - (float)(mic_bus[pair_a[p]] == BUS_I2S1);
                    const float r = med[p] - (c3 * o3 + c1 * o1);
                    ss += r * r;
                }
            }

            {
                const float s2 = (rows > 2U) ? (ss / (float)(rows - 2U)) : ss;
                se3 = sqrtf(s2 * n22 / det);
                se1 = sqrtf(s2 * n11 / det);
            }

            printf("\r\nFit RMS over %lu cross-bus pairs: %.3f samples\r\n",
                   (unsigned long)rows, sqrtf(ss / (float)rows));
            printf("I2S3 offset = %+.3f +- %.3f samples  %s\r\n", o3, se3,
                   (fabsf(o3) > 2.0f * se3 && fabsf(o3) > 0.1f) ? "(significant)" : "(not significant)");
            printf("I2S1 offset = %+.3f +- %.3f samples  %s\r\n", o1, se1,
                   (fabsf(o1) > 2.0f * se1 && fabsf(o1) > 0.1f) ? "(significant)" : "(not significant)");
            printf("\r\nPaste into the configuration block, set APP_CALIBRATION_MODE 0:\r\n");
            printf("#define CAL_OFFSET_I2S3_SAMPLES       %.3ff\r\n",
                   (fabsf(o3) > 2.0f * se3 && fabsf(o3) > 0.1f) ? o3 : 0.0f);
            printf("#define CAL_OFFSET_I2S1_SAMPLES       %.3ff\r\n",
                   (fabsf(o1) > 2.0f * se1 && fabsf(o1) > 0.1f) ? o1 : 0.0f);
        }
    }
    printf("====================================================\r\n");
}
#endif /* APP_CALIBRATION_MODE */

#if DEBUG_PRINT_CAPTURE
static void PrintCapture(void)
{
    printf("Sample,Mic1,Mic2,Mic3,Mic4,Mic5\r\n");
    for (uint32_t i = 0U; i < RING_LEN; i++)
    {
        printf("%lu,%.0f,%.0f,%.0f,%.0f,%.0f\r\n", (unsigned long)i,
               Cap(0U, i), Cap(1U, i), Cap(2U, i), Cap(3U, i), Cap(4U, i));
    }
}
#endif

// ===== STEPPER CONTROL =====
/* ============================================================================
 * STEPPER / TURRET
 *
 * Step pulses come from TIM11 interrupts (register-level, no CubeMX change):
 * TIM11 runs at 1 MHz (100 MHz APB2 timer clock / 100). Each interrupt either
 * raises STEP (high for STEPPER_PULSE_US) or lowers it and schedules the next
 * step. The main loop never waits for the motor.
 *
 * Speed profile: trapezoidal. Per step dt = 1/v, so dv = a*dt = a/v.
 * Deceleration starts when the remaining steps <= v^2 / (2a).
 *
 * Angles: position is kept in steps (integer, no drift). + steps = turret
 * turns counter-clockwise = increasing azimuth, the same sense as the DOA
 * azimuth. If the turret turns the other way, set STEPPER_DIR_INVERT 1.
 *
 * ENABLE pin choice: PA2.
 *   - free in this firmware: I2S uses PA4/PA5/PA7/PA15/PB3/PB5/PB10/PB12/PB15,
 *     USART1 uses PA9/PA10 (or PB6/PB7), SWD uses PA13/PA14, USB PA11/PA12;
 *   - next to PA0/PA1 on the Blackpill header (short, tidy wiring);
 *   - no boot-strap, oscillator or on-board LED/button function (PB2 = BOOT1,
 *     PC13 = LED, PC14/15 = LSE are avoided).
 * Note: on the WeAct Blackpill the KEY button is wired to PA0. Do not press
 * it while PA0 is driving STEP.
 * ========================================================================== */
static float Wrap360(float a)
{
    a = fmodf(a, 360.0f);
    return (a < 0.0f) ? (a + 360.0f) : a;
}

static float Wrap180(float a)
{
    a = Wrap360(a + 180.0f) - 180.0f;
    return a;
}

static void Stepper_SetEnable(uint8_t on)
{
    const uint8_t level = STEPPER_EN_ACTIVE_LOW ? (on ? 0U : 1U) : (on ? 1U : 0U);

    HAL_GPIO_WritePin(GPIOA, EN_PIN, level ? GPIO_PIN_SET : GPIO_PIN_RESET);
    stp_enabled = on;
}

static void Stepper_Init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();

    /* safe levels before the pins become outputs: STEP low, DIR low, driver off */
    HAL_GPIO_WritePin(GPIOA, STEP_PIN | DIR_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOA, EN_PIN, STEPPER_EN_ACTIVE_LOW ? GPIO_PIN_SET : GPIO_PIN_RESET);

    g.Pin   = STEP_PIN | DIR_PIN | EN_PIN;
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &g);

    /* TIM11: 1 MHz tick, update interrupt, stopped until a move starts */
    __HAL_RCC_TIM11_CLK_ENABLE();
    TIM11->CR1  = 0U;
    TIM11->PSC  = (uint16_t)((HAL_RCC_GetPCLK2Freq() / 1000000U) - 1U);  /* APB2 div 1 */
    TIM11->ARR  = 1000U;
    TIM11->EGR  = TIM_EGR_UG;          /* load PSC */
    TIM11->SR   = 0U;
    TIM11->DIER = TIM_DIER_UIE;
    HAL_NVIC_SetPriority(TIM1_TRG_COM_TIM11_IRQn, STEPPER_IRQ_PRIORITY, 0);
    HAL_NVIC_EnableIRQ(TIM1_TRG_COM_TIM11_IRQn);

    stp_pos = 0;
    stp_running = 0U;
    stp_stop_tick = HAL_GetTick();

    Stepper_SetEnable(STEPPER_DISABLE_WHEN_IDLE ? 0U : 1U);

    printf("Stepper          : %.0f steps/turret rev (%u x %u x %.2f), offset %.1f deg, "
           "PA0 STEP, PA1 DIR, PA2 EN\r\n",
           STEPPER_STEPS_PER_TURRET_REV, (unsigned)STEPPER_FULL_STEPS_PER_REV,
           (unsigned)STEPPER_MICROSTEPS, STEPPER_GEAR_RATIO, STEPPER_ANGLE_OFFSET_DEG);
}

static float Stepper_PositionDeg(void)
{
    return (float)stp_pos * 360.0f / STEPPER_STEPS_PER_TURRET_REV;
}

/* Start a relative move of 'steps' (+ = CCW). Non-blocking. */
static void Stepper_StartMove(int32_t steps)
{
    if ((steps == 0) || stp_running)
    {
        return;
    }

    if (!stp_enabled)
    {
        Stepper_SetEnable(1U);
        HAL_Delay(2);                  /* driver wake-up (only when it was disabled) */
    }

    stp_dir = (steps > 0) ? 1 : -1;
    {
        const uint8_t level = ((steps > 0) ? 1U : 0U) ^ (STEPPER_DIR_INVERT ? 1U : 0U);
        HAL_GPIO_WritePin(GPIOA, DIR_PIN, level ? GPIO_PIN_SET : GPIO_PIN_RESET);
    }

    stp_remaining = (uint32_t)((steps > 0) ? steps : -steps);
    stp_speed     = STEPPER_MIN_SPEED_SPS;
    stp_step_high = 0U;

    TIM11->CR1 &= ~TIM_CR1_CEN;
    TIM11->ARR  = STEPPER_DIR_SETUP_US - 1U;   /* first rising edge after DIR setup */
    TIM11->CNT  = 0U;
    TIM11->SR   = 0U;
    stp_running = 1U;
    TIM11->CR1 |= TIM_CR1_CEN;
}

/* Called from the TIM11 interrupt. Short and FPU-light. */
static void Stepper_TimerISR(void)
{
    if (!stp_running)
    {
        TIM11->CR1 &= ~TIM_CR1_CEN;
        return;
    }

    if (!stp_step_high)
    {
        GPIOA->BSRR = STEP_PIN;                    /* rising edge = step */
        stp_step_high = 1U;
        TIM11->ARR = STEPPER_PULSE_US - 1U;
        return;
    }

    GPIOA->BSRR = (uint32_t)STEP_PIN << 16;        /* falling edge */
    stp_step_high = 0U;
    stp_pos += stp_dir;
    stp_remaining--;

    if (stp_remaining == 0U)
    {
        stp_running = 0U;
        TIM11->CR1 &= ~TIM_CR1_CEN;
        stp_stop_tick = HAL_GetTick();
        return;
    }

    {
        float v = stp_speed;
        const float stop_steps = (v * v) / (2.0f * STEPPER_ACCEL_SPS2);
        uint32_t low_us;

        if ((float)stp_remaining <= stop_steps)
        {
            v -= STEPPER_ACCEL_SPS2 / v;
            if (v < STEPPER_MIN_SPEED_SPS) { v = STEPPER_MIN_SPEED_SPS; }
        }
        else if (v < STEPPER_MAX_SPEED_SPS)
        {
            v += STEPPER_ACCEL_SPS2 / v;
            if (v > STEPPER_MAX_SPEED_SPS) { v = STEPPER_MAX_SPEED_SPS; }
        }
        stp_speed = v;

        low_us = (uint32_t)(1.0e6f / v) - STEPPER_PULSE_US;
        if (low_us < 2U)     { low_us = 2U; }
        if (low_us > 65535U) { low_us = 65535U; }
        TIM11->ARR = low_us - 1U;
    }
}

void TIM1_TRG_COM_TIM11_IRQHandler(void)
{
    if ((TIM11->SR & TIM_SR_UIF) != 0U)
    {
        TIM11->SR = ~TIM_SR_UIF;
        Stepper_TimerISR();
    }
}

/* The clap detector must not trigger on motor noise or while the array may
 * be moving: blocked while running and for STEPPER_SETTLE_MS afterwards.   */
static uint8_t Stepper_DetectorAllowed(void)
{
    if (stp_running)
    {
        return 0U;
    }
#if PUMP_DETECTOR_BLOCK
    if (Pump_BlocksDetector())
    {
        return 0U;                 /* pump motor noise / supply dip */
    }
#endif
    return ((HAL_GetTick() - stp_stop_tick) >= STEPPER_SETTLE_MS) ? 1U : 0U;
}

/* Main-loop housekeeping (optional driver disable when idle). */
static void Stepper_Service(void)
{
#if STEPPER_DISABLE_WHEN_IDLE
    if (!stp_running && stp_enabled &&
        ((HAL_GetTick() - stp_stop_tick) >= STEPPER_SETTLE_MS))
    {
        Stepper_SetEnable(0U);
    }
#endif
}

/* Connects the existing DOA result to the turret. Uses doa.az_deg and
 * doa.az_std_deg exactly as produced by DOA_Solve(); no second calculation. */
static void Stepper_OnDoa(const DoaResult *d)
{
    float   move_deg;
    float   threshold;
    int32_t steps;

    if (!d->accepted)
    {
        printf("Turret           : no move (DOA not accepted)\r\n");
        return;
    }
    if (stp_running)
    {
        printf("Turret           : busy, DOA ignored\r\n");
        return;
    }

#if STEPPER_ARRAY_ON_TURRET
    /* array turns with the turret: azimuth is already relative to the turret */
    move_deg = Wrap180(d->az_deg - STEPPER_ANGLE_OFFSET_DEG);
#else
    {
        /* array fixed on the base: absolute target in turret coordinates */
        const float target  = Wrap360(d->az_deg - STEPPER_ANGLE_OFFSET_DEG);
        const float current = Stepper_PositionDeg();

#if STEPPER_CONTINUOUS_ROTATION
        move_deg = Wrap180(target - current);               /* shortest path */
#else
        move_deg = Wrap180(target) - current;               /* stay in +-180 of home */
#endif
    }
#endif

    threshold = STEPPER_MIN_MOVE_DEG;
    if (2.0f * d->az_std_deg > threshold)
    {
        threshold = 2.0f * d->az_std_deg;
    }

    if (fabsf(move_deg) < threshold)
    {
        printf("Turret           : at %.1f deg, change %.1f deg < %.1f deg deadband, no move\r\n",
               Wrap360(Stepper_PositionDeg()), move_deg, threshold);
        return;
    }

    steps = (int32_t)lroundf(move_deg * STEPPER_STEPS_PER_TURRET_REV / 360.0f);

    printf("Turret           : %.1f -> %.1f deg (move %+.1f deg, %+ld steps)\r\n",
           Wrap360(Stepper_PositionDeg()),
           Wrap360(Stepper_PositionDeg() + move_deg), move_deg, (long)steps);

    Stepper_StartMove(steps);
    if (stp_running)               /* move really started (not rejected) */
       {
           Pump_OnStepperMove();      /* short spray pulse, policy inside the pump module */
       }
}
// ===== END STEPPER CONTROL =====

/* ============================================================================
 * PYTHON -> STM32 COMMAND UART
 * --------------------------------------------------------------------------
 * USART1 is configured as 115200 8-N-1. The RX side is polled so this file
 * does not require any changes to stm32f4xx_it.c.
 *
 * ESP32 GPIO16 (TX) -> STM32 PA10 (USART1_RX)
 *
 * Python -> ESP32 sends:
 *     'G' -> GO detected
 * ESP32 -> STM32 forwards the same single byte.
 *
 * Drain all currently available bytes. This also protects against a command
 * arriving just after the previous poll.
 * ========================================================================== */
static void UART_Command_Service(void)
{
    while ((__HAL_UART_GET_FLAG(&huart1, UART_FLAG_RXNE) != RESET))
    {
        uart_rx_byte = (uint8_t)(huart1.Instance->DR & 0xFFU);

        if (uart_rx_byte == GO_COMMAND_BYTE)
        {
            go_command_received = 1U;
        }
    }

    /* Clear an overrun condition so a later GO command can still be received. */
    if ((__HAL_UART_GET_FLAG(&huart1, UART_FLAG_ORE) != RESET))
    {
        __HAL_UART_CLEAR_OREFLAG(&huart1);
    }
}

/* ============================================================================
 * GO COMMAND HANDLER
 * --------------------------------------------------------------------------
 * Starts the LED pulse and the optional pump pulse without blocking the
 * acquisition loop.
 * ========================================================================== */
static void GO_HandleCommand(void)
{
    if (go_command_received == 0U)
    {
        return;
    }

    go_command_received = 0U;

    printf(">>> GO RECEIVED FROM ESP32 <<<\r\n");

    /* LED ON immediately. Blackpill onboard LED is active-low. */
    HAL_GPIO_WritePin(GPIOC, GO_LED_PIN, GO_LED_ON_STATE);
    go_led_active = 1U;
    go_led_off_tick = HAL_GetTick() + GO_LED_PULSE_MS;

    go_last_tick = HAL_GetTick();      /* used by PUMP_STEPPER_NEEDS_GO_MS */
    go_seen = 1U;

#if PUMP_GO_ENABLED
    if (Pump_Request(PUMP_GO_DELAY_MS, PUMP_SPRAY_MS))
    {
        printf("Pump             : GO -> %lu ms spray (delay %lu ms)\r\n",
               (unsigned long)PUMP_SPRAY_MS, (unsigned long)PUMP_GO_DELAY_MS);
    }
    else
    {
        printf("Pump             : GO spray suppressed (busy / < %lu ms since last)\r\n",
               (unsigned long)PUMP_MIN_INTERVAL_MS);
    }
#endif
}

/* ============================================================================
 * GO LED SERVICE
 * --------------------------------------------------------------------------
 * Non-blocking pulse so the audio acquisition loop is not interrupted.
 * ========================================================================== */
static void GO_LED_Service(void)
{
    if (go_led_active != 0U)
    {
        if ((int32_t)(HAL_GetTick() - go_led_off_tick) >= 0)
        {
            HAL_GPIO_WritePin(GPIOC, GO_LED_PIN, GO_LED_OFF_STATE);
            go_led_active = 0U;
        }
    }
}

/* ============================================================================
 * PUMP CONTROLLER  --  the ONLY code that writes PA3
 * --------------------------------------------------------------------------
 * PA3 HIGH = MOSFET ON = pump ON.   PA3 LOW = pump OFF.
 * Non-blocking: pulses are timed with HAL_GetTick() and ended by Pump_Service().
 * Pump_Service() never prints, so it is safe to call from _write().
 * ========================================================================== */
static void Pump_SetOutput(uint8_t on)
{
    HAL_GPIO_WritePin(PUMP_PORT, PUMP_PIN, on ? PUMP_ON_LEVEL : PUMP_OFF_LEVEL);
}

static void Pump_Init(void)
{
    GPIO_InitTypeDef g = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();                       /* 1. clock first          */

    HAL_GPIO_WritePin(PUMP_PORT, PUMP_PIN, PUMP_OFF_LEVEL); /* 2. ODR = LOW before
                                                              the pin becomes an output */
    g.Pin   = PUMP_PIN;
    g.Mode  = GPIO_MODE_OUTPUT_PP;                      /* 3. push-pull output     */
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(PUMP_PORT, &g);

    HAL_GPIO_WritePin(PUMP_PORT, PUMP_PIN, PUMP_OFF_LEVEL); /* 4. still LOW            */

    pump_active = 0U;
    pump_pending = 0U;
    pump_off_event = 0U;
    pump_requested_once = 0U;
    pump_has_run = 0U;
}

/* Starts the output now. No policy checks here (internal). */
static void Pump_Begin(uint32_t duration_ms)
{
    if (duration_ms > PUMP_MAX_PULSE_MS)
    {
        duration_ms = PUMP_MAX_PULSE_MS;
    }
    pump_last_ms  = duration_ms;
    pump_off_tick = HAL_GetTick() + duration_ms;
    pump_active   = 1U;
    Pump_SetOutput(1U);
}

static void Pump_Stop(void)
{
    Pump_SetOutput(0U);
    if (pump_active != 0U)
    {
        pump_stop_tick = HAL_GetTick();
        pump_has_run   = 1U;
        pump_off_event = 1U;
    }
    pump_active  = 0U;
    pump_pending = 0U;
}

/* One policy for every trigger: not busy, and >= PUMP_MIN_INTERVAL_MS since the
 * last accepted request (start-to-start). */
static uint8_t Pump_Allowed(void)
{
    if ((pump_active != 0U) || (pump_pending != 0U))
    {
        return 0U;
    }
    if ((pump_requested_once != 0U) &&
        ((uint32_t)(HAL_GetTick() - pump_last_req_tick) < PUMP_MIN_INTERVAL_MS))
    {
        return 0U;
    }
    return 1U;
}

/* Immediate pulse. Returns 1 if started, 0 if refused. */
static uint8_t Pump_StartPulse(uint32_t duration_ms)
{
    if ((duration_ms == 0U) || (Pump_Allowed() == 0U))
    {
        return 0U;
    }
    pump_last_req_tick  = HAL_GetTick();
    pump_requested_once = 1U;
    Pump_Begin(duration_ms);
    return 1U;
}

/* Pulse after an optional delay. Returns 1 if accepted, 0 if refused. */
static uint8_t Pump_Request(uint32_t delay_ms, uint32_t duration_ms)
{
    if (delay_ms == 0U)
    {
        return Pump_StartPulse(duration_ms);
    }
    if ((duration_ms == 0U) || (Pump_Allowed() == 0U))
    {
        return 0U;
    }
    {
        const uint32_t now = HAL_GetTick();

        pump_last_req_tick  = now;
        pump_requested_once = 1U;
        pump_pending_tick   = now + delay_ms;
        pump_pending_ms     = duration_ms;
        pump_pending        = 1U;
    }
    return 1U;
}

/* Called every main-loop pass and from _write(). Ends pulses, starts delayed ones. */
static void Pump_Service(void)
{
    const uint32_t now = HAL_GetTick();

    if (pump_active != 0U)
    {
        if ((int32_t)(now - pump_off_tick) >= 0)
        {
            Pump_Stop();
        }
    }
    else if (pump_pending != 0U)
    {
        if ((int32_t)(now - pump_pending_tick) >= 0)
        {
            pump_pending = 0U;
            Pump_Begin(pump_pending_ms);
        }
    }
}

/* Main-loop only (uses printf). */
static void Pump_ReportService(void)
{
    if (pump_off_event != 0U)
    {
        pump_off_event = 0U;
        printf(">>> PUMP OFF (%lu ms pulse) <<<\r\n", (unsigned long)pump_last_ms);
    }
}

/* Called by Stepper_OnDoa() right after a turret move has started. */
static void Pump_OnStepperMove(void)
{
#if PUMP_STEPPER_ENABLED
#if PUMP_STEPPER_NEEDS_GO_MS != 0U
    if ((go_seen == 0U) ||
        ((uint32_t)(HAL_GetTick() - go_last_tick) > PUMP_STEPPER_NEEDS_GO_MS))
    {
        printf("Pump             : move started, no recent GO -> no spray\r\n");
        return;
    }
#endif
    if (Pump_Request(PUMP_STEPPER_DELAY_MS, PUMP_SPRAY_MS))
    {
        printf("Pump             : turret move -> %lu ms spray (delay %lu ms)\r\n",
               (unsigned long)PUMP_SPRAY_MS, (unsigned long)PUMP_STEPPER_DELAY_MS);
    }
    else
    {
        printf("Pump             : move spray suppressed (busy / < %lu ms since last)\r\n",
               (unsigned long)PUMP_MIN_INTERVAL_MS);
    }
#endif
}

static uint8_t Pump_BlocksDetector(void)
{
    if ((pump_active != 0U) || (pump_pending != 0U))
    {
        return 1U;
    }
    return ((pump_has_run != 0U) &&
            ((uint32_t)(HAL_GetTick() - pump_stop_tick) < PUMP_DETECTOR_SETTLE_MS)) ? 1U : 0U;
}

static void Pump_PrintStatus(void)
{
    printf("Pump PA3 check   : MODER=%lu (1=output) ODR=%lu IDR=%lu  (idle expects 1/0/0)\r\n",
           (unsigned long)((PUMP_PORT->MODER >> (2U * PUMP_PIN_NUM)) & 3U),
           (unsigned long)((PUMP_PORT->ODR   >> PUMP_PIN_NUM) & 1U),
           (unsigned long)((PUMP_PORT->IDR   >> PUMP_PIN_NUM) & 1U));
}

/* Boot-time hardware tests. Mode 2 blocks, but only BEFORE the DMA streams start. */
static void Pump_BootTest(void)
{
#if PUMP_TEST_MODE == 1U
    printf("Pump test        : one %lu ms pulse\r\n", (unsigned long)PUMP_SPRAY_MS);
    (void)Pump_StartPulse(PUMP_SPRAY_MS);
#elif PUMP_TEST_MODE == 2U
    printf("Pump test        : PA3 HIGH for %lu ms (measure it now)\r\n",
           (unsigned long)PUMP_TEST_HOLD_MS);
    Pump_SetOutput(1U);
    HAL_Delay(PUMP_TEST_HOLD_MS);
    Pump_SetOutput(0U);
    printf("Pump test        : PA3 LOW again\r\n");
#endif
}

/* ============================================================================
 * MAIN
 * ========================================================================== */
int main(void)
{
    HAL_Init();
    Pump_Init();

    SystemClock_Config();
    PeriphCommonClock_Config();

    MX_GPIO_Init();
    MX_DMA_Init();
    MX_USART1_UART_Init();
    MX_I2S1_Init();
    MX_I2S2_Init();
    MX_I2S3_Init();

    printf("\r\n\r\n============================================================\r\n");
    printf("STM32F411 5-MIC TDOA/DOA  (%s mode)\r\n",
           APP_CALIBRATION_MODE ? "CALIBRATION" : "NORMAL");
    printf("I2S1 = Mic5 | I2S2 = Mic1+Mic2 | I2S3 = Mic3+Mic4\r\n");
    printf("============================================================\r\n");
    printf("GO UART command  : 'G' @ 115200 baud\r\n");
    printf("GO UART path     : ESP32 GPIO16 TX -> STM32 PA10 RX\r\n");
    printf("GO LED           : PC13, 200 ms active-low pulse\r\n");
    printf("Pump output      : PA3, %lu ms pulse\r\n", (unsigned long)PUMP_SPRAY_MS);

    VerifyI2SClocks();
    InitGeometry();

    printf("Bus offsets used : I2S3 %+.3f, I2S1 %+.3f samples\r\n",
           mic_offset[3], mic_offset[4]);

    for (uint32_t m = 0U; m < NUM_MICS; m++)
    {
        det_energy[m] = DET_FLOOR_MIN;
        det_floor[m]  = DET_FLOOR_MIN;
    }
    hp_reseed = 1U;
    Detector_EnterState(DET_WARMUP);

    // ===== STEPPER CONTROL =====
    Stepper_Init();
    // ===== END STEPPER CONTROL =====

    Pump_BootTest();
    StartSynchronizedStreams();
    printf("Streams started simultaneously. Learning noise floor (0.5 s)...\r\n");
#if APP_CALIBRATION_MODE
    printf("CALIBRATION: clap %lu times directly above the array centre.\r\n",
           (unsigned long)CAL_NUM_EVENTS);
#else
    printf("READY - clap.\r\n");
#endif

    while (1)
    {
        /* Check for commands coming from the Python CNN process. */
        UART_Command_Service();

        Acq_Service();
        ReportAcquisitionFaults();

        // ===== STEPPER CONTROL =====
        Stepper_Service();
        // ===== END STEPPER CONTROL =====

        /* Handle any GO command forwarded by the ESP32. */
        GO_HandleCommand();
        GO_LED_Service();
        Pump_Service();
        Pump_ReportService();

        if (det_state == DET_FROZEN)
        {
            if (acq_fatal == 0U)
            {
                AnalyzeCapture();
            }
            else
            {
                printf("Capture discarded (acquisition fault).\r\n");
            }
            Acq_ResyncAfterAnalysis();
            printf("Re-arming after quiet...\r\n");
        }
    }
}

/* ============================================================================
 * SYSTEM CLOCK  (unchanged)
 * ========================================================================== */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState       = RCC_HSE_ON;
    RCC_OscInitStruct.PLL.PLLState   = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM       = 25;
    RCC_OscInitStruct.PLL.PLLN       = 200;
    RCC_OscInitStruct.PLL.PLLP       = RCC_PLLP_DIV2;
    RCC_OscInitStruct.PLL.PLLQ       = 4;

    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
    {
        Error_Handler();
    }

    RCC_ClkInitStruct.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                                     | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_3) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ============================================================================
 * I2S KERNEL CLOCK  (same values as before, now from the config block)
 * ========================================================================== */
void PeriphCommonClock_Config(void)
{
    RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};

    PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_I2S;
    PeriphClkInit.PLLI2S.PLLI2SN = PLLI2S_N_VALUE;
    PeriphClkInit.PLLI2S.PLLI2SM = PLLI2S_M_VALUE;
    PeriphClkInit.PLLI2S.PLLI2SR = PLLI2S_R_VALUE;

    if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ============================================================================
 * I2S INITIALISATION  (unchanged: master RX, Philips, 24-bit, 16 kHz, PLL)
 * ========================================================================== */
static void MX_I2S2_Init(void)
{
    hi2s2.Instance            = SPI2;
    hi2s2.Init.Mode           = I2S_MODE_MASTER_RX;
    hi2s2.Init.Standard       = I2S_STANDARD_PHILIPS;
    hi2s2.Init.DataFormat     = I2S_DATAFORMAT_24B;
    hi2s2.Init.MCLKOutput     = I2S_MCLKOUTPUT_DISABLE;
    hi2s2.Init.AudioFreq      = I2S_AUDIOFREQ_16K;
    hi2s2.Init.CPOL           = I2S_CPOL_LOW;
    hi2s2.Init.ClockSource    = I2S_CLOCK_PLL;
    hi2s2.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_DISABLE;

    if (HAL_I2S_Init(&hi2s2) != HAL_OK)
    {
        Error_Handler();
    }
}

static void MX_I2S3_Init(void)
{
    hi2s3.Instance            = SPI3;
    hi2s3.Init.Mode           = I2S_MODE_MASTER_RX;
    hi2s3.Init.Standard       = I2S_STANDARD_PHILIPS;
    hi2s3.Init.DataFormat     = I2S_DATAFORMAT_24B;
    hi2s3.Init.MCLKOutput     = I2S_MCLKOUTPUT_DISABLE;
    hi2s3.Init.AudioFreq      = I2S_AUDIOFREQ_16K;
    hi2s3.Init.CPOL           = I2S_CPOL_LOW;
    hi2s3.Init.ClockSource    = I2S_CLOCK_PLL;
    hi2s3.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_DISABLE;

    if (HAL_I2S_Init(&hi2s3) != HAL_OK)
    {
        Error_Handler();
    }
}

static void MX_I2S1_Init(void)
{
    hi2s1.Instance            = SPI1;
    hi2s1.Init.Mode           = I2S_MODE_MASTER_RX;
    hi2s1.Init.Standard       = I2S_STANDARD_PHILIPS;
    hi2s1.Init.DataFormat     = I2S_DATAFORMAT_24B;
    hi2s1.Init.MCLKOutput     = I2S_MCLKOUTPUT_DISABLE;
    hi2s1.Init.AudioFreq      = I2S_AUDIOFREQ_16K;
    hi2s1.Init.CPOL           = I2S_CPOL_LOW;
    hi2s1.Init.ClockSource    = I2S_CLOCK_PLL;
    hi2s1.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_DISABLE;

    if (HAL_I2S_Init(&hi2s1) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ============================================================================
 * USART1  (unchanged)
 * ========================================================================== */
static void MX_USART1_UART_Init(void)
{
    huart1.Instance          = USART1;
    huart1.Init.BaudRate     = 115200;
    huart1.Init.WordLength   = UART_WORDLENGTH_8B;
    huart1.Init.StopBits     = UART_STOPBITS_1;
    huart1.Init.Parity       = UART_PARITY_NONE;
    huart1.Init.Mode         = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(&huart1) != HAL_OK)
    {
        Error_Handler();
    }
}

/* ============================================================================
 * DMA  (unchanged: SPI2_RX DMA1_S3, SPI3_RX DMA1_S0, SPI1_RX DMA2_S0)
 * ========================================================================== */
static void MX_DMA_Init(void)
{
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_DMA2_CLK_ENABLE();

    HAL_NVIC_SetPriority(DMA1_Stream3_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(DMA1_Stream3_IRQn);

    HAL_NVIC_SetPriority(DMA1_Stream0_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(DMA1_Stream0_IRQn);

    HAL_NVIC_SetPriority(DMA2_Stream0_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(DMA2_Stream0_IRQn);
}

/* ============================================================================
 * GPIO  (unchanged; I2S/UART pins are configured in stm32f4xx_hal_msp.c)
 * ========================================================================== */
static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOH_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    /* Initial safe states: pump OFF, LED OFF. */
    HAL_GPIO_WritePin(GPIOC, GO_LED_PIN, GO_LED_OFF_STATE);

    /* Blackpill onboard LED on PC13, active-low. */
    GPIO_InitStruct.Pin = GO_LED_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);
}

/* ============================================================================
 * printf -> USART1 (blocking, but sent in small chunks)
 * Between chunks the pump timer is serviced, so a pulse still ends on time
 * while a long analysis printout is being sent, and a 'G' byte is not lost.
 * Pump_Service() and UART_Command_Service() never call printf, so there is
 * no re-entrancy problem.
 * ========================================================================== */
int _write(int file, char *ptr, int len)
{
    int sent = 0;

    (void)file;

    while (sent < len)
    {
        int n = len - sent;

        if (n > 16)
        {
            n = 16;                     /* ~1.4 ms per chunk at 115200 baud */
        }

        HAL_UART_Transmit(&huart1, (uint8_t *)&ptr[sent], (uint16_t)n, HAL_MAX_DELAY);
        sent += n;

        Pump_Service();                 /* switch the pump off on time */
#if GO_POLL_DURING_PRINT
        UART_Command_Service();         /* only sets go_command_received */
#endif
    }
    return len;
}

/* ============================================================================
 * ERROR HANDLER
 * ========================================================================== */
void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;
}
#endif /* USE_FULL_ASSERT */
