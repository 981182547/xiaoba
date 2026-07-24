#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "display/lcd_display.h"
#include "display/emote_display.h"
#include "display/emote_gen_player_display.h"
#include "application.h"
#include "button.h"
#include "led/single_led.h"
#include "config.h"
#include "backlight.h"
#include "esp_video.h"
#include "assets/lang_config.h"

#include <esp_log.h>
#include <esp_err.h>
#include <esp_timer.h>
#include <esp_sleep.h>
#include <esp_http_server.h>
#include <wifi_manager.h>

#include <driver/i2c_master.h>
#include <driver/i2c.h>
#include <driver/sdspi_host.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include "i2c_device.h"
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_st77916.h>
#include "esp_lcd_touch_cst816s.h"
#include "touch.h"

#include "driver/temperature_sensor.h"
#include <driver/rtc_io.h>
#include "driver/touch_sensor.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define TAG "ESP-VoCat"

static const char kLocalMediaHtml[] = R"HTML(
<!doctype html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>XiaoBa Media</title>
<style>
body{font-family:Arial,sans-serif;background:#101218;color:#f4f4f5;margin:0;padding:20px}
.card{max-width:520px;margin:auto;background:#181b22;border:1px solid #2b3040;border-radius:18px;padding:18px}
button{border:0;border-radius:12px;padding:12px 16px;margin:8px 6px 8px 0;background:#4f8cff;color:white;font-weight:700}
button.stop{background:#ef4444}
input{width:100%;margin:10px 0}
#log{white-space:pre-wrap;background:#0b0d12;border-radius:12px;padding:12px;min-height:72px;color:#b9c0d0}
</style>
</head>
<body>
<div class="card">
<h2>XiaoBa WEB MEDIA</h2>
<p>Right-swipe device to enter WEB MEDIA, left-swipe to exit.</p>
<button onclick="checkStatus()">Check Status</button>
<h3>Image</h3>
<input id="imageFile" type="file" accept="image/*">
<button onclick="uploadImage()">Show Image</button>
<button onclick="showFace()">Back To Face</button>
<h3>Music</h3>
<input id="audioFile" type="file" accept="audio/*">
<button onclick="playAudio()">Play Music</button>
<button class="stop" onclick="stopAudio()">Stop</button>
<pre id="log"></pre>
</div>
<script>
const W=360,H=360,SR=24000;
let stopFlag=false;
const logEl=document.getElementById('log');
function log(s){logEl.textContent=s+'\n'+logEl.textContent}
async function checkStatus(){let r=await fetch('/status');log(await r.text())}
async function postBin(url,body){
  let r=await fetch(url,{method:'POST',headers:{'Content-Type':'application/octet-stream'},body});
  let t=await r.text();
  if(!r.ok)throw new Error(t);
  return t;
}
async function uploadImage(){
  try{
    let f=document.getElementById('imageFile').files[0];
    if(!f){log('select image first');return}
    let img=new Image();
    img.src=URL.createObjectURL(f);
    await img.decode();
    let c=document.createElement('canvas');
    c.width=W;c.height=H;
    let ctx=c.getContext('2d');
    ctx.fillStyle='black';ctx.fillRect(0,0,W,H);
    let s=Math.min(W/img.width,H/img.height);
    let w=Math.round(img.width*s),h=Math.round(img.height*s);
    ctx.drawImage(img,Math.floor((W-w)/2),Math.floor((H-h)/2),w,h);
    let rgba=ctx.getImageData(0,0,W,H).data;
    let out=new Uint8Array(W*H*2);
    for(let i=0,j=0;i<rgba.length;i+=4,j+=2){
      let v=((rgba[i]&248)<<8)|((rgba[i+1]&252)<<3)|(rgba[i+2]>>3);
      out[j]=v>>8;out[j+1]=v&255;
    }
    log(await postBin('/image',out));
  }catch(e){log('image error: '+e.message)}
}
async function showFace(){
  try{log(await fetch('/display/face',{method:'POST'}).then(r=>r.text()))}
  catch(e){log('switch error: '+e.message)}
}
async function playAudio(){
  try{
    stopFlag=false;
    let f=document.getElementById('audioFile').files[0];
    if(!f){log('select audio first');return}
    let ac=new (window.AudioContext||window.webkitAudioContext)();
    let decoded=await ac.decodeAudioData(await f.arrayBuffer());
    let off=new OfflineAudioContext(1,Math.ceil(decoded.duration*SR),SR);
    let src=off.createBufferSource();
    src.buffer=decoded;src.connect(off.destination);src.start();
    let rendered=await off.startRendering();
    let ch=rendered.getChannelData(0);
    let chunk=4800;
    log('playing '+Math.round(ch.length/SR)+'s');
    for(let p=0;p<ch.length&&!stopFlag;p+=chunk){
      let n=Math.min(chunk,ch.length-p);
      let out=new Uint8Array(n*2);
      for(let i=0,j=0;i<n;i++,j+=2){
        let x=Math.max(-1,Math.min(1,ch[p+i]));
        let v=x<0?x*32768:x*32767;
        v=Math.round(v);
        out[j]=v&255;out[j+1]=(v>>8)&255;
      }
      await postBin('/audio',out);
    }
    await fetch('/audio/stop',{method:'POST'}).catch(()=>{});
    log(stopFlag?'stopped':'done');
  }catch(e){log('audio error: '+e.message)}
}
async function stopAudio(){
  stopFlag=true;
  await fetch('/audio/stop',{method:'POST'}).catch(()=>{});
}
checkStatus();
</script>
</body>
</html>
)HTML";


temperature_sensor_handle_t temp_sensor = NULL;
static const st77916_lcd_init_cmd_t vendor_specific_init_yysj[] = {
    {0xF0, (uint8_t []){0x28}, 1, 0},
    {0xF2, (uint8_t []){0x28}, 1, 0},
    {0x73, (uint8_t []){0xF0}, 1, 0},
    {0x7C, (uint8_t []){0xD1}, 1, 0},
    {0x83, (uint8_t []){0xE0}, 1, 0},
    {0x84, (uint8_t []){0x61}, 1, 0},
    {0xF2, (uint8_t []){0x82}, 1, 0},
    {0xF0, (uint8_t []){0x00}, 1, 0},
    {0xF0, (uint8_t []){0x01}, 1, 0},
    {0xF1, (uint8_t []){0x01}, 1, 0},
    {0xB0, (uint8_t []){0x56}, 1, 0},
    {0xB1, (uint8_t []){0x4D}, 1, 0},
    {0xB2, (uint8_t []){0x24}, 1, 0},
    {0xB4, (uint8_t []){0x87}, 1, 0},
    {0xB5, (uint8_t []){0x44}, 1, 0},
    {0xB6, (uint8_t []){0x8B}, 1, 0},
    {0xB7, (uint8_t []){0x40}, 1, 0},
    {0xB8, (uint8_t []){0x86}, 1, 0},
    {0xBA, (uint8_t []){0x00}, 1, 0},
    {0xBB, (uint8_t []){0x08}, 1, 0},
    {0xBC, (uint8_t []){0x08}, 1, 0},
    {0xBD, (uint8_t []){0x00}, 1, 0},
    {0xC0, (uint8_t []){0x80}, 1, 0},
    {0xC1, (uint8_t []){0x10}, 1, 0},
    {0xC2, (uint8_t []){0x37}, 1, 0},
    {0xC3, (uint8_t []){0x80}, 1, 0},
    {0xC4, (uint8_t []){0x10}, 1, 0},
    {0xC5, (uint8_t []){0x37}, 1, 0},
    {0xC6, (uint8_t []){0xA9}, 1, 0},
    {0xC7, (uint8_t []){0x41}, 1, 0},
    {0xC8, (uint8_t []){0x01}, 1, 0},
    {0xC9, (uint8_t []){0xA9}, 1, 0},
    {0xCA, (uint8_t []){0x41}, 1, 0},
    {0xCB, (uint8_t []){0x01}, 1, 0},
    {0xD0, (uint8_t []){0x91}, 1, 0},
    {0xD1, (uint8_t []){0x68}, 1, 0},
    {0xD2, (uint8_t []){0x68}, 1, 0},
    {0xF5, (uint8_t []){0x00, 0xA5}, 2, 0},
    {0xDD, (uint8_t []){0x4F}, 1, 0},
    {0xDE, (uint8_t []){0x4F}, 1, 0},
    {0xF1, (uint8_t []){0x10}, 1, 0},
    {0xF0, (uint8_t []){0x00}, 1, 0},
    {0xF0, (uint8_t []){0x02}, 1, 0},
    {0xE0, (uint8_t []){0xF0, 0x0A, 0x10, 0x09, 0x09, 0x36, 0x35, 0x33, 0x4A, 0x29, 0x15, 0x15, 0x2E, 0x34}, 14, 0},
    {0xE1, (uint8_t []){0xF0, 0x0A, 0x0F, 0x08, 0x08, 0x05, 0x34, 0x33, 0x4A, 0x39, 0x15, 0x15, 0x2D, 0x33}, 14, 0},
    {0xF0, (uint8_t []){0x10}, 1, 0},
    {0xF3, (uint8_t []){0x10}, 1, 0},
    {0xE0, (uint8_t []){0x07}, 1, 0},
    {0xE1, (uint8_t []){0x00}, 1, 0},
    {0xE2, (uint8_t []){0x00}, 1, 0},
    {0xE3, (uint8_t []){0x00}, 1, 0},
    {0xE4, (uint8_t []){0xE0}, 1, 0},
    {0xE5, (uint8_t []){0x06}, 1, 0},
    {0xE6, (uint8_t []){0x21}, 1, 0},
    {0xE7, (uint8_t []){0x01}, 1, 0},
    {0xE8, (uint8_t []){0x05}, 1, 0},
    {0xE9, (uint8_t []){0x02}, 1, 0},
    {0xEA, (uint8_t []){0xDA}, 1, 0},
    {0xEB, (uint8_t []){0x00}, 1, 0},
    {0xEC, (uint8_t []){0x00}, 1, 0},
    {0xED, (uint8_t []){0x0F}, 1, 0},
    {0xEE, (uint8_t []){0x00}, 1, 0},
    {0xEF, (uint8_t []){0x00}, 1, 0},
    {0xF8, (uint8_t []){0x00}, 1, 0},
    {0xF9, (uint8_t []){0x00}, 1, 0},
    {0xFA, (uint8_t []){0x00}, 1, 0},
    {0xFB, (uint8_t []){0x00}, 1, 0},
    {0xFC, (uint8_t []){0x00}, 1, 0},
    {0xFD, (uint8_t []){0x00}, 1, 0},
    {0xFE, (uint8_t []){0x00}, 1, 0},
    {0xFF, (uint8_t []){0x00}, 1, 0},
    {0x60, (uint8_t []){0x40}, 1, 0},
    {0x61, (uint8_t []){0x04}, 1, 0},
    {0x62, (uint8_t []){0x00}, 1, 0},
    {0x63, (uint8_t []){0x42}, 1, 0},
    {0x64, (uint8_t []){0xD9}, 1, 0},
    {0x65, (uint8_t []){0x00}, 1, 0},
    {0x66, (uint8_t []){0x00}, 1, 0},
    {0x67, (uint8_t []){0x00}, 1, 0},
    {0x68, (uint8_t []){0x00}, 1, 0},
    {0x69, (uint8_t []){0x00}, 1, 0},
    {0x6A, (uint8_t []){0x00}, 1, 0},
    {0x6B, (uint8_t []){0x00}, 1, 0},
    {0x70, (uint8_t []){0x40}, 1, 0},
    {0x71, (uint8_t []){0x03}, 1, 0},
    {0x72, (uint8_t []){0x00}, 1, 0},
    {0x73, (uint8_t []){0x42}, 1, 0},
    {0x74, (uint8_t []){0xD8}, 1, 0},
    {0x75, (uint8_t []){0x00}, 1, 0},
    {0x76, (uint8_t []){0x00}, 1, 0},
    {0x77, (uint8_t []){0x00}, 1, 0},
    {0x78, (uint8_t []){0x00}, 1, 0},
    {0x79, (uint8_t []){0x00}, 1, 0},
    {0x7A, (uint8_t []){0x00}, 1, 0},
    {0x7B, (uint8_t []){0x00}, 1, 0},
    {0x80, (uint8_t []){0x48}, 1, 0},
    {0x81, (uint8_t []){0x00}, 1, 0},
    {0x82, (uint8_t []){0x06}, 1, 0},
    {0x83, (uint8_t []){0x02}, 1, 0},
    {0x84, (uint8_t []){0xD6}, 1, 0},
    {0x85, (uint8_t []){0x04}, 1, 0},
    {0x86, (uint8_t []){0x00}, 1, 0},
    {0x87, (uint8_t []){0x00}, 1, 0},
    {0x88, (uint8_t []){0x48}, 1, 0},
    {0x89, (uint8_t []){0x00}, 1, 0},
    {0x8A, (uint8_t []){0x08}, 1, 0},
    {0x8B, (uint8_t []){0x02}, 1, 0},
    {0x8C, (uint8_t []){0xD8}, 1, 0},
    {0x8D, (uint8_t []){0x04}, 1, 0},
    {0x8E, (uint8_t []){0x00}, 1, 0},
    {0x8F, (uint8_t []){0x00}, 1, 0},
    {0x90, (uint8_t []){0x48}, 1, 0},
    {0x91, (uint8_t []){0x00}, 1, 0},
    {0x92, (uint8_t []){0x0A}, 1, 0},
    {0x93, (uint8_t []){0x02}, 1, 0},
    {0x94, (uint8_t []){0xDA}, 1, 0},
    {0x95, (uint8_t []){0x04}, 1, 0},
    {0x96, (uint8_t []){0x00}, 1, 0},
    {0x97, (uint8_t []){0x00}, 1, 0},
    {0x98, (uint8_t []){0x48}, 1, 0},
    {0x99, (uint8_t []){0x00}, 1, 0},
    {0x9A, (uint8_t []){0x0C}, 1, 0},
    {0x9B, (uint8_t []){0x02}, 1, 0},
    {0x9C, (uint8_t []){0xDC}, 1, 0},
    {0x9D, (uint8_t []){0x04}, 1, 0},
    {0x9E, (uint8_t []){0x00}, 1, 0},
    {0x9F, (uint8_t []){0x00}, 1, 0},
    {0xA0, (uint8_t []){0x48}, 1, 0},
    {0xA1, (uint8_t []){0x00}, 1, 0},
    {0xA2, (uint8_t []){0x05}, 1, 0},
    {0xA3, (uint8_t []){0x02}, 1, 0},
    {0xA4, (uint8_t []){0xD5}, 1, 0},
    {0xA5, (uint8_t []){0x04}, 1, 0},
    {0xA6, (uint8_t []){0x00}, 1, 0},
    {0xA7, (uint8_t []){0x00}, 1, 0},
    {0xA8, (uint8_t []){0x48}, 1, 0},
    {0xA9, (uint8_t []){0x00}, 1, 0},
    {0xAA, (uint8_t []){0x07}, 1, 0},
    {0xAB, (uint8_t []){0x02}, 1, 0},
    {0xAC, (uint8_t []){0xD7}, 1, 0},
    {0xAD, (uint8_t []){0x04}, 1, 0},
    {0xAE, (uint8_t []){0x00}, 1, 0},
    {0xAF, (uint8_t []){0x00}, 1, 0},
    {0xB0, (uint8_t []){0x48}, 1, 0},
    {0xB1, (uint8_t []){0x00}, 1, 0},
    {0xB2, (uint8_t []){0x09}, 1, 0},
    {0xB3, (uint8_t []){0x02}, 1, 0},
    {0xB4, (uint8_t []){0xD9}, 1, 0},
    {0xB5, (uint8_t []){0x04}, 1, 0},
    {0xB6, (uint8_t []){0x00}, 1, 0},
    {0xB7, (uint8_t []){0x00}, 1, 0},
    {0xB8, (uint8_t []){0x48}, 1, 0},
    {0xB9, (uint8_t []){0x00}, 1, 0},
    {0xBA, (uint8_t []){0x0B}, 1, 0},
    {0xBB, (uint8_t []){0x02}, 1, 0},
    {0xBC, (uint8_t []){0xDB}, 1, 0},
    {0xBD, (uint8_t []){0x04}, 1, 0},
    {0xBE, (uint8_t []){0x00}, 1, 0},
    {0xBF, (uint8_t []){0x00}, 1, 0},
    {0xC0, (uint8_t []){0x10}, 1, 0},
    {0xC1, (uint8_t []){0x47}, 1, 0},
    {0xC2, (uint8_t []){0x56}, 1, 0},
    {0xC3, (uint8_t []){0x65}, 1, 0},
    {0xC4, (uint8_t []){0x74}, 1, 0},
    {0xC5, (uint8_t []){0x88}, 1, 0},
    {0xC6, (uint8_t []){0x99}, 1, 0},
    {0xC7, (uint8_t []){0x01}, 1, 0},
    {0xC8, (uint8_t []){0xBB}, 1, 0},
    {0xC9, (uint8_t []){0xAA}, 1, 0},
    {0xD0, (uint8_t []){0x10}, 1, 0},
    {0xD1, (uint8_t []){0x47}, 1, 0},
    {0xD2, (uint8_t []){0x56}, 1, 0},
    {0xD3, (uint8_t []){0x65}, 1, 0},
    {0xD4, (uint8_t []){0x74}, 1, 0},
    {0xD5, (uint8_t []){0x88}, 1, 0},
    {0xD6, (uint8_t []){0x99}, 1, 0},
    {0xD7, (uint8_t []){0x01}, 1, 0},
    {0xD8, (uint8_t []){0xBB}, 1, 0},
    {0xD9, (uint8_t []){0xAA}, 1, 0},
    {0xF3, (uint8_t []){0x01}, 1, 0},
    {0xF0, (uint8_t []){0x00}, 1, 0},
    {0x21, (uint8_t []){}, 0, 0},
    {0x11, (uint8_t []){}, 0, 0},
    {0x00, (uint8_t []){}, 0, 120},
};
float tsens_value;
static SemaphoreHandle_t i2c_bus_mutex = nullptr;
static std::atomic<uint32_t> last_touch_tick{0};
static std::atomic<int64_t> last_user_activity_us{0};
static constexpr int64_t AUTO_DEEP_SLEEP_TIMEOUT_US = 30000000;   // 测试临时改 30s，稳定后改回 180000000(180s)
// 触摸即锁、5 秒解锁：每次触摸事件都把 IMU 屏蔽时刻推到 now+5s。
// 期间 dashboard 的 IMU 读 / 摇晃判断都直接 skip，绝不和触摸抢 I2C。
static std::atomic<int64_t> touch_imu_block_until_us{0};
static constexpr int64_t TOUCH_IMU_BLOCK_DURATION_US = 5000000;  // 5s

// QMI8658 WoM (Wake-on-Motion) 陀螺仪唤醒
static volatile bool g_wom_triggered = false;
static constexpr uint8_t WOM_THRESHOLD = 500;  // mg, 越小越灵敏，越大越迟钝

static void IRAM_ATTR qmi8658_isr_handler(void* arg)
{
    g_wom_triggered = true;
}

// GPIO2(H1) 头部电容触摸：运行时用 ESP32-S3 触摸外设的 ACTIVE 中断触发。
// 只配置了 T2 一个通道，读 intr status 命中 ACTIVE 即为 H1 被触摸。
static volatile bool g_head_touch_triggered = false;

static void IRAM_ATTR head_touch_isr_handler(void* arg)
{
    // 读中断状态掩码会同时清除硬件中断标志。
    uint32_t mask = touch_pad_read_intr_status_mask();
    if (mask & TOUCH_PAD_INTR_MASK_ACTIVE) {
        g_head_touch_triggered = true;
    }
}

gpio_num_t AUDIO_I2S_GPIO_DIN = AUDIO_I2S_GPIO_DIN_1;
gpio_num_t AUDIO_CODEC_PA_PIN = AUDIO_CODEC_PA_PIN_1;
gpio_num_t QSPI_PIN_NUM_LCD_RST = QSPI_PIN_NUM_LCD_RST_1;
gpio_num_t TOUCH_PAD2 = TOUCH_PAD2_1;
gpio_num_t UART1_TX = UART1_TX_1;
gpio_num_t UART1_RX = UART1_RX_1;

static bool LockI2cBus(TickType_t timeout = portMAX_DELAY)
{
    return i2c_bus_mutex == nullptr || xSemaphoreTake(i2c_bus_mutex, timeout) == pdTRUE;
}

static void UnlockI2cBus()
{
    if (i2c_bus_mutex != nullptr) {
        xSemaphoreGive(i2c_bus_mutex);
    }
}

static void MarkTouchActivity()
{
    last_user_activity_us.store(esp_timer_get_time(), std::memory_order_relaxed);
    last_touch_tick.store(static_cast<uint32_t>(xTaskGetTickCount()), std::memory_order_relaxed);
    // 显式屏蔽 IMU 直到 now+5s
    int64_t until = esp_timer_get_time() + TOUCH_IMU_BLOCK_DURATION_US;
    touch_imu_block_until_us.store(until, std::memory_order_relaxed);
}

static void MarkTouchActivityFromIsr()
{
    last_user_activity_us.store(esp_timer_get_time(), std::memory_order_relaxed);
    last_touch_tick.store(static_cast<uint32_t>(xTaskGetTickCountFromISR()), std::memory_order_relaxed);
    // esp_timer_get_time() 在 ISR 上下文是安全的（IRAM 实现）
    int64_t until = esp_timer_get_time() + TOUCH_IMU_BLOCK_DURATION_US;
    touch_imu_block_until_us.store(until, std::memory_order_relaxed);
}

static void MarkUserActivity()
{
    last_user_activity_us.store(esp_timer_get_time(), std::memory_order_relaxed);
}

static bool IsTouchQuietFor(TickType_t quiet_ticks)
{
    if (TP_PIN_NUM_INT != GPIO_NUM_NC && gpio_get_level(TP_PIN_NUM_INT) == 0) {
        return false;
    }
    uint32_t last = last_touch_tick.load(std::memory_order_relaxed);
    if (last == 0) {
        return true;
    }
    return xTaskGetTickCount() - static_cast<TickType_t>(last) >= quiet_ticks;
}

// IMU 是否允许工作：硬性 us 级闸门，触摸过后强制等满 5 秒。
// 同时也守住"当前 INT 拉低 = 正在按"的实时电平。
static bool IsImuAllowedNow()
{
    if (TP_PIN_NUM_INT != GPIO_NUM_NC && gpio_get_level(TP_PIN_NUM_INT) == 0) {
        return false;
    }
    int64_t blocked_until = touch_imu_block_until_us.load(std::memory_order_relaxed);
    return esp_timer_get_time() >= blocked_until;
}

class Charge : public I2cDevice {
public:
    Charge(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr)
    {
        read_buffer_ = new uint8_t[8];
    }
    ~Charge()
    {
        delete[] read_buffer_;
    }
    // BQ27220 standard data registers:
    //   0x08-0x09  Voltage (mV, unsigned)
    //   0x0C-0x0D  Current (mA, int16, +charging / -discharging)
    //   0x2C-0x2D  StateOfCharge (%, unsigned 0..100)
    void Printcharge()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) {
            return;
        }
        // 电量计（BQ27220 @0x55）在刚上电/未就绪/总线争用时可能 NAK，
        // 新版 IDF I2C 驱动会返回 ESP_ERR_INVALID_STATE(0x103)。
        // 这里改用非中止的 ReadSafe：读失败就跳过本轮，绝不 abort 整机。
        esp_err_t ret = ReadSafe(0x08, read_buffer_, 2);
        if (ret == ESP_OK) ret = ReadSafe(0x0c, read_buffer_ + 2, 2);
        if (ret == ESP_OK) ret = ReadSafe(0x2c, read_buffer_ + 4, 2);
        UnlockI2cBus();
        if (ret != ESP_OK) {
            if ((fail_count_++ % 20) == 0) {
                ESP_LOGW(TAG, "Charge/BQ27220 read failed: %s (skip this round)", esp_err_to_name(ret));
            }
            return;
        }
        fail_count_ = 0;
        // 温度读取失败也不应 abort，读不到就沿用上次值。
        temperature_sensor_get_celsius(temp_sensor, &tsens_value);

        uint16_t voltage = static_cast<uint16_t>(read_buffer_[1] << 8 | read_buffer_[0]);
        int16_t  current = static_cast<int16_t>(read_buffer_[3] << 8 | read_buffer_[2]);
        uint16_t soc     = static_cast<uint16_t>(read_buffer_[5] << 8 | read_buffer_[4]);

        voltage_mv_.store(voltage, std::memory_order_relaxed);
        current_ma_.store(current, std::memory_order_relaxed);
        soc_percent_.store(soc,    std::memory_order_relaxed);
        valid_.store(true,         std::memory_order_release);
    }
    static void TaskFunction(void *pvParameters)
    {
        Charge* charge = static_cast<Charge*>(pvParameters);
        while (true) {
            charge->Printcharge();
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    bool     IsValid()       const { return valid_.load(std::memory_order_acquire); }
    uint16_t GetVoltageMv()  const { return voltage_mv_.load(std::memory_order_relaxed); }
    int16_t  GetCurrentMa()  const { return current_ma_.load(std::memory_order_relaxed); }
    uint16_t GetSocPercent() const { return soc_percent_.load(std::memory_order_relaxed); }

private:
    // 非中止的寄存器读：返回 esp_err_t，读失败不 abort（与 Qmi8658::ReadSafe 一致）。
    esp_err_t ReadSafe(uint8_t reg, uint8_t* buffer, size_t length)
    {
        return i2c_master_transmit_receive(i2c_device_, &reg, 1, buffer, length, 100);
    }

    uint8_t* read_buffer_ = nullptr;
    uint32_t fail_count_ = 0;
    std::atomic<uint16_t> voltage_mv_{0};
    std::atomic<int16_t>  current_ma_{0};
    std::atomic<uint16_t> soc_percent_{0};
    std::atomic<bool>     valid_{false};
};

// QMI8658C 6-axis IMU driver (accel + gyro, I²C).
// Datasheet ref: WHO_AM_I=0x05 at reg 0x00, output regs at 0x35..0x40, temperature at 0x33..0x34.
class Qmi8658 : public I2cDevice {
public:
    Qmi8658(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {}

    // Probe via WHO_AM_I, expects 0x05 for QMI8658.
    bool Probe()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return false;
        uint8_t who = 0xFF;
        esp_err_t ret = ReadSafe(0x00, &who, 1);
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 probe @0x%02X failed: %s", GetAddrHint(), esp_err_to_name(ret));
            return false;
        }
        ESP_LOGI(TAG, "QMI8658 probe @0x%02X: WHO_AM_I=0x%02X (expect 0x05)", GetAddrHint(), who);
        who_am_i_ = who;
        return who == 0x05;
    }

    // Configure: accel ±8g + 125Hz, gyro ±512dps + 125Hz, both sensors on.
    bool Init()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return false;
        esp_err_t ret = ESP_OK;
        ret = WriteSafe(0x60, 0xB0);
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 reset failed: %s", esp_err_to_name(ret));
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));

        if (!LockI2cBus(pdMS_TO_TICKS(100))) return false;
        uint8_t rev = 0, c1 = 0, c2 = 0, c3 = 0, c5 = 0, c7 = 0, st0 = 0;
        if (ret == ESP_OK) ret = ReadSafe(0x01, &rev, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x02, &c1, 1);
        c1 = (c1 & 0x9E) | 0x40;
        if (ret == ESP_OK) ret = WriteSafe(0x02, c1);
        if (ret == ESP_OK) ret = ReadSafe(0x03, &c2, 1);
        c2 = ((c2 & 0x8F) | 0x20);
        c2 = ((c2 & 0xF0) | 0x06);
        if (ret == ESP_OK) ret = WriteSafe(0x03, c2);
        if (ret == ESP_OK) ret = ReadSafe(0x04, &c3, 1);
        c3 = ((c3 & 0x8F) | 0x50);
        c3 = ((c3 & 0xF0) | 0x06);
        if (ret == ESP_OK) ret = WriteSafe(0x04, c3);
        if (ret == ESP_OK) ret = WriteSafe(0x06, 0x00);
        if (ret == ESP_OK) ret = ReadSafe(0x08, &c7, 1);
        c7 = ((c7 & 0xFC) | 0x03);
        if (ret == ESP_OK) ret = WriteSafe(0x08, c7);
        if (ret == ESP_OK) ret = ReadSafe(0x02, &c1, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x03, &c2, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x04, &c3, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x06, &c5, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x08, &c7, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x2E, &st0, 1);
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 init failed: %s", esp_err_to_name(ret));
            return false;
        }
        ESP_LOGI(TAG, "QMI8658 configured: REV=0x%02X CTRL1=0x%02X CTRL2=0x%02X CTRL3=0x%02X CTRL5=0x%02X CTRL7=0x%02X STATUS0=0x%02X",
                 rev, c1, c2, c3, c5, c7, st0);
        vTaskDelay(pdMS_TO_TICKS(300));
        DumpRawOnce("after init");
        return true;
    }

    bool InitWoM()
    {
        // WoM 配置基于已经初始化的 QMI8658
        // 在 Init() 之后调用，芯片已处于正常工作状态
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return false;
        esp_err_t ret = ESP_OK;
        
        // 读取当前配置
        uint8_t c1 = 0, c2 = 0;
        ret = ReadSafe(0x02, &c1, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x03, &c2, 1);
        
        // 设置 WoM 阈值 (寄存器 0x0B)
        if (ret == ESP_OK) ret = WriteSafe(0x0B, WOM_THRESHOLD);
        
        // 启用 INT1 输出 WoM 中断 (CTRL1 bit3)
        if (ret == ESP_OK) {
            c1 = (c1 & 0xF7) | 0x08;  // Set bit3 for INT1 enable
            ret = WriteSafe(0x02, c1);
        }
        
        UnlockI2cBus();
        
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 WoM config failed: %s", esp_err_to_name(ret));
            return false;
        }

        ESP_LOGI(TAG, "QMI8658 WoM (Wake-on-Motion) configured: threshold=%d mg", WOM_THRESHOLD);
        return true;
    }

    // Read current 6-axis + temperature and update atomic snapshots.
    // 触摸优先策略：每个寄存器组单独短时持锁(5ms try-lock)+立即释放，
    // 让触摸/电池/其他 I2C 用户在 IMU 读寄存器之间随时插入，永不饿死。
    void Update()
    {
        uint8_t out[12] = {0};
        uint8_t tbuf[2] = {0};
        uint8_t st0 = 0, st1 = 0;
        auto short_read = [this](uint8_t reg, uint8_t* buf, size_t len) -> esp_err_t {
            if (!LockI2cBus(pdMS_TO_TICKS(5))) return ESP_ERR_TIMEOUT;
            esp_err_t r = this->ReadSafe(reg, buf, len);
            UnlockI2cBus();
            return r;
        };
        esp_err_t ret_s0 = short_read(0x2E, &st0, 1);
        esp_err_t ret_s1 = short_read(0x2F, &st1, 1);
        esp_err_t ret_t  = short_read(0x33, tbuf, 2);
        esp_err_t ret_d  = short_read(0x35, out, 12);
        if (ret_s0 != ESP_OK || ret_s1 != ESP_OK || ret_t != ESP_OK || ret_d != ESP_OK) {
            if ((read_fail_count_++ % 20) == 0) {
                ESP_LOGW(TAG, "QMI8658 read failed: st0=%s st1=%s temp=%s data=%s",
                         esp_err_to_name(ret_s0), esp_err_to_name(ret_s1),
                         esp_err_to_name(ret_t), esp_err_to_name(ret_d));
            }
            valid_.store(false, std::memory_order_release);
            return;
        }

        bool used_single_fallback = false;

        int16_t axr = static_cast<int16_t>((out[1]  << 8) | out[0]);
        int16_t ayr = static_cast<int16_t>((out[3]  << 8) | out[2]);
        int16_t azr = static_cast<int16_t>((out[5]  << 8) | out[4]);
        int16_t gxr = static_cast<int16_t>((out[7]  << 8) | out[6]);
        int16_t gyr = static_cast<int16_t>((out[9]  << 8) | out[8]);
        int16_t gzr = static_cast<int16_t>((out[11] << 8) | out[10]);
        int16_t tr  = static_cast<int16_t>((tbuf[1] << 8) | tbuf[0]);
        bool raw_zero = (axr == 0 && ayr == 0 && azr == 0 && gxr == 0 && gyr == 0 && gzr == 0 && tr == 0);
        uint32_t zero_count = raw_zero ? raw_zero_count_ : 0;
        if (raw_zero) {
            uint8_t single_out[12] = {0};
            uint8_t single_temp[2] = {0};
            if ((zero_count == 0 || (zero_count % 20) == 0) && ReadOutputBySingleRegs(single_temp, single_out)) {
                int16_t saxr = static_cast<int16_t>((single_out[1]  << 8) | single_out[0]);
                int16_t sayr = static_cast<int16_t>((single_out[3]  << 8) | single_out[2]);
                int16_t sazr = static_cast<int16_t>((single_out[5]  << 8) | single_out[4]);
                int16_t sgxr = static_cast<int16_t>((single_out[7]  << 8) | single_out[6]);
                int16_t sgyr = static_cast<int16_t>((single_out[9]  << 8) | single_out[8]);
                int16_t sgzr = static_cast<int16_t>((single_out[11] << 8) | single_out[10]);
                int16_t str  = static_cast<int16_t>((single_temp[1] << 8) | single_temp[0]);
                bool single_zero = (saxr == 0 && sayr == 0 && sazr == 0 && sgxr == 0 && sgyr == 0 && sgzr == 0 && str == 0);
                if (!single_zero) {
                    axr = saxr;
                    ayr = sayr;
                    azr = sazr;
                    gxr = sgxr;
                    gyr = sgyr;
                    gzr = sgzr;
                    tr = str;
                    raw_zero = false;
                    used_single_fallback = true;
                    ESP_LOGW(TAG, "QMI8658 burst read was zero, single-reg fallback works");
                }
            }
        }
        if (raw_zero) {
            zero_count = raw_zero_count_++;
            if ((zero_count % 10) == 0) {
                ESP_LOGW(TAG, "QMI8658 raw all zero: ST0=0x%02X ST1=0x%02X bytes=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                         st0, st1,
                         out[0], out[1], out[2], out[3], out[4], out[5],
                         out[6], out[7], out[8], out[9], out[10], out[11]);
            }
            if (zero_count == 0) {
                ReconfigureNoReset();
            }
        }

        // Scale factors: ±8g -> 32768/8 = 4096 LSB/g ; ±512dps -> 32768/512 = 64 LSB/dps
        ax_g_.store(axr / 4096.0f, std::memory_order_relaxed);
        ay_g_.store(ayr / 4096.0f, std::memory_order_relaxed);
        az_g_.store(azr / 4096.0f, std::memory_order_relaxed);
        gx_dps_.store(gxr / 64.0f, std::memory_order_relaxed);
        gy_dps_.store(gyr / 64.0f, std::memory_order_relaxed);
        gz_dps_.store(gzr / 64.0f, std::memory_order_relaxed);
        // Temperature: high byte integer, low byte fractional (256 LSB/°C).
        temp_c_.store(tr / 256.0f, std::memory_order_relaxed);
        raw_zero_.store(raw_zero, std::memory_order_relaxed);
        single_reg_fallback_.store(used_single_fallback, std::memory_order_relaxed);
        valid_.store(true, std::memory_order_release);
    }

    static void TaskFunction(void *pv)
    {
        Qmi8658* imu = static_cast<Qmi8658*>(pv);
        vTaskDelay(pdMS_TO_TICKS(6000));
        while (true) {
            if (IsTouchQuietFor(pdMS_TO_TICKS(3000))) {
                imu->Update();
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    // 深睡前把 IMU 降到最低功耗：CTRL7=0x00 关闭加速度计 + 陀螺仪。
    // 深睡期间 IMU 无用武之地——IMU_INT 在 GPIO39，不是 RTC GPIO，做不了 EXT1 唤醒源。
    bool PowerDown()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) {
            ESP_LOGW(TAG, "QMI8658 power down skipped: i2c busy");
            return false;
        }
        esp_err_t ret = WriteSafe(0x08, 0x00);   // CTRL7: accel + gyro 全部关闭
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 power down failed: %s", esp_err_to_name(ret));
            return false;
        }
        ESP_LOGI(TAG, "QMI8658 powered down (CTRL7=0x00)");
        return true;
    }

    bool  IsValid() const { return valid_.load(std::memory_order_acquire); }
    float Ax()      const { return ax_g_.load(std::memory_order_relaxed); }
    float Ay()      const { return ay_g_.load(std::memory_order_relaxed); }
    float Az()      const { return az_g_.load(std::memory_order_relaxed); }
    float Gx()      const { return gx_dps_.load(std::memory_order_relaxed); }
    float Gy()      const { return gy_dps_.load(std::memory_order_relaxed); }
    float Gz()      const { return gz_dps_.load(std::memory_order_relaxed); }
    float TempC()   const { return temp_c_.load(std::memory_order_relaxed); }
    uint8_t WhoAmI() const { return who_am_i_; }
    bool RawZero()  const { return raw_zero_.load(std::memory_order_relaxed); }
    bool SingleRegFallbackUsed() const { return single_reg_fallback_.load(std::memory_order_relaxed); }

