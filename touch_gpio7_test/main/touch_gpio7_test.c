/*
 * GPIO7 (触摸通道 T7) 电容触摸读值测试
 * 目标: ESP32-S3 / ESP-IDF v5.x
 *
 * 用途：单独烧到一台设备上，观察某个触摸点(铜箔/焊盘)的原始读数质量，
 *       用来判断这块板的触摸信号能不能用、该把阈值定在多少。
 *
 * 打印内容：
 *   raw      - 触摸通道原始读数（手指靠近时【变大】）
 *   smooth   - 硬件滤波后的读数
 *   hw_bench - 硬件维护的基线（有些板子会卡在 4194303=0x3FFFFF 无效值，属于已知现象）
 *   sw_base  - 本程序自己维护的软件自适应基线（不依赖硬件基线，更可靠）
 *   ratio    - raw / sw_base，>1 表示读数被抬高，即有触摸倾向
 *
 * 判定：raw > sw_base * TOUCH_FACTOR 视为触摸，打印 [TOUCH]。
 */

#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "driver/touch_sensor.h"

static const char *TAG = "TOUCH7";

/* ===== 想换通道只改这两行 =====
 * ESP32-S3 触摸通道 T1~T14 对应 GPIO1~GPIO14，编号一一对应。
 * 例如要测 GPIO2 就改成 TOUCH_PAD_NUM2 / 2。
 */
#define TOUCH_CHANNEL       TOUCH_PAD_NUM7
#define TOUCH_CHANNEL_GPIO  7

/* 触摸判定：raw 超过软件基线的倍数。
 * 实测参考：金属铜箔触摸点静息 ~37000、手指触摸 ~120000（约 3 倍），设 2.0 很稳。
 * 若你的触摸点信号弱（比如隔着厚外壳），把它调小，例如 1.3 / 1.15。 */
#define TOUCH_FACTOR        2.0f

/* 软件基线跟踪速度：越小跟得越慢越稳（0.02 = 每次吸收 2% 的新值） */
#define BASELINE_ALPHA      0.02f

#define SAMPLE_PERIOD_MS    100   /* 采样周期 */
#define PRINT_PERIOD_MS     300   /* 打印周期 */

void app_main(void)
{
    ESP_LOGI(TAG, "=== GPIO%d (T%d) touch read test ===",
             TOUCH_CHANNEL_GPIO, (int)TOUCH_CHANNEL);

    /* 1) 初始化触摸外设 */
    ESP_ERROR_CHECK(touch_pad_init());
    ESP_ERROR_CHECK(touch_pad_config(TOUCH_CHANNEL));

    /* 2) 启用滤波器。
     *    很重要：不开 filter 时，硬件 benchmark 可能一直停在 0x3FFFFF(4194303) 这个
     *    无效值上，导致所有基于 benchmark 的阈值判断全部失效。 */
    touch_filter_config_t filter_cfg = {
        .mode = TOUCH_PAD_FILTER_IIR_16,
        .debounce_cnt = 1,
        .noise_thr = 0,
        .jitter_step = 4,
        .smh_lvl = TOUCH_PAD_SMOOTH_IIR_2,
    };
    ESP_ERROR_CHECK(touch_pad_filter_set_config(&filter_cfg));
    ESP_ERROR_CHECK(touch_pad_filter_enable());

    /* 3) 定时器模式，启动连续扫描 */
    ESP_ERROR_CHECK(touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER));
    ESP_ERROR_CHECK(touch_pad_fsm_start());

    vTaskDelay(pdMS_TO_TICKS(300));          /* 等读数稳定 */
    touch_pad_reset_benchmark(TOUCH_CHANNEL); /* 强制基线归位到当前读数 */
    vTaskDelay(pdMS_TO_TICKS(200));

    uint32_t raw = 0, smooth = 0, hw_bench = 0;
    touch_pad_read_raw_data(TOUCH_CHANNEL, &raw);
    touch_pad_read_benchmark(TOUCH_CHANNEL, &hw_bench);
    ESP_LOGI(TAG, "initial: raw=%" PRIu32 "  hw_bench=%" PRIu32, raw, hw_bench);
    if (hw_bench > 1000000) {
        ESP_LOGW(TAG, "hw_bench looks invalid (stuck at 0x3FFFFF) -- 用软件基线判断即可，不影响测试");
    }
    ESP_LOGI(TAG, "开始采样，请用手指反复触摸/离开该触摸点，观察 raw 的变化幅度");

    float sw_base = (float)raw;
    if (sw_base < 1.0f) sw_base = 1.0f;

    bool touching = false;
    uint32_t raw_min = raw, raw_max = raw;   /* 记录静息波动范围，帮你定阈值 */
    int64_t last_print_ms = 0;
    int64_t now_ms = 0;

    while (1) {
        touch_pad_read_raw_data(TOUCH_CHANNEL, &raw);
        touch_pad_read_filtered(TOUCH_CHANNEL, &smooth);
        touch_pad_read_benchmark(TOUCH_CHANNEL, &hw_bench);

        bool active = ((float)raw > sw_base * TOUCH_FACTOR);

        if (!active) {
            /* 只在没触摸时更新软件基线，抵消温漂/器件漂移 */
            sw_base = sw_base * (1.0f - BASELINE_ALPHA) + (float)raw * BASELINE_ALPHA;
            if (raw < raw_min) raw_min = raw;
            if (raw > raw_max) raw_max = raw;
        }

        /* 触摸状态跳变时立刻打印，方便看清边沿 */
        if (active != touching) {
            touching = active;
            ESP_LOGW(TAG, "%s  raw=%" PRIu32 "  sw_base=%d  ratio=%.2f",
                     active ? ">>> TOUCH  <<<" : "--- RELEASE ---",
                     raw, (int)sw_base, (double)raw / (double)sw_base);
        }

        now_ms += SAMPLE_PERIOD_MS;
        if (now_ms - last_print_ms >= PRINT_PERIOD_MS) {
            last_print_ms = now_ms;
            printf("raw=%-8" PRIu32 " smooth=%-8" PRIu32 " hw_bench=%-8" PRIu32
                   " sw_base=%-8d ratio=%.2f  thr=%-8d %s\n",
                   raw, smooth, hw_bench, (int)sw_base,
                   (double)raw / (double)sw_base,
                   (int)(sw_base * TOUCH_FACTOR),
                   touching ? "[TOUCH]" : "");
        }

        /* 每 ~10 秒汇报一次静息波动范围，用来确认阈值余量够不够 */
        if (now_ms % 10000 == 0) {
            ESP_LOGI(TAG, "idle range: min=%" PRIu32 " max=%" PRIu32
                     "  (触摸阈值=%d，两者间距越大越安全)",
                     raw_min, raw_max, (int)(sw_base * TOUCH_FACTOR));
            raw_min = raw;
            raw_max = raw;
        }

        vTaskDelay(pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
    }
}