private:
    // I2cDevice doesn't expose its address; remember a copy for log messages only.
    uint8_t GetAddrHint() const { return addr_hint_; }
    void DumpRawOnce(const char* stage)
    {
        uint8_t bytes[16] = {0};
        uint8_t c1 = 0, c2 = 0, c3 = 0, c7 = 0, st0 = 0, st1 = 0;
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return;
        esp_err_t ret = ReadSafe(0x02, &c1, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x03, &c2, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x04, &c3, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x08, &c7, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x2E, &st0, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x2F, &st1, 1);
        if (ret == ESP_OK) ret = ReadSafe(0x33, bytes, sizeof(bytes));
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 raw dump %s failed: %s", stage, esp_err_to_name(ret));
            return;
        }
        ESP_LOGI(TAG,
                 "QMI8658 raw dump %s: C1=%02X C2=%02X C3=%02X C7=%02X ST0=%02X ST1=%02X "
                 "33..42=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                 stage, c1, c2, c3, c7, st0, st1,
                 bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
                 bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    }
    void ReconfigureNoReset()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return;
        esp_err_t ret = ESP_OK;
        if (ret == ESP_OK) ret = WriteSafe(0x08, 0x00);
        if (ret == ESP_OK) ret = WriteSafe(0x02, 0x40);
        if (ret == ESP_OK) ret = WriteSafe(0x03, 0x26);
        if (ret == ESP_OK) ret = WriteSafe(0x04, 0x56);
        if (ret == ESP_OK) ret = WriteSafe(0x06, 0x00);
        if (ret == ESP_OK) ret = WriteSafe(0x08, 0x03);
        UnlockI2cBus();
        ESP_LOGW(TAG, "QMI8658 reconfigure without reset: %s", esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(100));
        DumpRawOnce("after reconfig");
    }
    bool ReadOutputBySingleRegs(uint8_t temp[2], uint8_t out[12])
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) return false;
        esp_err_t ret = ESP_OK;
        for (uint8_t i = 0; i < 2 && ret == ESP_OK; ++i) {
            ret = ReadSafe(0x33 + i, &temp[i], 1);
        }
        for (uint8_t i = 0; i < 12 && ret == ESP_OK; ++i) {
            ret = ReadSafe(0x35 + i, &out[i], 1);
        }
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 single-reg fallback failed: %s", esp_err_to_name(ret));
            return false;
        }
        ESP_LOGW(TAG,
                 "QMI8658 single-reg fallback bytes: T=%02X %02X OUT=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                 temp[0], temp[1],
                 out[0], out[1], out[2], out[3], out[4], out[5],
                 out[6], out[7], out[8], out[9], out[10], out[11]);
        return true;
    }
public:
    esp_err_t ReadSafe(uint8_t reg, uint8_t* buffer, size_t length)
    {
        return i2c_master_transmit_receive(i2c_device_, &reg, 1, buffer, length, 100);
    }
    esp_err_t WriteSafe(uint8_t reg, uint8_t value)
    {
        uint8_t buffer[2] = {reg, value};
        return i2c_master_transmit(i2c_device_, buffer, sizeof(buffer), 100);
    }
    void SetAddrHint(uint8_t a) { addr_hint_ = a; }
private:
    uint8_t addr_hint_ = 0;
    uint8_t who_am_i_  = 0;
    std::atomic<float> ax_g_{0}, ay_g_{0}, az_g_{0};
    std::atomic<float> gx_dps_{0}, gy_dps_{0}, gz_dps_{0};
    std::atomic<float> temp_c_{0};
    std::atomic<bool>  valid_{false};
    std::atomic<bool>  raw_zero_{false};
    std::atomic<bool>  single_reg_fallback_{false};
    uint32_t read_fail_count_ = 0;
    uint32_t raw_zero_count_ = 0;
};

class Cst816s : public I2cDevice {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };

    enum TouchEvent {
        TOUCH_NONE,
        TOUCH_PRESS,
        TOUCH_RELEASE,
        TOUCH_HOLD
    };

    Cst816s(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr)
    {
        read_buffer_ = new uint8_t[6];
        was_touched_ = false;
        press_count_ = 0;

        // Create touch interrupt semaphore
        touch_isr_mux_ = xSemaphoreCreateBinary();
        if (touch_isr_mux_ == NULL) {
            ESP_LOGE(TAG, "Failed to create touch semaphore");
        }
    }

    ~Cst816s()
    {
        delete[] read_buffer_;

        // Delete semaphore if it exists
        if (touch_isr_mux_ != NULL) {
            vSemaphoreDelete(touch_isr_mux_);
            touch_isr_mux_ = NULL;
        }
    }

    bool UpdateTouchPoint()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(100))) {
            ESP_LOGW(TAG, "Touch I2C bus busy");
            return false;
        }
        uint8_t reg = 0x02;
        esp_err_t ret = i2c_master_transmit_receive(i2c_device_, &reg, 1, read_buffer_, 6, 100);
        UnlockI2cBus();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(ret));
            return false;
        }
        tp_.num = read_buffer_[0] & 0x0F;
        tp_.x = ((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2];
        tp_.y = ((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4];
        return true;
    }

    const TouchPoint_t &GetTouchPoint()
    {
        return tp_;
    }

    TouchEvent CheckTouchEvent()
    {
        bool is_touched = (tp_.num > 0);
        TouchEvent event = TOUCH_NONE;

        if (is_touched && !was_touched_) {
            // Press event (transition from not touched to touched)
            press_count_++;
            event = TOUCH_PRESS;
            ESP_LOGI(TAG, "TOUCH PRESS - count: %d, x: %d, y: %d", press_count_, tp_.x, tp_.y);
        } else if (!is_touched && was_touched_) {
            // Release event (transition from touched to not touched)
            event = TOUCH_RELEASE;
            ESP_LOGI(TAG, "TOUCH RELEASE - total presses: %d", press_count_);
        } else if (is_touched && was_touched_) {
            // Continuous touch (hold)
            event = TOUCH_HOLD;
            ESP_LOGD(TAG, "TOUCH HOLD - x: %d, y: %d", tp_.x, tp_.y);
        }

        // Update previous state
        was_touched_ = is_touched;
        return event;
    }

    int GetPressCount() const
    {
        return press_count_;
    }

    void ResetPressCount()
    {
        press_count_ = 0;
    }

    // Semaphore management methods
    SemaphoreHandle_t GetTouchSemaphore()
    {
        return touch_isr_mux_;
    }

    bool WaitForTouchEvent(TickType_t timeout = portMAX_DELAY)
    {
        if (touch_isr_mux_ != NULL) {
            return xSemaphoreTake(touch_isr_mux_, timeout) == pdTRUE;
        }
        return false;
    }

    void NotifyTouchEvent()
    {
        if (touch_isr_mux_ != NULL) {
            BaseType_t xHigherPriorityTaskWoken = pdFALSE;
            xSemaphoreGiveFromISR(touch_isr_mux_, &xHigherPriorityTaskWoken);
            portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
        }
    }

private:
    uint8_t* read_buffer_ = nullptr;
    TouchPoint_t tp_;

    // Touch state tracking
    bool was_touched_;
    int press_count_;

    // Touch interrupt semaphore
    SemaphoreHandle_t touch_isr_mux_;
};

class EspVocat : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Cst816s* cst816s_;
    Charge* charge_;
    Qmi8658* qmi8658_ = nullptr;
    Button boot_button_;
    Display* display_ = nullptr;
    PwmBacklight* backlight_ = nullptr;
    esp_lcd_panel_handle_t lcd_panel_ = nullptr;
    esp_lcd_panel_io_handle_t lcd_panel_io_ = nullptr;
    sdmmc_card_t* sd_card_ = nullptr;
    esp_timer_handle_t touchpad_timer_;
    esp_lcd_touch_handle_t tp;   // LCD touch handle
    EspVideo* camera_ = nullptr;
    TaskHandle_t charge_task_handle_ = nullptr;
    TaskHandle_t touch_task_handle_ = nullptr;
    TaskHandle_t imu_task_handle_ = nullptr;
    TaskHandle_t dashboard_task_handle_ = nullptr;
    TaskHandle_t local_audio_task_handle_ = nullptr;
    QueueHandle_t local_audio_queue_ = nullptr;
    httpd_handle_t local_media_server_ = nullptr;
    std::mutex local_audio_mutex_;
    std::atomic<bool> local_media_mode_{false};
    std::atomic<bool> local_audio_stop_{false};

    void InitializeI2c()
    {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
        i2c_bus_mutex = xSemaphoreCreateMutex();
        if (i2c_bus_mutex == nullptr) {
            ESP_LOGE(TAG, "Failed to create I2C mutex");
        }

        temperature_sensor_config_t temp_sensor_config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 50);
        ESP_ERROR_CHECK(temperature_sensor_install(&temp_sensor_config, &temp_sensor));
        ESP_ERROR_CHECK(temperature_sensor_enable(temp_sensor));

    }

    void InitializeAudioOutputPower()
    {
        if (AUDIO_CODEC_PA_PIN == GPIO_NUM_NC) {
            return;
        }

        gpio_config_t pa_gpio_config = {
            .pin_bit_mask = (1ULL << AUDIO_CODEC_PA_PIN),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE
        };
        ESP_ERROR_CHECK(gpio_config(&pa_gpio_config));
        ESP_ERROR_CHECK(gpio_set_level(AUDIO_CODEC_PA_PIN, AUDIO_CODEC_PA_ACTIVE_LEVEL));
        ESP_LOGI(TAG, "PA_CTRL GPIO%d level=%d", AUDIO_CODEC_PA_PIN, AUDIO_CODEC_PA_ACTIVE_LEVEL);
    }

    uint8_t DetectPcbVersion()
    {
        esp_err_t ret = i2c_master_probe(i2c_bus_, 0x18, 100);
        uint8_t pcb_version = 0;
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "PCB version V1.0 / XiaoBa V1.0");
            pcb_version = 0;
        } else {
            // 旧当前 ESP-VoCat 版本检测逻辑，保留不删：
            // gpio_config_t gpio_conf = {
            //     .pin_bit_mask = (1ULL << GPIO_NUM_48),
            //     .mode = GPIO_MODE_OUTPUT,
            //     .pull_up_en = GPIO_PULLUP_DISABLE,
            //     .pull_down_en = GPIO_PULLDOWN_DISABLE,
            //     .intr_type = GPIO_INTR_DISABLE
            // };
            // ESP_ERROR_CHECK(gpio_config(&gpio_conf));
            // ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_48, 1));
            // vTaskDelay(pdMS_TO_TICKS(100));
            // ret = i2c_master_probe(i2c_bus_, 0x18, 100);
            // if (ret == ESP_OK) {
            //     ESP_LOGI(TAG, "PCB version V1.2");
            //     pcb_version = 1;
            //     AUDIO_I2S_GPIO_DIN = AUDIO_I2S_GPIO_DIN_2;
            //     AUDIO_CODEC_PA_PIN = AUDIO_CODEC_PA_PIN_2;
            //     QSPI_PIN_NUM_LCD_RST = QSPI_PIN_NUM_LCD_RST_2;
            //     TOUCH_PAD2 = TOUCH_PAD2_2;
            //     UART1_TX = UART1_TX_2;
            //     UART1_RX = UART1_RX_2;
            // } else {
            //     ESP_LOGE(TAG, "PCB version detection error");
            //
            // }
            ESP_LOGW(TAG, "ES8311 not found, keep XiaoBa fixed GPIO mapping");
        }
        return pcb_version;
    }

    static void touch_isr_callback(void* arg)
    {
        MarkTouchActivityFromIsr();
        Cst816s* touchpad = static_cast<Cst816s*>(arg);
        if (touchpad != nullptr) {
            touchpad->NotifyTouchEvent();
        }
    }

    static void touch_event_task(void* arg)
    {
        Cst816s* touchpad = static_cast<Cst816s*>(arg);
        if (touchpad == nullptr) {
            ESP_LOGE(TAG, "Invalid touchpad pointer in touch_event_task");
            vTaskDelete(NULL);
            return;
        }

        // Track swipe start/end coords across PRESS -> HOLD -> RELEASE.
        int swipe_start_x = -1;
        int swipe_start_y = -1;
        int swipe_last_x = -1;
        int swipe_last_y = -1;

        while (true) {
            if (touchpad->WaitForTouchEvent()) {
                MarkTouchActivity();
                auto &app = Application::GetInstance();
                auto &board = (EspVocat &)Board::GetInstance();

                ESP_LOGD(TAG, "Touch event, TP_PIN_NUM_INT: %d", gpio_get_level(TP_PIN_NUM_INT));
                if (!touchpad->UpdateTouchPoint()) {
                    continue;
                }
                auto touch_event = touchpad->CheckTouchEvent();
                const auto &tp = touchpad->GetTouchPoint();

                if (touch_event == Cst816s::TOUCH_PRESS) {
                    swipe_start_x = tp.x;
                    swipe_start_y = tp.y;
                    swipe_last_x = tp.x;
                    swipe_last_y = tp.y;
                } else if (touch_event == Cst816s::TOUCH_HOLD) {
                    if (tp.num > 0) {
                        swipe_last_x = tp.x;
                        swipe_last_y = tp.y;
                    }
                } else if (touch_event == Cst816s::TOUCH_RELEASE) {
                    int start_x = swipe_start_x;
                    int start_y = swipe_start_y;
                    int end_x = swipe_last_x;
                    int end_y = swipe_last_y;
                    swipe_start_x = swipe_start_y = swipe_last_x = swipe_last_y = -1;

                    if (app.GetDeviceState() == kDeviceStateStarting) {
                        board.EnterWifiConfigMode();
                        continue;
                    }

                    bool valid_track = (start_x >= 0 && end_x >= 0);
                    int dx = valid_track ? (end_x - start_x) : 0;
                    int dy = valid_track ? (end_y - start_y) : 0;
                    int abs_dx = dx < 0 ? -dx : dx;
                    int abs_dy = dy < 0 ? -dy : dy;
                    constexpr int kSwipeMinPixels = 60;
                    bool horizontal_swipe = valid_track && abs_dx > kSwipeMinPixels && abs_dx > abs_dy * 2;

                    if (horizontal_swipe && dx > 0) {
                        ESP_LOGI(TAG, "Right-swipe detected (dx=%d dy=%d), enter WEB MEDIA", dx, dy);
                        board.RequestEnterLocalMediaMode();
                    } else if (horizontal_swipe && dx < 0) {
                        ESP_LOGI(TAG, "Left-swipe detected (dx=%d dy=%d), exit WEB MEDIA", dx, dy);
                        board.RequestExitLocalMediaMode();
                    } else {
                        // Tap (or vertical/short movement): keep original chat-toggle behavior.
                        app.ToggleChatState();
                    }
                }
            }
        }
    }

    void RequestEnterLocalMediaMode()
    {
        auto& app = Application::GetInstance();
        app.Schedule([this]() {
            EnterLocalMediaMode();
        });
    }

    void RequestExitLocalMediaMode()
    {
        auto& app = Application::GetInstance();
        app.Schedule([this]() {
            ExitLocalMediaMode();
        });
    }

    static void SendHttpText(httpd_req_t* req, const char* status, const char* text)
    {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        if (status != nullptr) {
            httpd_resp_set_status(req, status);
        }
        httpd_resp_sendstr(req, text);
    }

    static bool ReceiveHttpBody(httpd_req_t* req, std::vector<uint8_t>& body, size_t max_size)
    {
        if (req->content_len == 0 || req->content_len > max_size) {
            return false;
        }
        body.resize(req->content_len);
        size_t received = 0;
        while (received < body.size()) {
            int ret = httpd_req_recv(req,
                                     reinterpret_cast<char*>(body.data()) + received,
                                     body.size() - received);
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            if (ret <= 0) {
                return false;
            }
            received += ret;
        }
        return true;
    }

    void ClearLocalAudioQueue()
    {
        if (local_audio_queue_ == nullptr) {
            return;
        }
        std::vector<int16_t>* item = nullptr;
        while (xQueueReceive(local_audio_queue_, &item, 0) == pdTRUE) {
            delete item;
            item = nullptr;
        }
    }

    void StopLocalAudioPlayback()
    {
        local_audio_stop_.store(true, std::memory_order_relaxed);
        ClearLocalAudioQueue();
        std::lock_guard<std::mutex> lock(local_audio_mutex_);
        auto* codec = GetAudioCodec();
        if (codec != nullptr) {
            codec->EnableOutput(false);
        }
    }

    // 运行时（非睡眠）初始化 GPIO2(H1) 头部电容触摸，用 ESP32-S3 触摸外设 ACTIVE 中断触发。
    // 摸一下 H1 = 切换聊天状态（与点屏幕 / 按 BOOT 一致）。灵敏度用 kTouchRatio 实测微调：
    //   数值越小越灵敏（越容易误触），越大越迟钝（越难触发）。
    void InitializeHeadTouch()
    {
        static constexpr touch_pad_t kChannel = TOUCH_PAD_NUM2;   // GPIO2 = T2
        static constexpr float kTouchRatio = 0.10f;               // 阈值 = benchmark * ratio

        esp_err_t ret = touch_pad_init();
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {  // INVALID_STATE = 已初始化，可继续
            ESP_LOGW(TAG, "InitializeHeadTouch: touch_pad_init failed: %s", esp_err_to_name(ret));
            return;
        }
        touch_pad_config(kChannel);
        touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
        touch_pad_fsm_start();
        vTaskDelay(pdMS_TO_TICKS(100));  // 等基线稳定

        uint32_t bench = 0;
        touch_pad_read_benchmark(kChannel, &bench);
        uint32_t thresh = static_cast<uint32_t>(bench * kTouchRatio);
        touch_pad_set_thresh(kChannel, thresh);

        touch_pad_isr_register(head_touch_isr_handler, nullptr, TOUCH_PAD_INTR_MASK_ACTIVE);
        touch_pad_intr_enable(TOUCH_PAD_INTR_MASK_ACTIVE);
        ESP_LOGI(TAG, "Head touch (GPIO%d / T2) runtime interrupt enabled: benchmark=%u thresh=%u",
                 (int)HEAD_TOUCH_GPIO, (unsigned)bench, (unsigned)thresh);

        xTaskCreatePinnedToCore([](void* arg) {
            EspVocat* self = static_cast<EspVocat*>(arg);
            constexpr touch_pad_t ch = TOUCH_PAD_NUM2;
            // 本板硬件 benchmark 卡死在 4194303(0x3FFFFF) 无效值，弃用之，改用软件自适应基线：
            // 静息 raw≈38k，触摸 raw 升到 120k+（约 3 倍以上），故"raw 超过基线 kTouchFactor 倍"即判触摸。
            // constexpr float kTouchFactor = 2.0f;
            constexpr float kTouchFactor = 1.1f;
            float baseline = 0.0f;
            int64_t last_fire_us = 0;
            int64_t last_dbg_us = 0;
            bool sw_touching = false;
            while (true) {
                int64_t now = esp_timer_get_time();
                uint32_t raw = 0;
                touch_pad_read_raw_data(ch, &raw);
                if (baseline <= 1.0f) baseline = static_cast<float>(raw);  // 首次初始化

                bool sw_active = static_cast<float>(raw) > baseline * kTouchFactor;
                if (!sw_active) {
                    // 仅未触摸时缓慢跟踪基线，抵消温漂/器件漂移。
                    baseline = baseline * 0.98f + static_cast<float>(raw) * 0.02f;
                }

                // // 每 1 秒打印一次读数，方便观察与二次微调。
                // if (now - last_dbg_us > 1000000) {
                //     last_dbg_us = now;
                //     ESP_LOGI(TAG, "HeadTouch dbg: raw=%u baseline=%d thresh=%d %s",
                //              (unsigned)raw, (int)baseline, (int)(baseline * kTouchFactor),
                //              sw_active ? "[TOUCH]" : "");
                // }
                if (now - last_dbg_us > 1000000) {
                    last_dbg_us = now;

                    char buf[128];
                    snprintf(buf, sizeof(buf),
                            "Raw:%u\n"
                            "Base:%d\n"
                            "Thr:%d\n"
                            "SW:%d",
                            (unsigned)raw,
                            (int)baseline,
                            (int)(baseline * kTouchFactor),
                            (int)sw_active);

                    self->display_->SetChatMessage("system", buf);

                    ESP_LOGI(TAG,
                            "Raw=%u Base=%d Thr=%d SW=%d",
                            (unsigned)raw,
                            (int)baseline,
                            (int)(baseline * kTouchFactor),
                            (int)sw_active);
                }

                // 触发条件：软件阈值上升沿，或（若某天硬件 benchmark 恢复）ACTIVE 中断。
                bool sw_edge = sw_active && !sw_touching;
                sw_touching = sw_active;
                if (g_head_touch_triggered || sw_edge) {
                    g_head_touch_triggered = false;
                    if (now - last_fire_us > 600000) {  // 600ms 去抖，避免一次触摸连触发
                        last_fire_us = now;
                        ESP_LOGI(TAG, ">>> Head touch (GPIO2 / H1) 触发! (raw=%u baseline=%d) <<<",
                                 (unsigned)raw, (int)baseline);
                        MarkUserActivity();
                        // 本地媒体模式下不打断，其它情况下切换聊天状态（打断/唤醒对话）。
                        if (!self->local_media_mode_.load(std::memory_order_relaxed)) {
                            Application::GetInstance().ToggleChatState();
                        }
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(30));
            }
        }, "head_touch_task", 3072, this, 4, nullptr, 1);  // 钉在 CPU1，避免与 CPU0 的音频/AEC 抢核
    }

    // 配置 GPIO2(H1) 内置电容触摸作为深度睡眠唤醒源。GPIO2 = ESP32-S3 触摸通道 T2。
    // 返回 true 表示已成功启用触摸唤醒。
    // 说明：kHeadTouchWakeupRatio 是触发阈值相对基线(benchmark)的比例，需按实际外壳/触点实测微调——
    //       数值越小越灵敏（越容易误唤醒），越大越迟钝（越难摸醒）。
    bool ConfigureHeadTouchWakeup()
    {
        static constexpr touch_pad_t kChannel = TOUCH_PAD_NUM2;   // GPIO2 = T2
        static constexpr float kHeadTouchWakeupRatio = 0.30f;     // 触摸使读数升高，超过 benchmark*ratio 即唤醒

        // 运行时已由 InitializeHeadTouch() 初始化并开了 ACTIVE 中断；进深睡前先关掉，改用 sleep 通道唤醒。
        touch_pad_intr_disable(TOUCH_PAD_INTR_MASK_ACTIVE);

        esp_err_t ret = touch_pad_init();
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {  // INVALID_STATE = 已初始化，可继续
            ESP_LOGW(TAG, "touch_pad_init failed: %s", esp_err_to_name(ret));
            return false;
        }
        touch_pad_config(kChannel);

        // ESP32-S3 的 benchmark 依赖 filter 才会更新；不开 filter 会卡在 0x3FFFFF(=4194303)，
        // 导致唤醒阈值算成天文数字、永远摸不醒。这里显式启用 filter 并强制 reset 一次基线。
        touch_filter_config_t filter_cfg = {
            .mode = TOUCH_PAD_FILTER_IIR_16,
            .debounce_cnt = 1,
            .noise_thr = 0,
            .jitter_step = 4,
            .smh_lvl = TOUCH_PAD_SMOOTH_IIR_2,
        };
        touch_pad_filter_set_config(&filter_cfg);
        touch_pad_filter_enable();

        touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
        touch_pad_fsm_start();
        vTaskDelay(pdMS_TO_TICKS(200));
        touch_pad_reset_benchmark(kChannel);             // 强制基线=当前raw，修 benchmark 卡死
        vTaskDelay(pdMS_TO_TICKS(200));

        // 使能睡眠通道。
        touch_pad_sleep_channel_enable(kChannel, true);
        vTaskDelay(pdMS_TO_TICKS(100));
        // 关键：强制重置【睡眠通道】基线到当前值——这才是修 sleep_bench 卡死在 4194303(0x3FFFFF) 的正解。
        // （普通的 touch_pad_reset_benchmark 只作用于普通通道，管不到 sleep channel。）
        touch_pad_sleep_channel_reset_benchmark();
        vTaskDelay(pdMS_TO_TICKS(200));
        uint32_t sleep_raw = 0, sleep_bench = 0, norm_bench = 0;
        touch_pad_sleep_channel_read_data(kChannel, &sleep_raw);
        touch_pad_sleep_channel_read_benchmark(kChannel, &sleep_bench);
        touch_pad_read_benchmark(kChannel, &norm_bench);
        ESP_LOGI(TAG, "Head touch sleep diag: sleep_raw=%u sleep_bench=%u norm_bench=%u",
                 (unsigned)sleep_raw, (unsigned)sleep_bench, (unsigned)norm_bench);

        // 安全网：sleep_bench 是硬件深睡时实际用来比较的基线，它若无效(0 或卡死的天文值)，
        // 无论 thresh 设成多少，深睡都不可能正确触发 → 放弃 GPIO2 touch 唤醒，绝不拖累深睡；
        // 屏幕触摸(EXT1) 仍可唤醒。等 benchmark 能被 filter/reset 救活后，这里自然就启用了。
        if (sleep_bench == 0 || sleep_bench > 1000000) {
            ESP_LOGW(TAG, "Head touch sleep benchmark invalid (%u), skip GPIO2 touchpad wakeup; screen-touch(EXT1) still works",
                     (unsigned)sleep_bench);
            return false;
        }
        uint32_t thresh = static_cast<uint32_t>(sleep_bench * kHeadTouchWakeupRatio);
        touch_pad_sleep_set_threshold(kChannel, thresh);   // RTC_PERIPH 断电模式用的阈值
        // 关键：下面 pd_config 让 RTC_PERIPH 深睡保持 ON（不断电），此模式下 touch FSM 正常扫描，
        // 唤醒判断用的是【普通通道阈值】，必须也设上，否则摸铜箔唤不醒（正是之前的现象）。
        touch_pad_set_thresh(kChannel, thresh);

        ret = esp_sleep_enable_touchpad_wakeup();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "esp_sleep_enable_touchpad_wakeup failed: %s", esp_err_to_name(ret));
            return false;
        }
        // 触摸唤醒需要 RTC 外设电源域在深睡期间保持开启。
        esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
        ESP_LOGI(TAG, "Head touch (GPIO%d / T2) wakeup enabled: benchmark=%u thresh=%u",
                 (int)HEAD_TOUCH_GPIO, (unsigned)sleep_bench, (unsigned)thresh);
        return true;
    }

    void EnterChipDeepSleep()
    {
        ESP_LOGI(TAG, "Entering chip deep sleep, wakeup by BOOT(GPIO%d) + screen-touch(GPIO%d) + head-touch(GPIO%d)",
                 BOOT_BUTTON_GPIO, (int)TP_INT_PIN, (int)HEAD_TOUCH_GPIO);
        StopLocalAudioPlayback();
        ESP_LOGI(TAG, "[sleep] step1: audio playback stopped");
        // 必须先停音频服务，再关 codec。否则 audio_input 任务仍在跑 AEC 并持续读麦克风：
        //  1) AudioService::ReadAudioData() 一旦发现 input 被关，会自动 EnableInput(true) 重新打开，关也白关；
        //  2) 它与关 codec 的 I2C 操作互抢会死锁（之前深睡卡死在 EnableInput(false) 的原因）。
        Application::GetInstance().GetAudioService().Stop();
        vTaskDelay(pdMS_TO_TICKS(200));   // 等 audio_input / AFE 任务退出当前处理
        ESP_LOGI(TAG, "[sleep] step1b: audio service stopped");
        if (backlight_ != nullptr) {
            backlight_->SetBrightness(0);
        }
        ESP_LOGI(TAG, "[sleep] step2: backlight off");
        // 不要在这里发 LCD 软件关屏命令（esp_lcd_panel_disp_on_off / panel_io_tx_param 0x28/0x10）——
        // 它走 QSPI panel_io，会和一直在 30fps 刷屏的 emote 渲染任务抢同一个 panel_io 而【死锁】，
        // 导致 EnterChipDeepSleep 卡死、永远走不到 esp_deep_sleep_start()。这正是深睡睡不下去的真因。
        // 反正下面 POWER_CTRL 拉高会直接切断 LCD 主电源 DSP_VCC（硬断电），软件关屏命令纯属多余。
        (void)lcd_panel_;
        (void)lcd_panel_io_;
        ESP_LOGI(TAG, "[sleep] step3-4: lcd sw-off skipped (DSP_VCC rail will be cut)");
        auto* codec = GetAudioCodec();
        if (codec != nullptr) {
            codec->EnableOutput(false);   // 关 PA/ES8311 输出
            ESP_LOGI(TAG, "[sleep] step5a: codec output off");
            // 关 ES7210 麦克风——省电大头。前面已 Stop() 音频服务，不会再被自动重新打开，也不会死锁。
            codec->EnableInput(false);
        }
        ESP_LOGI(TAG, "[sleep] step5: codec input (ES7210) off");

        // 关 IMU：深睡时它既不能唤醒也不采数据，纯耗电（1~3mA）。
        // 这里安全的原因：EnterChipDeepSleep 就是在 Dashboard 任务里调用的，
        // 而 IMU 读取也在同一个任务，不存在别的任务和它抢 I2C。
#if ESP_VOCAT_ENABLE_IMU
        if (qmi8658_ != nullptr) {
            qmi8658_->PowerDown();
        }
#endif
        ESP_LOGI(TAG, "[sleep] step6: IMU powered down");

        // 关功放：PA 高有效(AUDIO_CODEC_PA_ACTIVE_LEVEL=1)，拉低关断。
        // codec->EnableOutput(false) 不一定管到这个脚；且深睡若让它浮空可能半导通，白耗几 mA。
        gpio_reset_pin(AUDIO_CODEC_PA_PIN);
        gpio_set_direction(AUDIO_CODEC_PA_PIN, GPIO_MODE_OUTPUT);
        gpio_set_level(AUDIO_CODEC_PA_PIN, 0);
        gpio_hold_en(AUDIO_CODEC_PA_PIN);

        // RGB LED(WS2812) 数据脚拉低，避免悬空被噪声误触发点亮。
        // 注意：WS2812 即使显示全黑，芯片自身静态电流仍有约 1mA，那部分只能靠硬件断电省。
        gpio_reset_pin((gpio_num_t)BUILTIN_LED_GPIO);
        gpio_set_direction((gpio_num_t)BUILTIN_LED_GPIO, GPIO_MODE_OUTPUT);
        gpio_set_level((gpio_num_t)BUILTIN_LED_GPIO, 0);
        gpio_hold_en((gpio_num_t)BUILTIN_LED_GPIO);
        ESP_LOGI(TAG, "[sleep] step7: PA(GPIO%d) + RGB(GPIO%d) off & held",
                 (int)AUDIO_CODEC_PA_PIN, (int)BUILTIN_LED_GPIO);
        // 背光引脚：DISPLAY_BACKLIGHT_OUTPUT_INVERT=true，三极管低有效；
        // 拉高 = 背光关断，与 SetBrightness(0) 之后 LEDC 的输出方向一致。
        // 显式切成普通输出并拉高，保证 LEDC 停止后电平确定。
        gpio_reset_pin((gpio_num_t)DISPLAY_BACKLIGHT_PIN);
        gpio_set_direction((gpio_num_t)DISPLAY_BACKLIGHT_PIN, GPIO_MODE_OUTPUT);
        gpio_set_level((gpio_num_t)DISPLAY_BACKLIGHT_PIN, 1);

        // 关屏幕主电源 DSP_VCC：POWER_CTRL(GPIO46) 拉高 → Q1(AO3401A P-MOS) 截止 → LCD 面板断电省电。
        // 触摸 IC 的 TP_VCC 直连 MCU_3V3（不受此电源控制），断电后触摸屏仍可产生 TP_INT 唤醒。
        gpio_set_direction((gpio_num_t)POWER_CTRL, GPIO_MODE_OUTPUT);
        gpio_set_level((gpio_num_t)POWER_CTRL, 1);
        ESP_LOGI(TAG, "POWER_CTRL GPIO%d driven HIGH (LCD rail OFF for deep sleep)", POWER_CTRL);

        // 锁住背光(GPIO44) + 电源控制(GPIO46) 引脚深睡期间的电平。
        gpio_hold_en((gpio_num_t)DISPLAY_BACKLIGHT_PIN);
        gpio_hold_en((gpio_num_t)POWER_CTRL);
        gpio_deep_sleep_hold_en();

        // ---- 深睡唤醒源配置 ----
        // 旧配置有三处问题，任一处都会让 esp_deep_sleep_start() 被 sleep-reject、芯片根本睡不下去：
        //   1) GPIO2 触摸唤醒：本板 sleep-channel benchmark 卡死在 4194303，阈值为废值 → 唤醒源恒激活；
        //   2) EXT1 含 IMU_INT(GPIO39)：ESP32-S3 的 EXT1 只支持 RTC GPIO(0~21)，GPIO39 非法；
        //   3) EXT1 用 ANY_HIGH，但 BOOT/TP_INT 都是低有效、且 BOOT 被上拉为高 → 进深睡瞬间即满足高电平 → 立即 reject。
        // 修正：暂不挂 GPIO2 触摸唤醒；EXT1 仅用 RTC 合法的 BOOT(GPIO0)+TP_INT(GPIO4)，改 ANY_LOW（按下/触摸拉低才唤醒）。

        // ===== 唤醒源：GPIO2 铜箔走 touch；BOOT + 屏幕触摸(TP_INT) 走 EXT1 =====
        // GPIO2(H1) 铜箔触摸唤醒：内部带安全网——sleep benchmark 若仍无效会自动放弃、不拖累深睡。
        ConfigureHeadTouchWakeup();

        // EXT1: BOOT(GPIO0) + 屏幕触摸 TP_INT(GPIO4)，均低有效(ANY_LOW)，保持上拉、空闲为高。
        // 屏幕主电源 DSP_VCC 虽被关，但 TP_VCC 直连 MCU_3V3，触摸 IC 深睡仍供电，TP_INT 可用。
        uint64_t wakeup_mask = (1ULL << BOOT_BUTTON_GPIO) |
                               (1ULL << TP_INT_PIN);
        ESP_ERROR_CHECK(rtc_gpio_pullup_en(BOOT_BUTTON_GPIO));
        ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(BOOT_BUTTON_GPIO));
        ESP_ERROR_CHECK(rtc_gpio_pullup_en(TP_INT_PIN));
        ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(TP_INT_PIN));
        ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup(wakeup_mask, ESP_EXT1_WAKEUP_ANY_LOW));
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_deep_sleep_start();
    }

    static void LocalAudioTask(void* arg)
    {
        auto* self = static_cast<EspVocat*>(arg);
        while (true) {
            std::vector<int16_t>* pcm = nullptr;
            if (xQueueReceive(self->local_audio_queue_, &pcm, portMAX_DELAY) != pdTRUE || pcm == nullptr) {
                continue;
            }
            if (self->local_media_mode_.load(std::memory_order_relaxed) &&
                !self->local_audio_stop_.load(std::memory_order_relaxed)) {
                MarkUserActivity();
                std::lock_guard<std::mutex> lock(self->local_audio_mutex_);
                auto* codec = self->GetAudioCodec();
                if (codec != nullptr) {
                    codec->EnableOutput(true);
                    codec->OutputData(*pcm);
                }
            }
            delete pcm;
        }
    }

    void InitializeLocalMediaAudio()
    {
        local_audio_queue_ = xQueueCreate(8, sizeof(std::vector<int16_t>*));
        if (local_audio_queue_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create local audio queue");
            return;
        }
        xTaskCreatePinnedToCore(LocalAudioTask, "local_audio", 4 * 1024,
                                this, 5, &local_audio_task_handle_, 0);
    }

    bool EnqueueLocalPcm(const uint8_t* data, size_t size)
    {
        if (local_audio_queue_ == nullptr || data == nullptr || size == 0 || (size & 1) != 0) {
            return false;
        }
        auto* pcm = new std::vector<int16_t>(size / sizeof(int16_t));
        memcpy(pcm->data(), data, size);
        if (xQueueSend(local_audio_queue_, &pcm, pdMS_TO_TICKS(1000)) != pdTRUE) {
            delete pcm;
            return false;
        }
        return true;
    }

    static esp_err_t LocalMediaRootHandler(httpd_req_t* req)
    {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, kLocalMediaHtml, HTTPD_RESP_USE_STRLEN);
    }

    static esp_err_t LocalMediaStatusHandler(httpd_req_t* req)
    {
        auto* self = static_cast<EspVocat*>(req->user_ctx);
        const char* mode = "XIAOZHI";
        if (self->local_media_mode_.load(std::memory_order_relaxed)) {
            mode = "WEB MEDIA";
        } else if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            mode = "BUSY";
        }
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "{\"mode\":\"%s\",\"image\":\"%dx%d RGB565\",\"audio\":\"%dHz 16bit mono PCM\"}",
                 mode,
                 DISPLAY_WIDTH, DISPLAY_HEIGHT, AUDIO_OUTPUT_SAMPLE_RATE);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, buf);
    }

    static esp_err_t LocalMediaImageHandler(httpd_req_t* req)
    {
        auto* self = static_cast<EspVocat*>(req->user_ctx);
        if (!self->local_media_mode_.load(std::memory_order_relaxed)) {
            SendHttpText(req, "409 Conflict", "right-swipe device to WEB MEDIA first");
            return ESP_OK;
        }

        constexpr size_t expected_size = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        std::vector<uint8_t> body;
        if (!ReceiveHttpBody(req, body, expected_size)) {
            SendHttpText(req, "400 Bad Request", "invalid image body");
            return ESP_OK;
        }
        if (body.size() != expected_size) {
            SendHttpText(req, "400 Bad Request", "image must be 360x360 RGB565");
            return ESP_OK;
        }

#if CONFIG_USE_EMOTE_GEN_PLAYER
        if (self->display_ == nullptr) {
            SendHttpText(req, "500 Internal Server Error", "display image failed");
            return ESP_OK;
        }
        auto* emote_display = static_cast<emote::EmoteGenPlayerDisplay*>(self->display_);
        emote_display->SetAnimationVisible(false);
        if (!emote_display->ShowRgb565Image(std::move(body), DISPLAY_WIDTH, DISPLAY_HEIGHT)) {
            SendHttpText(req, "500 Internal Server Error", "display image failed");
            return ESP_OK;
        }
        SendHttpText(req, nullptr, "image ok");
#else
        SendHttpText(req, "500 Internal Server Error", "emote display not enabled");
#endif
        return ESP_OK;
    }

    static esp_err_t LocalMediaAudioHandler(httpd_req_t* req)
    {
        auto* self = static_cast<EspVocat*>(req->user_ctx);
        if (!self->local_media_mode_.load(std::memory_order_relaxed)) {
            SendHttpText(req, "409 Conflict", "right-swipe device to WEB MEDIA first");
            return ESP_OK;
        }

        std::vector<uint8_t> body;
        if (!ReceiveHttpBody(req, body, AUDIO_OUTPUT_SAMPLE_RATE * sizeof(int16_t))) {
            SendHttpText(req, "400 Bad Request", "invalid audio body");
            return ESP_OK;
        }
        if ((body.size() & 1) != 0) {
            SendHttpText(req, "400 Bad Request", "audio must be 16bit PCM");
            return ESP_OK;
        }

        self->local_audio_stop_.store(false, std::memory_order_relaxed);
        if (!self->EnqueueLocalPcm(body.data(), body.size())) {
            SendHttpText(req, "503 Service Unavailable", "audio queue full");
            return ESP_OK;
        }
        SendHttpText(req, nullptr, "audio ok");
        return ESP_OK;
    }

    static esp_err_t LocalMediaAudioStopHandler(httpd_req_t* req)
    {
        auto* self = static_cast<EspVocat*>(req->user_ctx);
        self->StopLocalAudioPlayback();
        SendHttpText(req, nullptr, "audio stopped");
        return ESP_OK;
    }

    static esp_err_t LocalMediaDisplayFaceHandler(httpd_req_t* req)
    {
        auto* self = static_cast<EspVocat*>(req->user_ctx);
        if (!self->local_media_mode_.load(std::memory_order_relaxed)) {
            SendHttpText(req, "409 Conflict", "right-swipe device to WEB MEDIA first");
            return ESP_OK;
        }
#if CONFIG_USE_EMOTE_GEN_PLAYER
        if (self->display_ == nullptr) {
            SendHttpText(req, "500 Internal Server Error", "display not ready");
            return ESP_OK;
        }
        auto* emote_display = static_cast<emote::EmoteGenPlayerDisplay*>(self->display_);
        emote_display->SetAnimationVisible(true);
        SendHttpText(req, nullptr, "face ok");
#else
        SendHttpText(req, "500 Internal Server Error", "emote display not enabled");
#endif
        return ESP_OK;
    }

    void InitializeLocalMediaServer()
    {
        if (local_media_server_ != nullptr) {
            return;
        }
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 8080;
        config.ctrl_port = 32770;
        config.max_uri_handlers = 8;
        config.stack_size = 8192;

        esp_err_t ret = httpd_start(&local_media_server_, &config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to start local media HTTP server: %s", esp_err_to_name(ret));
            return;
        }

        httpd_uri_t root_uri = {};
        root_uri.uri = "/";
        root_uri.method = HTTP_GET;
        root_uri.handler = LocalMediaRootHandler;
        root_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &root_uri);

        httpd_uri_t status_uri = {};
        status_uri.uri = "/status";
        status_uri.method = HTTP_GET;
        status_uri.handler = LocalMediaStatusHandler;
        status_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &status_uri);

        httpd_uri_t image_uri = {};
        image_uri.uri = "/image";
        image_uri.method = HTTP_POST;
        image_uri.handler = LocalMediaImageHandler;
        image_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &image_uri);

        httpd_uri_t audio_uri = {};
        audio_uri.uri = "/audio";
        audio_uri.method = HTTP_POST;
        audio_uri.handler = LocalMediaAudioHandler;
        audio_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &audio_uri);

        httpd_uri_t audio_stop_uri = {};
        audio_stop_uri.uri = "/audio/stop";
        audio_stop_uri.method = HTTP_POST;
        audio_stop_uri.handler = LocalMediaAudioStopHandler;
        audio_stop_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &audio_stop_uri);

        httpd_uri_t display_face_uri = {};
        display_face_uri.uri = "/display/face";
        display_face_uri.method = HTTP_POST;
        display_face_uri.handler = LocalMediaDisplayFaceHandler;
        display_face_uri.user_ctx = this;
        httpd_register_uri_handler(local_media_server_, &display_face_uri);

        ESP_LOGI(TAG, "Local media HTTP server started: http://<device-ip>:8080");
    }

    void EnterLocalMediaMode()
    {
        auto& app = Application::GetInstance();
        auto state = app.GetDeviceState();

        if (local_media_mode_.load(std::memory_order_relaxed)) {
            return;  // already in local media mode
        }
        if (state != kDeviceStateIdle) {
            ESP_LOGW(TAG, "Ignore enter local media while state=%d", static_cast<int>(state));
            if (display_ != nullptr) {
                display_->ShowNotification("BUSY", 2000);
            }
            return;
        }

        local_media_mode_.store(true, std::memory_order_relaxed);
        local_audio_stop_.store(false, std::memory_order_relaxed);
        app.GetAudioService().EnableWakeWordDetection(false);
        if (display_ != nullptr) {
#if CONFIG_USE_EMOTE_GEN_PLAYER
            auto* emote_display = static_cast<emote::EmoteGenPlayerDisplay*>(display_);
            emote_display->SetAnimationVisible(false);
            auto ip = WifiManager::GetInstance().GetIpAddress();
            std::string url = ip.empty() ? "WEB MEDIA\nWaiting for WiFi IP\nPort: 8080"
                                         : "WEB MEDIA\nhttp://" + ip + ":8080";
            emote_display->ShowCenterText(url.c_str());
            std::string log_url = ip.empty() ? "waiting for WiFi IP" : "http://" + ip + ":8080";
            ESP_LOGI(TAG, "Local media page: %s", log_url.c_str());
#endif
            display_->SetStatus("WEB MEDIA");
            display_->SetChatMessage("system", "WEB MEDIA");
            display_->ShowNotification("WEB MEDIA", 2000);
        }
        ESP_LOGI(TAG, "Mode switched to local media");
    }

    void ExitLocalMediaMode()
    {
        auto& app = Application::GetInstance();
        if (!local_media_mode_.load(std::memory_order_relaxed)) {
            return;  // already in xiaozhi mode
        }
        local_media_mode_.store(false, std::memory_order_relaxed);
        StopLocalAudioPlayback();
        if (display_ != nullptr) {
#if CONFIG_USE_EMOTE_GEN_PLAYER
            auto* emote_display = static_cast<emote::EmoteGenPlayerDisplay*>(display_);
            emote_display->ShowCenterText("");
            emote_display->SetAnimationVisible(true);
#endif
            display_->SetChatMessage("system", "");
            display_->SetStatus(Lang::Strings::STANDBY);
            display_->ShowNotification("XIAOZHI", 2000);
        }
        app.GetAudioService().EnableWakeWordDetection(true);
        ESP_LOGI(TAG, "Mode switched to xiaozhi");
    }

    void InitializeCharge()
    {
        charge_ = new Charge(i2c_bus_, 0x55);
        xTaskCreatePinnedToCore(Charge::TaskFunction, "batterydecTask", 3 * 1024, charge_, 6, &charge_task_handle_, 0);
    }

    // 6 轴 IMU (QMI8658C) 初始化：先在 0x6B 探 WHO_AM_I=0x05，失败再试 0x6A。
    void InitializeImu()
    {
        const uint8_t candidates[2] = {0x6B, 0x6A};
        for (uint8_t addr : candidates) {
            auto* imu = new Qmi8658(i2c_bus_, addr);
            imu->SetAddrHint(addr);
            if (imu->Probe()) {
                if (imu->Init()) {
                    qmi8658_ = imu;
                    ESP_LOGI(TAG, "QMI8658 ready at 0x%02X", addr);
                    return;
                }
            }
            delete imu;
        }
        ESP_LOGW(TAG, "QMI8658 not detected at 0x6A/0x6B, IMU disabled");
        qmi8658_ = nullptr;
    }

    void StartImuTask()
    {
        if (qmi8658_ != nullptr && imu_task_handle_ == nullptr) {
            xTaskCreatePinnedToCore(Qmi8658::TaskFunction, "imu_task", 3 * 1024,
                                    qmi8658_, 1, &imu_task_handle_, 0);
        }
    }

    void InitializeImuWoM()
    {
        if (qmi8658_ == nullptr) {
            ESP_LOGW(TAG, "QMI8658 not available, WoM disabled");
            return;
        }

        if (!qmi8658_->InitWoM()) {
            ESP_LOGW(TAG, "QMI8658 WoM initialization failed");
            return;
        }

        const gpio_config_t imu_int_cfg = {
            .pin_bit_mask = (1ULL << IMU_INT_PIN),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_POSEDGE,
        };
        gpio_config(&imu_int_cfg);
        gpio_isr_handler_add(IMU_INT_PIN, qmi8658_isr_handler, nullptr);
        ESP_LOGI(TAG, "QMI8658 WoM interrupt configured on GPIO%d", IMU_INT_PIN);

        xTaskCreatePinnedToCore([](void *arg) {
            EspVocat* self = static_cast<EspVocat*>(arg);
            while (true) {
                if (g_wom_triggered) {
                    g_wom_triggered = false;
                    
                    // WoM 中断已经触发，直接处理，不需要再读 I2C 确认
                    ESP_LOGI(TAG, ">>> QMI8658 WoM 摇晃/运动 触发! <<<");
                    MarkUserActivity();

                    auto& app = Application::GetInstance();
                    // 只在 Idle 状态显示摇晃表情，其他状态（对话、网络显示、播放音乐）不处理
                    if (app.GetDeviceState() == kDeviceStateIdle && !self->local_media_mode_.load(std::memory_order_relaxed)) {
                        if (self->display_ != nullptr) {
                            self->display_->SetEmotion("panic");
                            self->display_->ShowNotification("摇晃检测!", 1500);
                        }
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(50));
            }
        }, "imu_wom_task", 2048, this, 4, nullptr, 0);
    }

    // 仪表盘任务：只在 kDeviceStateIdle 时把电池 + IMU 数据写到聊天区。
    // 进入对话后不再 push，应用层的状态切换会自动清掉这条 system message。
    static void DashboardTaskFunction(void *pv)
    {
        EspVocat* self = static_cast<EspVocat*>(pv);
        // 启动稍等一会，让 SetupUI 先跑完。
        vTaskDelay(pdMS_TO_TICKS(2000));
        DeviceState last_state = kDeviceStateUnknown;
        char last_screen_text[192] = "";
        char last_battery_text[48] = "";
        bool shake_panic_active = false;
        int64_t last_shake_us = 0;
        int64_t last_panic_emote_us = 0;
        int64_t last_dashboard_update_us = 0;
        int64_t last_imu_update_us = 0;
        bool have_last_imu_sample = false;
        float last_ax = 0;
        float last_ay = 0;
        float last_az = 0;
        while (true) {
            auto state = Application::GetInstance().GetDeviceState();
            if (self->local_media_mode_.load(std::memory_order_relaxed)) {
                shake_panic_active = false;
                have_last_imu_sample = false;
                last_state = state;
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            int64_t now_us = esp_timer_get_time();
            int64_t last_activity_us = last_user_activity_us.load(std::memory_order_relaxed);
            if (last_activity_us == 0) {
                MarkUserActivity();
                last_activity_us = now_us;
            }
            if (state == kDeviceStateIdle &&
                now_us - last_activity_us >= AUTO_DEEP_SLEEP_TIMEOUT_US) {
                self->EnterChipDeepSleep();
            }

#if ESP_VOCAT_ENABLE_IMU
            // ===== 触摸即锁：每次触摸 ISR/事件都会把 IMU 屏蔽到 now+5s。 =====
            //   IsImuAllowedNow() 同时检查：
            //     - TP_INT 当前不在低（没在按）
            //     - now >= touch_imu_block_until_us（距上次触摸 >= 5 秒）
            //   再叠加：state==Idle、上次 IMU 读 >= 1500ms、Qmi8658::Update 内部 5ms try-lock。
            //   任何点击/滑动期间 IMU 直接被锁死，绝不抢 I2C。
            if (self->qmi8658_ != nullptr &&
                state == kDeviceStateIdle &&
                IsImuAllowedNow() &&
                now_us - last_imu_update_us >= 1500000) {
                self->qmi8658_->Update();
                last_imu_update_us = now_us;
            }
#endif

            // 数据快照 
            uint16_t soc = 0;
            int16_t current_ma = 0;
            bool batt_ok = false;
            if (self->charge_ && self->charge_->IsValid()) {
                soc   = self->charge_->GetSocPercent();
                current_ma = self->charge_->GetCurrentMa();
                batt_ok = true;
            }

#if CONFIG_USE_EMOTE_GEN_PLAYER
            char battery_text[48];
            if (batt_ok) {
                const char* icon = "[    ]";
                if (soc >= 80) {
                    icon = "[||||]";
                } else if (soc >= 60) {
                    icon = "[||| ]";
                } else if (soc >= 40) {
                    icon = "[||  ]";
                } else if (soc >= 20) {
                    icon = "[|   ]";
                }
                bool charging = current_ma > 0;
                snprintf(battery_text, sizeof(battery_text), "%s%s %u%%",
                         charging ? "CHG " : "", icon, static_cast<unsigned>(soc));
            } else {
                snprintf(battery_text, sizeof(battery_text), "[----] --%%");
            }
            if (self->display_ != nullptr && strcmp(last_battery_text, battery_text) != 0) {
                static_cast<emote::EmoteGenPlayerDisplay*>(self->display_)->SetBatteryText(battery_text);
                ESP_LOGI(TAG, "Battery display: %s", battery_text);
                strncpy(last_battery_text, battery_text, sizeof(last_battery_text) - 1);
                last_battery_text[sizeof(last_battery_text) - 1] = '\0';
            }
#endif

#if ESP_VOCAT_ENABLE_IMU
            float ax=0, ay=0, az=0, gx=0, gy=0, gz=0, tc=0;
            bool imu_ok = false;
            bool imu_raw_zero = false;
            bool imu_single_fallback = false;
            if (self->qmi8658_ && self->qmi8658_->IsValid()) {
                ax = self->qmi8658_->Ax();
                ay = self->qmi8658_->Ay();
                az = self->qmi8658_->Az();
                gx = self->qmi8658_->Gx();
                gy = self->qmi8658_->Gy();
                gz = self->qmi8658_->Gz();
                tc = self->qmi8658_->TempC();
                imu_raw_zero = self->qmi8658_->RawZero();
                imu_single_fallback = self->qmi8658_->SingleRegFallbackUsed();
                imu_ok = true;
            }
#endif

#if ESP_VOCAT_ENABLE_IMU
            if (self->display_ && imu_ok && !imu_raw_zero) {
                float accel_mag = std::sqrt(ax * ax + ay * ay + az * az);
                float gyro_mag = std::sqrt(gx * gx + gy * gy + gz * gz);
                float accel_delta = have_last_imu_sample
                                  ? std::sqrt((ax - last_ax) * (ax - last_ax) +
                                              (ay - last_ay) * (ay - last_ay) +
                                              (az - last_az) * (az - last_az))
                                  : 0.0f;
                bool shake_state = state == kDeviceStateIdle && IsImuAllowedNow();
                bool shaking = std::fabs(accel_mag - 1.0f) > 0.25f ||
                               accel_delta > 0.12f ||
                               gyro_mag > 45.0f;
                if (shake_state && shaking) {
                    last_shake_us = now_us;
                    if (!shake_panic_active || now_us - last_panic_emote_us > 1000000) {
                        self->display_->SetEmotion("panic");
                        last_panic_emote_us = now_us;
                    }
                    if (!shake_panic_active) {
                        shake_panic_active = true;
                        ESP_LOGI(TAG, "Shake detected: accel=%.2fg delta=%.2fg gyro=%.0fdps",
                                 accel_mag, accel_delta, gyro_mag);
                    }
                } else if (shake_panic_active && (!shake_state || now_us - last_shake_us > 1500000)) {
                    if (shake_state) {
                        self->display_->SetEmotion("neutral");
                    }
                    shake_panic_active = false;
                    ESP_LOGI(TAG, "Shake stopped");
                }
                last_ax = ax;
                last_ay = ay;
                last_az = az;
                have_last_imu_sample = true;
            } else {
                if (shake_panic_active && state == kDeviceStateIdle && self->display_) {
                    self->display_->SetEmotion("neutral");
                    shake_panic_active = false;
                } else if (shake_panic_active) {
                    shake_panic_active = false;
                }
                have_last_imu_sample = false;
            }
#endif

            if (last_state != kDeviceStateIdle && state == kDeviceStateIdle && self->display_) {
                self->display_->ClearChatMessages();
                last_screen_text[0] = '\0';
            }

            // 仅 idle 时刷新屏幕
            if (state == kDeviceStateIdle && self->display_ && now_us - last_dashboard_update_us >= 500000) {
                last_dashboard_update_us = now_us;
                char buf[192];
                int n = 0;
#if ESP_VOCAT_ENABLE_IMU
                if (imu_ok && !imu_raw_zero) {
                    n += snprintf(buf + n, sizeof(buf) - n,
                                  "IMU%s\n"
                                  "ACC %+4.2f %+4.2f %+4.2fg\n"
                                  "GYR %+4.0f %+4.0f %+4.0f dps",
                                  imu_single_fallback ? "*" : "",
                                  ax, ay, az, gx, gy, gz);
                } else if (imu_ok && imu_raw_zero) {
                    n += snprintf(buf + n, sizeof(buf) - n,
                                  "QMI8658: RAW=0\n"
                                  "check STATUS log");
                } else {
                    n += snprintf(buf + n, sizeof(buf) - n, "IMU: no data");
                }
#endif
                if (n > 0 && strcmp(last_screen_text, buf) != 0) {
                    self->display_->SetChatMessage("system", buf);
                    strncpy(last_screen_text, buf, sizeof(last_screen_text) - 1);
                    last_screen_text[sizeof(last_screen_text) - 1] = '\0';
                }
            } else if (last_state == kDeviceStateIdle && state != kDeviceStateIdle) {
                // 离开 idle 时立刻清掉，避免和对话气泡共存一帧。
                if (self->display_) self->display_->SetChatMessage("system", "");
                last_screen_text[0] = '\0';
            }
            last_state = state;
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }

    void InitializeDashboard()
    {
        xTaskCreatePinnedToCore(DashboardTaskFunction, "dashboard", 4 * 1024,
                                this, 3, &dashboard_task_handle_, 0);
    }

    void InitializeCst816sTouchPad()
    {
        if (!LockI2cBus(pdMS_TO_TICKS(2000))) {
            ESP_LOGW(TAG, "Touch I2C scan skipped: bus busy");
            cst816s_ = nullptr;
            return;
        }
        // 先扫描 I2C 总线，打印所有能响应的 7-bit 地址，便于确认触摸 IC 真实存在及地址。
        // 注意：扫描范围与 Arduino I2C Scanner 对齐到 0x01..0x7F，不要提前截到 0x77。
        ESP_LOGI(TAG, "I2C scan start");
        for (uint8_t addr = 0x01; addr < 0x80; ++addr) {
            if (i2c_master_probe(i2c_bus_, addr, 50) == ESP_OK) {
                ESP_LOGI(TAG, "  found device at 0x%02X", addr);
            }
        }
        ESP_LOGI(TAG, "I2C scan end");

        // 尝试常见触摸 IC 地址；只有 probe ACK + 能正常读一字节寄存器才算真实触摸芯片，
        // 避免 10-bit 保留地址或非寄存器协议器件被误当成触摸后刷屏。
        // 这块小八板已知 I2C 共用音频总线，扫描结果含 0x51/0x7E 这两个未知地址，一并加进来由 chip ID 判断。
        const uint8_t tp_addr_candidates[] = { 0x15, 0x38, 0x2E, 0x5D, 0x51, 0x7E };
        uint8_t tp_addr = 0;
        for (uint8_t c : tp_addr_candidates) {
            if (i2c_master_probe(i2c_bus_, c, 100) != ESP_OK) {
                continue;
            }
            // 二次校验：临时挂个 device handle，尝试读寄存器 0x00 和 CST 系列 chip ID 寄存器 0xA7。
            i2c_device_config_t probe_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = c,
                .scl_speed_hz = 400 * 1000,
                .scl_wait_us = 0,
                .flags = { .disable_ack_check = 0 },
            };
            i2c_master_dev_handle_t probe_dev = nullptr;
            if (i2c_master_bus_add_device(i2c_bus_, &probe_cfg, &probe_dev) != ESP_OK) {
                continue;
            }
            uint8_t reg0 = 0x00, data0 = 0;
            esp_err_t r0 = i2c_master_transmit_receive(probe_dev, &reg0, 1, &data0, 1, 100);
            uint8_t regid = 0xA7, chip_id = 0;
            esp_err_t rid = i2c_master_transmit_receive(probe_dev, &regid, 1, &chip_id, 1, 100);
            i2c_master_bus_rm_device(probe_dev);
            if (r0 != ESP_OK) {
                ESP_LOGW(TAG, "Addr 0x%02X ACKed probe but rejected reg read (%s); skip",
                         c, esp_err_to_name(r0));
                continue;
            }
            // 只接受 CST816 系合法 chip ID (0xB4..0xB7) 或常用扩展值；其它视为非触摸 (RTC/EEPROM 等)。
            bool chip_id_ok = (rid == ESP_OK) &&
                              (chip_id == 0xB4 || chip_id == 0xB5 ||
                               chip_id == 0xB6 || chip_id == 0xB7 || chip_id == 0xB8);
            ESP_LOGI(TAG, "Addr 0x%02X reg0x00=0x%02X reg0xA7=%s 0x%02X %s",
                     c, data0,
                     rid == ESP_OK ? "" : "(read failed)",
                     rid == ESP_OK ? chip_id : 0,
                     chip_id_ok ? "[CST touch]" : "[not CST, skip]");
            if (!chip_id_ok) {
                continue;
            }
            tp_addr = c;
            break;
        }
        UnlockI2cBus();

        if (tp_addr == 0) {
            ESP_LOGW(TAG, "Touch IC not detected on I2C, touch disabled");
            cst816s_ = nullptr;
            // 硬件级诊断：即便 I2C 上没认到 CST，仍然守住 TP_INT (GPIO4) 物理电平。
            // 用户按屏幕时如果触摸 IC 活着，会把 INT 拉低；不活就一直保持上拉高电平。
            // 没有 I2C 触摸 IC 时拿不到坐标，无法判断左右滑动；此处用每次 INT 下降沿
            // 把"进入/退出 WEB MEDIA"做成切换，方便仅靠 GPIO4 也能调试本地媒体功能。
            const gpio_config_t diag_int_cfg = {
                .pin_bit_mask = (1ULL << TP_PIN_NUM_INT),
                .mode = GPIO_MODE_INPUT,
                .pull_up_en = GPIO_PULLUP_ENABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            gpio_config(&diag_int_cfg);
            xTaskCreatePinnedToCore([](void *arg) {
                auto* self = static_cast<EspVocat*>(arg);
                int last = gpio_get_level(TP_PIN_NUM_INT);
                int64_t last_toggle_us = 0;
                while (true) {
                    int level = gpio_get_level(TP_PIN_NUM_INT);
                    if (last == 1 && level == 0) {
                        MarkTouchActivity();
                        int64_t now_us = esp_timer_get_time();
                        if (now_us - last_toggle_us > 500000) {
                            if (self != nullptr) {
                                if (self->local_media_mode_.load(std::memory_order_relaxed)) {
                                    ESP_LOGI(TAG, "TP_INT GPIO%d touch -> exit WEB MEDIA", TP_PIN_NUM_INT);
                                    self->RequestExitLocalMediaMode();
                                } else {
                                    ESP_LOGI(TAG, "TP_INT GPIO%d touch -> enter WEB MEDIA", TP_PIN_NUM_INT);
                                    self->RequestEnterLocalMediaMode();
                                }
                            }
                            last_toggle_us = now_us;
                        }
                    }
                    last = level;
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
            }, "tp_int_diag", 2048, this, 2, &touch_task_handle_, 0);
            return;
        }

        ESP_LOGI(TAG, "Touch IC detected at 0x%02X", tp_addr);
        cst816s_ = new Cst816s(i2c_bus_, tp_addr);

        xTaskCreatePinnedToCore(touch_event_task, "touch_task", 4 * 1024, cst816s_, 5, &touch_task_handle_, 1);

        const gpio_config_t int_gpio_config = {
            .pin_bit_mask = (1ULL << TP_PIN_NUM_INT),
            .mode = GPIO_MODE_INPUT,
            // .intr_type = GPIO_INTR_NEGEDGE
            .intr_type = GPIO_INTR_ANYEDGE
        };
        gpio_config(&int_gpio_config);
        gpio_install_isr_service(0);
        gpio_intr_enable(TP_PIN_NUM_INT);
        gpio_isr_handler_add(TP_PIN_NUM_INT, EspVocat::touch_isr_callback, cst816s_);
    }

    void InitializeSpi()
    {
        const spi_bus_config_t bus_config = TAIJIPI_ST77916_PANEL_BUS_QSPI_CONFIG(QSPI_PIN_NUM_LCD_PCLK,
                                                                                  QSPI_PIN_NUM_LCD_DATA0,
                                                                                  QSPI_PIN_NUM_LCD_DATA1,
                                                                                  QSPI_PIN_NUM_LCD_DATA2,
                                                                                  QSPI_PIN_NUM_LCD_DATA3,
                                                                                  QSPI_LCD_H_RES * 80 * sizeof(uint16_t));
        ESP_ERROR_CHECK(spi_bus_initialize(QSPI_LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));
    }

    void InitializeSt77916Display(uint8_t pcb_version)
    {

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        const esp_lcd_panel_io_spi_config_t io_config = ST77916_PANEL_IO_QSPI_CONFIG(QSPI_PIN_NUM_LCD_CS, NULL, NULL);
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)QSPI_LCD_HOST, &io_config, &panel_io));
        st77916_vendor_config_t vendor_config = {
            .init_cmds = vendor_specific_init_yysj,
            .init_cmds_size = sizeof(vendor_specific_init_yysj) / sizeof(st77916_lcd_init_cmd_t),
            .flags = {
                .use_qspi_interface = 1,
            },
        };
        const esp_lcd_panel_dev_config_t panel_config = {
            .reset_gpio_num = QSPI_PIN_NUM_LCD_RST,
            .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = QSPI_LCD_BIT_PER_PIXEL,
            .flags = {
                .reset_active_high = pcb_version,
            },
            .vendor_config = &vendor_config,
        };
        ESP_ERROR_CHECK(esp_lcd_new_panel_st77916(panel_io, &panel_config, &panel));
        lcd_panel_ = panel;
        lcd_panel_io_ = panel_io;

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_disp_on_off(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

#if CONFIG_USE_EMOTE_GEN_PLAYER
        display_ = new emote::EmoteGenPlayerDisplay(panel, panel_io, DISPLAY_WIDTH, DISPLAY_HEIGHT, "assets");
#elif CONFIG_USE_EMOTE_MESSAGE_STYLE
        display_ = new emote::EmoteDisplay(panel, panel_io, DISPLAY_WIDTH, DISPLAY_HEIGHT);
#else
        display_ = new SpiLcdDisplay(panel_io, panel,
            DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
#endif
        // 关键：GPIO44 在 IO_MUX 默认是 U0RXD（console RX），不 reset 的话 LEDC 的 PWM 信号
        // 通过 GPIO matrix 走过去也可能因为 IO_MUX 仍指向 UART 而打不到引脚上。先 reset 回普通 GPIO。
        gpio_reset_pin(DISPLAY_BACKLIGHT_PIN);
        gpio_set_direction(DISPLAY_BACKLIGHT_PIN, GPIO_MODE_OUTPUT);
        // 上电点亮诊断：先静态拉高/拉低各 1.5s，肉眼即可判断 BL 极性，结果会写进日志。
        ESP_LOGI(TAG, "BL diag: drive %d HIGH for 1.5s", DISPLAY_BACKLIGHT_PIN);
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(1500));
        ESP_LOGI(TAG, "BL diag: drive %d LOW for 1.5s", DISPLAY_BACKLIGHT_PIN);
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(1500));
        ESP_LOGI(TAG, "BL diag: drive %d HIGH again, then hand over to PWM", DISPLAY_BACKLIGHT_PIN);
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, 1);

        backlight_ = new PwmBacklight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        backlight_->RestoreBrightness();
    }

    void InitializeSdCard()
    {
        ESP_LOGI(TAG, "SD init: CS=%d SCLK=%d MOSI=%d MISO=%d host=%d",
                 SD_SS, SD_SCK, SD_MOSI, SD_MISO, SD_SPI_HOST);

        sdmmc_host_t host = SDSPI_HOST_DEFAULT();
        host.slot = SD_SPI_HOST;
        host.max_freq_khz = 10000;

        spi_bus_config_t bus_cfg = {
            .mosi_io_num = SD_MOSI,
            .miso_io_num = SD_MISO,
            .sclk_io_num = SD_SCK,
            .quadwp_io_num = GPIO_NUM_NC,
            .quadhd_io_num = GPIO_NUM_NC,
            .max_transfer_sz = 4000,
        };

        esp_err_t ret = spi_bus_initialize((spi_host_device_t)SD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "SD SPI bus init failed: %s", esp_err_to_name(ret));
            return;
        }

        sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
        slot_config.gpio_cs = SD_SS;
        slot_config.host_id = (spi_host_device_t)SD_SPI_HOST;

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 5,
            .allocation_unit_size = 16 * 1024,
            .disk_status_check_enable = false,
        };

        ret = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot_config, &mount_config, &sd_card_);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(ret));
            sd_card_ = nullptr;
            return;
        }

        sdmmc_card_print_info(stdout, sd_card_);
        ESP_LOGI(TAG, "SD mounted at %s", SD_MOUNT_POINT);

        const char* path = SD_MOUNT_POINT "/vocat_sd_test.txt";
        FILE* f = fopen(path, "w");
        if (f == nullptr) {
            ESP_LOGW(TAG, "SD test open for write failed: %s", path);
            return;
        }
        fprintf(f, "ESP-VoCat SD test OK\n");
        fclose(f);

        char line[64] = {0};
        f = fopen(path, "r");
        if (f == nullptr) {
            ESP_LOGW(TAG, "SD test open for read failed: %s", path);
            return;
        }
        if (fgets(line, sizeof(line), f) != nullptr) {
            line[strcspn(line, "\r\n")] = '\0';
            ESP_LOGI(TAG, "SD test read: %s", line);
        }
        fclose(f);
    }

    // POWER_CTRL 是小八板上 LCD / BL 升压电源的低有效使能；必须在 LCD/BL 初始化前先拉低，
    // 否则 BL 升压电路一直处于关断状态，再怎么驱动 GPIO44 也点不亮屏幕。
    void InitializePowerRails()
    {
        gpio_config_t power_gpio_config = {
            .pin_bit_mask = (BIT64(POWER_CTRL)),
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&power_gpio_config));
        gpio_set_level(POWER_CTRL, 0);  // 低有效：0 = 电源使能
        ESP_LOGI(TAG, "POWER_CTRL GPIO%d driven LOW (active-low rail enabled)", POWER_CTRL);
    }

    void InitializeButtons()
    {
        boot_button_.OnClick([this]() {
            MarkUserActivity();
            auto &app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                ESP_LOGI(TAG, "Boot button pressed, enter WiFi configuration mode");
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

#ifdef CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
    void InitializeCamera() {
        esp_video_init_usb_uvc_config_t usb_uvc_config = {
            .uvc = {
                .uvc_dev_num = 1,
                .task_stack = 4096,
                .task_priority = 5,
                .task_affinity = -1,
            },
            .usb = {
                .init_usb_host_lib = true,
                .task_stack = 4096,
                .task_priority = 5,
                .task_affinity = -1,
            },
        };

        esp_video_init_config_t video_config = {
            .usb_uvc = &usb_uvc_config,
        };

        camera_ = new EspVideo(video_config);
    }
#endif // CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE

public:
    ~EspVocat() {
        // Stop tasks
        if (dashboard_task_handle_ != nullptr) {
            vTaskDelete(dashboard_task_handle_);
        }
        if (imu_task_handle_ != nullptr) {
            vTaskDelete(imu_task_handle_);
        }
        if (charge_task_handle_ != nullptr) {
            vTaskDelete(charge_task_handle_);
        }
        if (touch_task_handle_ != nullptr) {
            vTaskDelete(touch_task_handle_);
        }
        if (local_audio_task_handle_ != nullptr) {
            vTaskDelete(local_audio_task_handle_);
        }
        ClearLocalAudioQueue();
        if (local_audio_queue_ != nullptr) {
            vQueueDelete(local_audio_queue_);
        }
        if (local_media_server_ != nullptr) {
            httpd_stop(local_media_server_);
        }
        if (sd_card_ != nullptr) {
            esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, sd_card_);
        }

        // Delete objects
        delete charge_;
        delete qmi8658_;
        delete cst816s_;
        delete display_;
        // Note: backlight_ (PwmBacklight) and camera_ (EspVideo) are not deleted here
        // because their base classes (Backlight, Camera) don't have virtual destructors.
        // Since EspVocat is a singleton that lives for the device lifetime, this is acceptable.

        // Remove GPIO ISR handler
        gpio_isr_handler_remove(TP_PIN_NUM_INT);

        // Disable temperature sensor
        if (temp_sensor != NULL) {
            temperature_sensor_disable(temp_sensor);
            temperature_sensor_uninstall(temp_sensor);
            temp_sensor = NULL;
        }
    }

    EspVocat() : boot_button_(BOOT_BUTTON_GPIO)
    {
        MarkUserActivity();
        // 如果上次进入了 deep sleep 并启用了 gpio_deep_sleep_hold，
        // 唤醒后必须先释放，否则 InitializePowerRails 写 POWER_CTRL 会被锁住无效。
        gpio_deep_sleep_hold_dis();
        gpio_hold_dis((gpio_num_t)DISPLAY_BACKLIGHT_PIN);
        // 释放深睡对 POWER_CTRL(GPIO46) 的锁；睡前把它拉高关了 LCD 电源，
        // 不先 hold_dis，下面 InitializePowerRails 拉低使能会被锁住而无效，屏幕点不亮。
        gpio_hold_dis((gpio_num_t)POWER_CTRL);
        // 同样释放深睡时对功放和 RGB 数据脚的锁，否则唤醒后喇叭不出声、RGB 点不亮。
        gpio_hold_dis(AUDIO_CODEC_PA_PIN);
        gpio_hold_dis((gpio_num_t)BUILTIN_LED_GPIO);
        // 先打开 LCD / BL 升压电源（低有效），不打开后面 BL 诊断和 LCD 初始化都没用。
        InitializePowerRails();

        InitializeI2c();
         uint8_t pcb_version = DetectPcbVersion();
        // DetectPcbVersion();
        InitializeAudioOutputPower();
        InitializeCharge();
        InitializeCst816sTouchPad();
#if ESP_VOCAT_ENABLE_IMU
        InitializeImu();
        // 不再启动独立 imu_task：避免和触摸抢 I2C 总线。
        // IMU 读取统一由 DashboardTaskFunction 在严格的触摸静默+Idle 条件下驱动。
        InitializeImuWoM();
#endif
        InitializeSdCard();

         InitializeSpi();
        InitializeSt77916Display(pcb_version);
        InitializeButtons();
        InitializeLocalMediaAudio();
        // Dashboard task pushes Battery + IMU data to display when idle.
        // Must run after display is initialized so SetChatMessage targets a real UI.
        InitializeDashboard();
        // GPIO2(H1) 头部触摸：运行时中断触发（摸头 = 切换聊天状态）。放最后，确保 display/app 已就绪。
        InitializeHeadTouch();
#ifdef CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
        InitializeCamera();
#endif // CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
    }

    virtual void StartNetwork() override
    {
        WifiBoard::StartNetwork();
        WifiBoard::SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
        if (local_media_server_ == nullptr) {
            InitializeLocalMediaServer();
        }
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override
    {
        (void)level;
        WifiBoard::SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
    }

    virtual AudioCodec* GetAudioCodec() override
    {
        static BoxAudioCodec audio_codec(
            i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        static bool self_tested = false;
        if (!self_tested) {
            self_tested = true;
            audio_codec.SelfTest();
        }
        return &audio_codec;
    }

    virtual Display* GetDisplay() override
    {
        // static NoDisplay display;  // 空实现，什么都不做
        return display_;
    }

    virtual Led* GetLed() override
    {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    Cst816s* GetTouchpad()
    {
        return cst816s_;
    }

    virtual Backlight* GetBacklight() override
    {
        return backlight_;
    }

    virtual Camera* GetCamera() override {
        return camera_;
    }
};

DECLARE_BOARD(EspVocat);
