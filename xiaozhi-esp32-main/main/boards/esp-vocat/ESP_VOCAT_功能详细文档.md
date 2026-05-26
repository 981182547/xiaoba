# ESP-VoCat / 小八机器人 V1.0 板级功能详细文档

## 1. 文档说明

本文档用于详细说明 `main/boards/esp-vocat` 目录下 ESP-VoCat / 小八机器人 V1.0 板级适配代码的功能、硬件资源、初始化流程、运行逻辑、交互方式、接口协议和调试要点。

- **适用目录**: `main/boards/esp-vocat`
- **核心文件**: `esp_vocat.cc`
- **硬件目标**: ESP32-S3
- **板级形态**: ESP-VoCat 喵伴 / 小八机器人 V1.0
- **显示屏**: 360 x 360 圆形 QSPI LCD，RGB565，ST77916 驱动
- **主要能力**:
  - 语音助手主业务
  - 表情动画显示
  - 触摸点击和左右滑动交互
  - 本地 WEB MEDIA 图像和音频播放模式
  - ES8311/ES7210 音频输入输出
  - BQ27220 电量检测
  - QMI8658 六轴 IMU 姿态/摇晃检测
  - SD 卡挂载和读写测试
  - 自动深睡眠省电
  - WiFi 网络启动后 HTTP 服务

本文档依据当前目录代码编写，重点覆盖现有实现，不额外假设未实现的功能。

## 2. 目录文件说明

当前 `esp-vocat` 目录包含以下主要文件和资源：

| 文件 | 作用 |
| --- | --- |
| `README.md` | 原始板卡简介、menuconfig 配置和基础编译烧录说明。 |
| `config.h` | 小八机器人 V1.0 的板级引脚、音频参数、LCD 参数、触摸参数、SD 参数和宏开关。 |
| `config.json` | 自动构建配置，指定目标芯片、显示资源、WiFi 配网方式等 sdkconfig 追加项。 |
| `esp_vocat.cc` | 板级主实现文件，包含硬件初始化、显示、音频、触摸、IMU、电池、SD、本地媒体 HTTP 服务、深睡眠等全部核心逻辑。 |
| `touch.h` | BSP 触摸屏初始化接口声明，提供 `bsp_touch_new` 外部 C 接口。 |
| `assets.bin` | 板级资源二进制文件。 |
| `emote-assets.bin` | EmoteGenPlayer 表情动画资源包，用于眼睛/表情动画显示。 |

## 3. 整体功能架构

`EspVocat` 类继承自 `WifiBoard`，通过 `DECLARE_BOARD(EspVocat)` 注册为当前工程可用板级实现。

整体架构可以理解为以下几层：

```text
Application / 小智主应用
        |
        v
Board 抽象层 / WifiBoard
        |
        v
EspVocat 板级实现
        |
        +-- 电源和背光控制
        +-- I2C 总线和互斥保护
        +-- ES8311/ES7210 音频编解码
        +-- ST77916 QSPI LCD 显示
        +-- EmoteGenPlayer 表情显示
        +-- CST816S 触摸输入
        +-- BQ27220 电池电量检测
        +-- QMI8658 IMU 姿态检测
        +-- SD 卡 SPI 挂载
        +-- WEB MEDIA HTTP 服务
        +-- Boot 按键和 LED
        +-- 自动深睡眠
```

运行时主要分为两种模式：

| 模式 | 说明 |
| --- | --- |
| `XIAOZHI` 普通模式 | 默认语音助手模式，支持唤醒词、语音交互、表情显示、电池/IMU 仪表盘等。 |
| `WEB MEDIA` 本地媒体模式 | 用户右滑进入，设备启动本地网页交互，可通过浏览器上传 360x360 RGB565 图片和 24kHz PCM 音频播放。 |

## 4. 板级硬件资源总览

### 4.1 芯片和基础参数

| 项目 | 当前配置 |
| --- | --- |
| 主控 | ESP32-S3 |
| 构建目标 | `esp32s3` |
| 输入采样率 | `24000 Hz` |
| 输出采样率 | `24000 Hz` |
| 音频输入参考 | `AUDIO_INPUT_REFERENCE = true` |
| 显示分辨率 | `360 x 360` |
| LCD 像素格式 | RGB565，16 bit/pixel |
| IMU 开关 | `ESP_VOCAT_ENABLE_IMU = 1` |

### 4.2 电源、LED、按键、SD 卡引脚

| 功能 | 宏 | GPIO / 配置 | 说明 |
| --- | --- | --- | --- |
| 板载电源控制 | `POWER_CTRL` | GPIO46 | 小八板 LCD / BL 升压电源低有效使能，初始化时拉低。 |
| 绿色 LED / 内置 LED | `LED_G` / `BUILTIN_LED_GPIO` | GPIO42 | `GetLed()` 返回 `SingleLed(GPIO42)`。 |
| Boot 按键 | `BOOT_BUTTON_GPIO` | GPIO0 | 点击用于配网或切换聊天状态，也作为深睡唤醒源。 |
| 音量加 | `VOLUME_UP_BUTTON_GPIO` | NC | 当前未使用。 |
| 音量减 | `VOLUME_DOWN_BUTTON_GPIO` | NC | 当前未使用。 |
| SD CS | `SD_SS` | GPIO16 | SDSPI 片选。 |
| SD MISO | `SD_MISO` | GPIO8 | SDSPI MISO。 |
| SD SCK | `SD_SCK` | GPIO17 | SDSPI SCLK。 |
| SD MOSI | `SD_MOSI` | GPIO18 | SDSPI MOSI。 |
| SD SPI Host | `SD_SPI_HOST` | SPI3_HOST | SD 卡使用 SPI3。 |
| SD 挂载点 | `SD_MOUNT_POINT` | `/sdcard` | FAT 文件系统挂载目录。 |

### 4.3 音频 I2S 和 Codec 引脚

| 功能 | 宏 | GPIO / 配置 | 说明 |
| --- | --- | --- | --- |
| I2S MCLK | `AUDIO_I2S_GPIO_MCLK` | GPIO9 | 音频主时钟。 |
| I2S WS/LRCK | `AUDIO_I2S_GPIO_WS` | GPIO11 | 左右声道时钟。 |
| I2S BCLK | `AUDIO_I2S_GPIO_BCLK` | GPIO10 | 位时钟。 |
| I2S 输入 DIN | `AUDIO_I2S_GPIO_DIN_1` | GPIO12 | ES7210 麦克风输入数据。 |
| I2S 输入 DIN2 | `AUDIO_I2S_GPIO_DIN_2` | NC | 当前未使用。 |
| I2S 输出 DOUT | `AUDIO_I2S_GPIO_DOUT` | GPIO38 | 输出到 ES8311。 |
| 功放控制 | `AUDIO_CODEC_PA_PIN_1` | GPIO3 | 初始化时拉到有效电平。 |
| 功放有效电平 | `AUDIO_CODEC_PA_ACTIVE_LEVEL` | 1 | 高电平打开功放。 |
| Codec I2C SDA | `AUDIO_CODEC_I2C_SDA_PIN` | GPIO45 | I2C0 SDA。 |
| Codec I2C SCL | `AUDIO_CODEC_I2C_SCL_PIN` | GPIO48 | I2C0 SCL。 |
| ES8311 地址 | `AUDIO_CODEC_ES8311_ADDR` | 默认地址 | 扬声器/播放输出 Codec。 |
| ES7210 地址 | `AUDIO_CODEC_ES7210_ADDR` | 默认地址 | 麦克风阵列输入 Codec。 |

### 4.4 LCD QSPI 和背光引脚

| 功能 | 宏 | GPIO / 配置 | 说明 |
| --- | --- | --- | --- |
| LCD SPI Host | `QSPI_LCD_HOST` | SPI2_HOST | LCD 使用 SPI2 QSPI 总线。 |
| LCD PCLK/SCLK | `QSPI_PIN_NUM_LCD_PCLK` | GPIO15 | QSPI 时钟。 |
| LCD CS | `QSPI_PIN_NUM_LCD_CS` | GPIO14 | LCD 片选。 |
| LCD DATA0 | `QSPI_PIN_NUM_LCD_DATA0` | GPIO21 | QSPI 数据线 0。 |
| LCD DATA1 | `QSPI_PIN_NUM_LCD_DATA1` | GPIO13 | QSPI 数据线 1。 |
| LCD DATA2 | `QSPI_PIN_NUM_LCD_DATA2` | GPIO5 | QSPI 数据线 2。 |
| LCD DATA3 | `QSPI_PIN_NUM_LCD_DATA3` | GPIO6 | QSPI 数据线 3。 |
| LCD RST | `QSPI_PIN_NUM_LCD_RST_1` | GPIO47 | LCD 复位。 |
| LCD BL | `QSPI_PIN_NUM_LCD_BL` | GPIO44 | 背光 PWM。 |
| LCD DC | `QSPI_PIN_NUM_LCD_DC` | GPIO41 | 当前定义保留。 |
| LCD TE | `QSPI_PIN_NUM_LCD_TE` | GPIO7 | 当前定义保留。 |
| 背光反相 | `DISPLAY_BACKLIGHT_OUTPUT_INVERT` | true | 小八板背光低有效驱动。 |

### 4.5 触摸引脚

| 功能 | 宏 | GPIO / 配置 | 说明 |
| --- | --- | --- | --- |
| 触摸 I2C 端口 | `TP_PORT` | I2C_NUM_0 | 与音频 Codec、电池、IMU 共用 I2C0。 |
| 触摸 RST | `TP_PIN_NUM_RST` | NC | 当前未使用硬复位。 |
| 触摸 INT | `TP_PIN_NUM_INT` | GPIO4 | 触摸中断输入，支持坐标事件或 fallback 切换模式。 |

## 5. 构建配置说明

`config.json` 当前配置如下：

| 配置项 | 当前值 | 说明 |
| --- | --- | --- |
| `target` | `esp32s3` | 指定 ESP-IDF 构建目标芯片。 |
| `CONFIG_USE_EMOTE_GEN_PLAYER` | `y` | 启用 EmoteGenPlayer 表情动画播放器。 |
| `CONFIG_MMAP_FILE_NAME_LENGTH` | `32` | mmap 文件名长度配置。 |
| `CONFIG_FLASH_EMOTE_GEN_ASSETS` | `y` | 编译/烧录表情资源。 |
| `CONFIG_EMOTE_GEN_ASSETS_FILE` | `boards/esp-vocat/emote-assets.bin` | 表情动画资源文件路径。 |
| `CONFIG_USE_HOTSPOT_WIFI_PROVISIONING` | `y` | 当前配置使用热点 WiFi 配网。 |
| `CONFIG_USE_ESP_BLUFI_WIFI_PROVISIONING` | not set | 当前未启用 Blufi 配网。 |
| `CONFIG_BT_ENABLED` | not set | 当前构建配置不启用蓝牙。 |

## 6. 系统初始化流程

`EspVocat()` 构造函数是板级初始化入口，顺序非常重要。当前初始化顺序如下：

```text
EspVocat()
  |
  +-- MarkUserActivity()
  +-- 释放 deep sleep hold 状态
  +-- InitializePowerRails()
  +-- InitializeI2c()
  +-- DetectPcbVersion()
  +-- InitializeAudioOutputPower()
  +-- InitializeCharge()
  +-- InitializeCst816sTouchPad()
  +-- InitializeImu()
  +-- InitializeSdCard()
  +-- InitializeSpi()
  +-- InitializeSt77916Display()
  +-- InitializeButtons()
  +-- InitializeLocalMediaAudio()
  +-- InitializeDashboard()
  +-- InitializeCamera() 条件编译
```

### 6.1 初始化顺序关键点

- **电源必须先开**: `InitializePowerRails()` 会将 `POWER_CTRL(GPIO46)` 拉低，因为该电源轨低有效，不先打开会导致 LCD 和背光无法工作。
- **I2C 必须早于外设**: 电池、触摸、IMU、Codec 检测都依赖 I2C0。
- **触摸早于 IMU**: 代码优先初始化触摸，IMU 后初始化，并通过触摸优先策略避免 I2C 抢占。
- **显示晚于 SPI**: `InitializeSpi()` 初始化 LCD QSPI 总线后，`InitializeSt77916Display()` 才创建 LCD 面板和显示对象。
- **Dashboard 必须在显示后启动**: 仪表盘任务需要调用 `display_->SetChatMessage()` 和 `SetBatteryText()`，所以必须等显示对象创建完成。
- **本地媒体服务不在构造时启动**: HTTP 服务在 `StartNetwork()` 中 WiFi 启动后才启动。

## 7. I2C 总线与触摸优先策略

### 7.1 共用 I2C 总线

当前 I2C0 上挂载多个设备：

| 设备 | 地址 / 探测 | 用途 |
| --- | --- | --- |
| ES8311 | 默认地址 | 音频输出 Codec。 |
| ES7210 | 默认地址 | 麦克风输入 Codec。 |
| BQ27220 | `0x55` | 电量、电压、电流检测。 |
| QMI8658 | `0x6B` 或 `0x6A` | 六轴 IMU。 |
| CST816S | 候选地址扫描 | 触摸坐标读取。 |

### 7.2 I2C 互斥锁

代码使用全局 `i2c_bus_mutex` 控制 I2C 总线访问：

| 函数 | 作用 |
| --- | --- |
| `LockI2cBus(timeout)` | 尝试获取 I2C 总线互斥锁。 |
| `UnlockI2cBus()` | 释放 I2C 总线互斥锁。 |

不同设备采用不同等待策略：

| 设备/逻辑 | 锁等待策略 |
| --- | --- |
| 触摸坐标读取 | 最多等待 100ms，保证触摸尽量可靠。 |
| 电池读取 | 最多等待 100ms。 |
| IMU 初始化/探测 | 最多等待 100ms。 |
| IMU 周期读取 | 每组寄存器只尝试等待 5ms，失败即放弃本次读取。 |

### 7.3 触摸活动记录

触摸相关事件会调用：

- `MarkTouchActivity()`
- `MarkTouchActivityFromIsr()`

这些函数会更新：

- `last_user_activity_us`: 用户最后活动时间，用于自动深睡眠判断。
- `last_touch_tick`: 最近触摸 tick，用于触摸静默判断。
- `touch_imu_block_until_us`: 将 IMU 屏蔽到当前时间之后 5 秒。

### 7.4 IMU 屏蔽规则

`IsImuAllowedNow()` 用于判断 IMU 是否允许读取：

- 如果 `TP_INT(GPIO4)` 当前为低电平，说明可能正在触摸，禁止 IMU。
- 如果当前时间还没有超过 `touch_imu_block_until_us`，禁止 IMU。
- 每次触摸都会把屏蔽时间推迟到 `now + 5s`。

这样做的目的：

- 保证触摸响应优先级最高。
- 避免 IMU 周期读取抢占 I2C 总线导致滑动/点击丢失。
- 触摸结束后保留 5 秒安全窗口，确保用户交互期间 IMU 不干扰。

## 8. 电池检测功能

### 8.1 电池芯片

代码中的 `Charge` 类用于读取 BQ27220 电量计。

| 项目 | 当前实现 |
| --- | --- |
| I2C 地址 | `0x55` |
| 任务名称 | `batterydecTask` |
| 任务栈 | `3 * 1024` |
| 任务优先级 | 6 |
| 运行核心 | Core 0 |
| 读取周期 | 500ms |

### 8.2 读取寄存器

`Charge::Printcharge()` 读取以下标准数据寄存器：

| 寄存器 | 数据 | 说明 |
| --- | --- | --- |
| `0x08-0x09` | Voltage | 电池电压，单位 mV。 |
| `0x0C-0x0D` | Current | 电流，单位 mA，正值表示充电，负值表示放电。 |
| `0x2C-0x2D` | StateOfCharge | 电量百分比，0 到 100。 |

读取后写入原子变量：

- `voltage_mv_`
- `current_ma_`
- `soc_percent_`
- `valid_`

### 8.3 电池显示格式

Dashboard 中会把电量转换为文本，例如：

| SOC 范围 | 显示图标 |
| --- | --- |
| `>= 80%` | `[||||]` |
| `>= 60%` | `[||| ]` |
| `>= 40%` | `[||  ]` |
| `>= 20%` | `[|   ]` |
| `< 20%` | `[    ]` |
| 未检测到 | `[----] --%` |

如果当前电流 `current_ma > 0`，显示前缀 `CHG`，例如：

```text
CHG [||| ] 75%
```

在启用 EmoteGenPlayer 时，该文本通过：

```text
EmoteGenPlayerDisplay::SetBatteryText()
```

显示到表情界面电量区域。

## 9. IMU 六轴姿态与摇晃检测

### 9.1 IMU 芯片和地址

当前代码支持 QMI8658C 六轴 IMU。

| 项目 | 当前实现 |
| --- | --- |
| 候选 I2C 地址 | `0x6B`，失败后尝试 `0x6A` |
| WHO_AM_I 寄存器 | `0x00` |
| 期望 WHO_AM_I | `0x05` |
| 加速度量程 | ±8g |
| 陀螺仪量程 | ±512 dps |
| 输出数据率 | 125Hz 配置 |

### 9.2 初始化流程

`InitializeImu()` 的流程：

```text
for addr in [0x6B, 0x6A]
  +-- 创建 Qmi8658 对象
  +-- Probe() 读取 WHO_AM_I
  +-- 如果 WHO_AM_I == 0x05
      +-- Init() 软复位并写配置寄存器
      +-- qmi8658_ = imu
      +-- 初始化成功
  +-- 否则删除对象，继续尝试下一个地址
```

如果两个地址都失败，则打印：

```text
QMI8658 not detected at 0x6A/0x6B, IMU disabled
```

### 9.3 数据读取

`Qmi8658::Update()` 会读取：

| 寄存器 | 数据 |
| --- | --- |
| `0x2E` | STATUS0 |
| `0x2F` | STATUS1 |
| `0x33-0x34` | 温度 |
| `0x35-0x40` | 加速度和陀螺仪 12 字节原始数据 |

缩放系数：

| 数据 | 换算 |
| --- | --- |
| 加速度 | 原始值 / 4096.0，单位 g |
| 陀螺仪 | 原始值 / 64.0，单位 dps |
| 温度 | 原始值 / 256.0，单位 °C |

### 9.4 读取失败保护

IMU 读取采用触摸友好的短锁策略：

- 每组寄存器读取前只尝试拿 I2C 锁 5ms。
- 任意组读取失败，本次数据无效。
- 每 20 次失败打印一次日志，避免刷屏。

### 9.5 全零数据处理

如果读取到加速度、陀螺仪、温度全部为 0，代码会判断为 `raw_zero`。

处理策略：

- 首次或每 20 次全零时尝试 `ReadOutputBySingleRegs()` 单寄存器读取 fallback。
- 如果单寄存器读取有效，则使用 fallback 数据，并标记 `single_reg_fallback_`。
- 如果仍然全零，则打印 `QMI8658 raw all zero` 日志。
- 首次全零会调用 `ReconfigureNoReset()` 尝试不复位重配寄存器。

### 9.6 IMU 更新时机

当前代码中 `StartImuTask()` 存在，但构造函数没有调用它。

实际 IMU 更新由 Dashboard 任务驱动，条件如下：

- `qmi8658_ != nullptr`
- 设备状态为 `kDeviceStateIdle`
- `IsImuAllowedNow()` 返回 true
- 距离上次 IMU 更新至少 1.5 秒

这意味着：

- 对话中不读取 IMU。
- 本地媒体模式中不读取 IMU。
- 触摸期间和触摸后 5 秒不读取 IMU。
- IMU 不会主动抢占触摸 I2C 总线。

### 9.7 摇晃检测

Dashboard 会根据 IMU 数据检测摇晃。

摇晃判定条件之一成立即可：

| 指标 | 阈值 |
| --- | --- |
| `abs(accel_mag - 1.0f)` | `> 0.25g` |
| `accel_delta` | `> 0.12g` |
| `gyro_mag` | `> 45 dps` |

检测到摇晃后：

- 表情切换到 `panic`。
- 打印 `Shake detected` 日志。
- 如果持续摇晃，每 1 秒最多重新触发表情一次。

摇晃停止后：

- 如果仍处于允许摇晃状态，则表情恢复 `neutral`。
- 打印 `Shake stopped` 日志。

## 10. 触摸功能

### 10.1 触摸芯片检测

`InitializeCst816sTouchPad()` 会先扫描 I2C 总线，并打印所有响应地址。

随后尝试候选触摸地址：

```text
0x15, 0x38, 0x2E, 0x5D, 0x51, 0x7E
```

对每个候选地址进行二次校验：

- 读取寄存器 `0x00`。
- 读取 CST 系列 chip ID 寄存器 `0xA7`。
- 只接受 chip ID 为 `0xB4`、`0xB5`、`0xB6`、`0xB7`、`0xB8` 的设备。

如果检测成功：

```text
Touch IC detected at 0xXX
```

并创建：

```text
cst816s_ = new Cst816s(i2c_bus_, tp_addr)
```

### 10.2 触摸坐标读取

`Cst816s::UpdateTouchPoint()` 从寄存器 `0x02` 开始读取 6 字节：

| 数据 | 解析方式 |
| --- | --- |
| 触点数量 | `read_buffer_[0] & 0x0F` |
| X 坐标 | `((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2]` |
| Y 坐标 | `((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4]` |

### 10.3 触摸事件类型

`CheckTouchEvent()` 根据上一次和当前触摸状态判断事件：

| 事件 | 说明 |
| --- | --- |
| `TOUCH_PRESS` | 从未触摸变为触摸。 |
| `TOUCH_HOLD` | 持续触摸。 |
| `TOUCH_RELEASE` | 从触摸变为未触摸。 |
| `TOUCH_NONE` | 无变化。 |

### 10.4 中断和任务

触摸使用 `TP_INT(GPIO4)`：

- GPIO 中断类型为 `GPIO_INTR_ANYEDGE`。
- ISR 调用 `MarkTouchActivityFromIsr()`。
- ISR 通过二值信号量通知 `touch_event_task`。
- `touch_event_task` 读取坐标并判断点击/滑动。

### 10.5 手势逻辑

触摸任务记录按下起点和最后一次坐标：

- `swipe_start_x`
- `swipe_start_y`
- `swipe_last_x`
- `swipe_last_y`

松手时计算：

```text
dx = end_x - start_x
dy = end_y - start_y
abs_dx = abs(dx)
abs_dy = abs(dy)
```

水平滑动判定：

```text
abs_dx > 60 && abs_dx > abs_dy * 2
```

交互动作：

| 手势/状态 | 动作 |
| --- | --- |
| 设备处于 `kDeviceStateStarting` 且触摸释放 | 进入 WiFi 配网模式。 |
| 右滑 | 请求进入 `WEB MEDIA`。 |
| 左滑 | 请求退出 `WEB MEDIA`。 |
| 点击或短距离移动 | 调用 `Application::ToggleChatState()` 切换聊天状态。 |

### 10.6 无 I2C 触摸时的 TP_INT fallback

如果 I2C 未检测到 CST 触摸芯片：

- `cst816s_ = nullptr`
- 配置 `TP_INT(GPIO4)` 为普通输入，上拉。
- 创建 `tp_int_diag` 任务，每 20ms 检测一次 GPIO4 电平。
- 检测到下降沿后，根据当前模式进行切换：
  - 不在 WEB MEDIA：进入 WEB MEDIA。
  - 已在 WEB MEDIA：退出 WEB MEDIA。
- fallback 有 500ms 防抖。

该 fallback 只能识别“按屏幕触发 INT”，不能识别坐标和左右滑动。

## 11. 显示系统

### 11.1 LCD 面板

当前 LCD 使用 ST77916 QSPI 面板驱动。

| 项目 | 当前实现 |
| --- | --- |
| 分辨率 | 360 x 360 |
| 像素格式 | RGB565 |
| LCD Host | SPI2_HOST |
| 面板驱动 | `esp_lcd_new_panel_st77916` |
| 初始化命令 | `vendor_specific_init_yysj[]` |
| mirror X | false |
| mirror Y | false |
| swap XY | false |

### 11.2 显示对象选择

`InitializeSt77916Display()` 根据编译配置选择显示类：

| 编译配置 | 显示类 |
| --- | --- |
| `CONFIG_USE_EMOTE_GEN_PLAYER` | `emote::EmoteGenPlayerDisplay` |
| `CONFIG_USE_EMOTE_MESSAGE_STYLE` | `emote::EmoteDisplay` |
| 其他 | `SpiLcdDisplay` |

当前 `config.json` 已启用：

```text
CONFIG_USE_EMOTE_GEN_PLAYER=y
```

所以默认使用：

```text
emote::EmoteGenPlayerDisplay(panel, panel_io, 360, 360, "assets")
```

### 11.3 表情资源

表情动画资源来自：

```text
boards/esp-vocat/emote-assets.bin
```

构建配置会将该资源写入资源分区，运行时通过 `assets` 名称加载。

### 11.4 背光控制

背光使用 `PwmBacklight`：

```text
backlight_ = new PwmBacklight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT)
backlight_->RestoreBrightness()
```

当前背光参数：

| 项目 | 值 |
| --- | --- |
| 背光 GPIO | GPIO44 |
| 是否反相 | true |
| 含义 | 小八板背光低有效。 |

初始化时还会做背光诊断：

```text
GPIO44 HIGH 1.5s
GPIO44 LOW  1.5s
GPIO44 HIGH again, then hand over to PWM
```

用于肉眼确认背光极性和硬件连接。

## 12. 音频系统

### 12.1 Codec 对象

`GetAudioCodec()` 返回静态 `BoxAudioCodec` 对象。

传入参数包括：

- I2C 总线句柄
- 输入采样率 24kHz
- 输出采样率 24kHz
- I2S MCLK / BCLK / WS / DOUT / DIN
- PA 控制引脚
- ES8311 地址
- ES7210 地址
- `AUDIO_INPUT_REFERENCE`

### 12.2 功放打开

`InitializeAudioOutputPower()` 会：

- 将 `AUDIO_CODEC_PA_PIN(GPIO3)` 配置为输出。
- 写入 `AUDIO_CODEC_PA_ACTIVE_LEVEL(1)`。
- 日志打印 `PA_CTRL GPIO3 level=1`。

### 12.3 自检

`GetAudioCodec()` 内部有一次性自检：

```text
audio_codec.SelfTest()
```

只在第一次获取 Codec 时执行。

### 12.4 本地媒体音频输出

在 WEB MEDIA 模式下，浏览器上传的是 24kHz、16bit、mono PCM。

设备端：

- `/audio` 接口接收 PCM 数据。
- `EnqueueLocalPcm()` 将字节转换成 `std::vector<int16_t>` 指针并入队。
- `LocalAudioTask` 从队列中取出 PCM。
- 调用 `codec->EnableOutput(true)`。
- 调用 `codec->OutputData(*pcm)` 输出声音。

## 13. 本地 WEB MEDIA 模式

### 13.1 功能定位

WEB MEDIA 是该板级额外加入的本地媒体展示模式。

进入后可以通过同一 WiFi 网络中的浏览器访问设备 IP 的 8080 端口，实现：

- 查看状态。
- 上传图片显示到屏幕。
- 播放本地音乐文件。
- 停止播放。
- 从静态图片返回表情动画。

### 13.2 HTTP 服务启动时机

`StartNetwork()` 覆盖了 `WifiBoard::StartNetwork()`：

```text
WifiBoard::StartNetwork()
WifiBoard::SetPowerSaveLevel(PERFORMANCE)
InitializeLocalMediaServer()
```

HTTP 服务只在 WiFi 网络启动后初始化。

### 13.3 HTTP 服务参数

| 项目 | 当前值 |
| --- | --- |
| 服务端口 | 8080 |
| 控制端口 | 32770 |
| 最大 URI handler | 8 |
| HTTPD 栈大小 | 8192 |

启动成功日志：

```text
Local media HTTP server started: http://<device-ip>:8080
```

### 13.4 模式进入条件

`EnterLocalMediaMode()` 只允许在空闲状态进入：

```text
state == kDeviceStateIdle
```

如果当前正在对话、播放、连接或其他非 Idle 状态：

- 不进入 WEB MEDIA。
- 打印 `Ignore enter local media while state=...`。
- 显示 `BUSY` 通知。

### 13.5 进入 WEB MEDIA 后的行为

进入模式后会执行：

- `local_media_mode_ = true`
- `local_audio_stop_ = false`
- 关闭唤醒词检测：`EnableWakeWordDetection(false)`
- 如果是 EmoteGenPlayer：
  - 隐藏表情动画：`SetAnimationVisible(false)`
  - 居中显示 URL：`WEB MEDIA\nhttp://<ip>:8080`
- 设置状态：`display_->SetStatus("WEB MEDIA")`
- 设置系统消息：`display_->SetChatMessage("system", "WEB MEDIA")`
- 显示通知：`WEB MEDIA`

### 13.6 退出 WEB MEDIA 后的行为

退出时会执行：

- `local_media_mode_ = false`
- 停止本地音频播放。
- 清空音频队列。
- 关闭 Codec 输出。
- 清空居中文字。
- 恢复表情动画。
- 清空 system chat message。
- 状态恢复为 `STANDBY`。
- 显示通知 `XIAOZHI`。
- 重新开启唤醒词检测。

### 13.7 HTTP 接口列表

| URI | 方法 | 功能 | 备注 |
| --- | --- | --- | --- |
| `/` | GET | 返回内置网页 | 浏览器交互界面。 |
| `/status` | GET | 返回当前模式、图片格式、音频格式 | JSON 文本。 |
| `/image` | POST | 上传并显示 RGB565 图片 | 必须先进入 WEB MEDIA。 |
| `/audio` | POST | 上传并播放 PCM 音频块 | 必须先进入 WEB MEDIA。 |
| `/audio/stop` | POST | 停止音频播放 | 会清队列并关闭输出。 |
| `/display/face` | POST | 返回表情动画显示 | 必须先进入 WEB MEDIA。 |

### 13.8 `/status` 返回格式

返回 JSON 示例：

```json
{
  "mode": "WEB MEDIA",
  "image": "360x360 RGB565",
  "audio": "24000Hz 16bit mono PCM"
}
```

`mode` 可能值：

| 值 | 含义 |
| --- | --- |
| `WEB MEDIA` | 当前已经进入本地媒体模式。 |
| `XIAOZHI` | 当前是普通小智模式。 |
| `BUSY` | 当前不是本地媒体模式，同时应用状态不是 Idle。 |

### 13.9 `/image` 图片协议

要求：

| 项目 | 要求 |
| --- | --- |
| 分辨率 | 360 x 360 |
| 像素格式 | RGB565 |
| 字节序 | 高字节在前，低字节在后 |
| 数据大小 | `360 * 360 * 2 = 259200` 字节 |
| Content-Type | `application/octet-stream` |

错误响应：

| 条件 | HTTP 状态 | 文本 |
| --- | --- | --- |
| 未进入 WEB MEDIA | `409 Conflict` | `right-swipe device to WEB MEDIA first` |
| body 无效 | `400 Bad Request` | `invalid image body` |
| 尺寸不等于 259200 | `400 Bad Request` | `image must be 360x360 RGB565` |
| display 不可用 | `500 Internal Server Error` | `display image failed` |
| 未启用 emote display | `500 Internal Server Error` | `emote display not enabled` |

成功响应：

```text
image ok
```

成功后会：

- 隐藏表情动画。
- 直接移动 HTTP body 缓冲区到显示对象，减少拷贝。
- 在屏幕显示静态图片。

### 13.10 `/audio` 音频协议

要求：

| 项目 | 要求 |
| --- | --- |
| 采样率 | 24000 Hz |
| 位深 | 16 bit |
| 声道 | mono |
| 字节序 | little-endian PCM |
| 单次最大 body | `24000 * 2 = 48000` 字节，即最多约 1 秒音频 |
| Content-Type | `application/octet-stream` |

错误响应：

| 条件 | HTTP 状态 | 文本 |
| --- | --- | --- |
| 未进入 WEB MEDIA | `409 Conflict` | `right-swipe device to WEB MEDIA first` |
| body 无效 | `400 Bad Request` | `invalid audio body` |
| body 长度不是偶数 | `400 Bad Request` | `audio must be 16bit PCM` |
| 队列满 | `503 Service Unavailable` | `audio queue full` |

成功响应：

```text
audio ok
```

### 13.11 本地音频队列

| 项目 | 当前值 |
| --- | --- |
| 队列长度 | 8 |
| 队列元素 | `std::vector<int16_t>*` |
| 入队等待 | 1000ms |
| 播放任务 | `local_audio` |
| 播放任务栈 | `4 * 1024` |
| 播放任务优先级 | 5 |
| 运行核心 | Core 0 |

### 13.12 `/audio/stop`

该接口会调用 `StopLocalAudioPlayback()`：

- `local_audio_stop_ = true`
- 清空 `local_audio_queue_`
- 加锁 `local_audio_mutex_`
- 获取 Codec
- `codec->EnableOutput(false)`

成功响应：

```text
audio stopped
```

### 13.13 `/display/face`

作用：从静态图片界面回到表情动画界面，但不退出 WEB MEDIA。

成功后：

- `SetAnimationVisible(true)`
- 响应 `face ok`

适合播放音乐时手动切回动态表情，避免屏幕一直显示大图。

### 13.14 内置网页功能

设备内部嵌入了 `kLocalMediaHtml` 页面。

网页功能：

- `Check Status`: 请求 `/status`。
- `Show Image`: 选择本地图片，浏览器缩放居中到 360x360，转换为 RGB565 后 POST `/image`。
- `Back To Face`: POST `/display/face`。
- `Play Music`: 选择本地音频，浏览器解码后重采样为 24kHz mono PCM，分块 POST `/audio`。
- `Stop`: POST `/audio/stop`。

浏览器侧音频处理流程：

```text
选择音频文件
  -> AudioContext 解码
  -> OfflineAudioContext 重采样到 24000Hz mono
  -> Float32 PCM 转 int16 little-endian
  -> 每 4800 sample 一个 chunk 上传
```

## 14. SD 卡功能

### 14.1 初始化流程

`InitializeSdCard()` 负责 SD 卡 SPI 初始化和 FAT 挂载。

流程：

```text
打印 SD 引脚
配置 SDSPI_HOST_DEFAULT
host.slot = SPI3_HOST
host.max_freq_khz = 10000
初始化 SPI 总线
配置 sdspi_device_config_t
配置 FAT mount 参数
esp_vfs_fat_sdspi_mount()
打印卡信息
写入测试文件
读取测试文件
```

### 14.2 挂载参数

| 项目 | 当前值 |
| --- | --- |
| mount point | `/sdcard` |
| `format_if_mount_failed` | false |
| `max_files` | 5 |
| `allocation_unit_size` | 16KB |
| `disk_status_check_enable` | false |
| 最大 SPI 频率 | 10000 kHz |

### 14.3 读写测试

挂载成功后，代码会创建：

```text
/sdcard/vocat_sd_test.txt
```

写入内容：

```text
ESP-VoCat SD test OK
```

随后重新打开读取，并打印：

```text
SD test read: ESP-VoCat SD test OK
```

### 14.4 失败行为

如果 SPI 初始化失败、挂载失败、文件打开失败，会打印 warning 并返回，不影响主系统继续运行。

## 15. 自动深睡眠功能

### 15.1 触发条件

Dashboard 任务中会判断自动深睡眠：

```text
state == kDeviceStateIdle
now_us - last_user_activity_us >= 180000000
```

即：

- 设备处于 Idle。
- 用户 180 秒没有活动。

用户活动包括：

- 开机初始化 `MarkUserActivity()`。
- Boot 按键点击。
- 触摸事件。
- 本地音频播放。

### 15.2 进入深睡眠流程

`EnterChipDeepSleep()` 会执行：

- 停止本地音频播放。
- 背光亮度设为 0。
- LCD display off。
- 向 LCD 发送 sleep 命令：`0x28`、`0x10`。
- 关闭 Codec 输出和输入。
- 将背光 GPIO44 设置为普通输出并拉高，确保低有效背光关闭。
- 使能 GPIO hold。
- 配置 `BOOT_BUTTON_GPIO(GPIO0)` 为 ext0 唤醒源，低电平唤醒。
- 开始 `esp_deep_sleep_start()`。

### 15.3 唤醒后的处理

构造函数开头会释放 deep sleep hold：

```text
gpio_deep_sleep_hold_dis()
gpio_hold_dis(DISPLAY_BACKLIGHT_PIN)
```

这样可以避免唤醒后背光/电源引脚仍被 hold 住，导致后续初始化无法改变 GPIO 电平。

## 16. Boot 按键和 LED

### 16.1 Boot 按键

`InitializeButtons()` 注册 Boot 按键点击事件。

逻辑：

| 当前状态 | 点击行为 |
| --- | --- |
| `kDeviceStateStarting` | 进入 WiFi 配网模式。 |
| 其他状态 | 调用 `Application::ToggleChatState()` 切换聊天状态。 |

### 16.2 LED

`GetLed()` 返回：

```text
SingleLed(GPIO42)
```

LED 具体闪烁策略由上层 LED 抽象和应用状态控制。

## 17. 网络与省电策略

### 17.1 网络启动

`StartNetwork()`：

- 调用 `WifiBoard::StartNetwork()`。
- 将 WiFi 省电级别设置为 `PowerSaveLevel::PERFORMANCE`。
- 启动本地媒体 HTTP 服务。

### 17.2 强制性能模式

`SetPowerSaveLevel()` 被重写：

```text
(void)level;
WifiBoard::SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);
```

即外部即使请求其他省电级别，板级仍强制保持 WiFi 性能模式。

这样做有利于：

- WEB MEDIA 上传图片/音频更稳定。
- HTTP 服务响应更及时。
- 音频分块上传不易因为 WiFi 省电导致卡顿。

## 18. 可选 USB UVC 摄像头

如果编译启用：

```text
CONFIG_ESP_VIDEO_ENABLE_USB_UVC_VIDEO_DEVICE
```

则 `InitializeCamera()` 会创建 USB UVC 视频设备：

- UVC 设备数量 1。
- UVC task stack 4096。
- USB host task stack 4096。
- 创建 `camera_ = new EspVideo(video_config)`。

`GetCamera()` 返回 `camera_`。

如果未启用该配置，则摄像头功能不会编译进入当前板级。

## 19. Dashboard 仪表盘功能

### 19.1 任务参数

| 项目 | 当前值 |
| --- | --- |
| 任务名 | `dashboard` |
| 栈大小 | `4 * 1024` |
| 优先级 | 3 |
| 运行核心 | Core 0 |
| 启动延迟 | 2000ms |
| 主循环周期 | 200ms |

### 19.2 功能职责

Dashboard 任务负责：

- 检查自动深睡眠。
- 在 Idle 状态下更新 IMU 数据。
- 更新电池显示文本。
- 检测摇晃并切换表情。
- 在 Idle 状态下显示 IMU 信息。
- 离开 Idle 时清理 system 消息，避免和对话内容重叠。
- WEB MEDIA 模式下暂停 dashboard 更新。

### 19.3 屏幕显示内容

Idle 状态下，屏幕 system message 可能显示：

```text
IMU
ACC +0.01 -0.02 +1.00g
GYR +0 -1 +2 dps
```

如果使用了单寄存器 fallback，标题显示为：

```text
IMU*
```

如果 IMU 原始数据全零：

```text
QMI8658: RAW=0
check STATUS log
```

如果没有 IMU 数据：

```text
IMU: no data
```

### 19.4 状态切换清理

当状态从非 Idle 回到 Idle：

- 调用 `display_->ClearChatMessages()`。
- 清空缓存的上一次屏幕文本。

当状态从 Idle 离开：

- 调用 `display_->SetChatMessage("system", "")`。
- 清空缓存文本。

## 20. 状态和交互关系

| 场景 | 用户操作 | 系统行为 |
| --- | --- | --- |
| 开机 Starting | Boot 点击 | 进入 WiFi 配网。 |
| 开机 Starting | 触摸释放 | 进入 WiFi 配网。 |
| Idle 普通模式 | 点击屏幕 | 切换聊天状态。 |
| Idle 普通模式 | Boot 点击 | 切换聊天状态。 |
| Idle 普通模式 | 右滑 | 进入 WEB MEDIA。 |
| WEB MEDIA | 左滑 | 退出 WEB MEDIA。 |
| WEB MEDIA | 上传图片 | 显示静态图片。 |
| WEB MEDIA | 上传音频 | 播放 PCM 音频。 |
| WEB MEDIA | Back To Face | 恢复表情动画但不退出模式。 |
| 非 Idle | 请求进入 WEB MEDIA | 拒绝，显示 BUSY。 |
| Idle 且 180 秒无活动 | 无操作 | 进入深睡眠。 |
| 深睡眠 | 按 Boot | 唤醒设备。 |

## 21. 主要类和函数速查

### 21.1 `EspVocat`

| 函数 | 作用 |
| --- | --- |
| `EspVocat()` | 板级构造和所有硬件初始化入口。 |
| `~EspVocat()` | 删除任务、释放队列、停止 HTTP 服务、卸载 SD、删除对象。 |
| `StartNetwork()` | 启动 WiFi，并启动本地媒体 HTTP 服务。 |
| `SetPowerSaveLevel()` | 强制 WiFi 性能模式。 |
| `GetAudioCodec()` | 返回 `BoxAudioCodec`。 |
| `GetDisplay()` | 返回当前显示对象。 |
| `GetLed()` | 返回 `SingleLed(GPIO42)`。 |
| `GetBacklight()` | 返回背光控制对象。 |
| `GetCamera()` | 返回摄像头对象。 |
| `InitializeI2c()` | 初始化 I2C0 和温度传感器。 |
| `InitializePowerRails()` | 打开 LCD / 背光电源轨。 |
| `InitializeAudioOutputPower()` | 打开音频功放 PA。 |
| `InitializeCharge()` | 初始化电池计并启动电池任务。 |
| `InitializeCst816sTouchPad()` | 扫描并初始化触摸。 |
| `InitializeImu()` | 探测并初始化 QMI8658。 |
| `InitializeSdCard()` | 初始化并挂载 SD 卡。 |
| `InitializeSpi()` | 初始化 LCD QSPI 总线。 |
| `InitializeSt77916Display()` | 初始化 LCD 面板和显示对象。 |
| `InitializeButtons()` | 注册 Boot 按键事件。 |
| `InitializeLocalMediaAudio()` | 创建本地媒体音频队列和任务。 |
| `InitializeLocalMediaServer()` | 启动 HTTP 服务并注册 URI。 |
| `InitializeDashboard()` | 启动仪表盘任务。 |
| `EnterLocalMediaMode()` | 进入 WEB MEDIA。 |
| `ExitLocalMediaMode()` | 退出 WEB MEDIA。 |
| `EnterChipDeepSleep()` | 进入芯片深睡眠。 |

### 21.2 `Charge`

| 函数 | 作用 |
| --- | --- |
| `Printcharge()` | 读取 BQ27220 电压、电流、SOC。 |
| `TaskFunction()` | 500ms 周期读取电池数据。 |
| `IsValid()` | 电池数据是否有效。 |
| `GetVoltageMv()` | 获取电压 mV。 |
| `GetCurrentMa()` | 获取电流 mA。 |
| `GetSocPercent()` | 获取电量百分比。 |

### 21.3 `Qmi8658`

| 函数 | 作用 |
| --- | --- |
| `Probe()` | 读取 WHO_AM_I 并确认芯片。 |
| `Init()` | 复位并配置 IMU。 |
| `Update()` | 读取六轴和温度数据。 |
| `DumpRawOnce()` | 打印原始寄存器数据。 |
| `ReconfigureNoReset()` | 不复位重新配置 IMU。 |
| `ReadOutputBySingleRegs()` | 单寄存器 fallback 读取。 |
| `Ax/Ay/Az()` | 获取加速度 g。 |
| `Gx/Gy/Gz()` | 获取角速度 dps。 |
| `TempC()` | 获取温度 °C。 |
| `RawZero()` | 当前数据是否全零。 |
| `SingleRegFallbackUsed()` | 是否使用了单寄存器 fallback。 |

### 21.4 `Cst816s`

| 函数 | 作用 |
| --- | --- |
| `UpdateTouchPoint()` | 读取触摸点数量和坐标。 |
| `CheckTouchEvent()` | 判断 PRESS/HOLD/RELEASE。 |
| `GetTouchPoint()` | 获取当前触摸点。 |
| `WaitForTouchEvent()` | 等待 ISR 信号量。 |
| `NotifyTouchEvent()` | ISR 中通知触摸任务。 |
| `GetPressCount()` | 获取按压次数。 |
| `ResetPressCount()` | 清零按压次数。 |

## 22. 常用调试日志

| 日志关键字 | 含义 |
| --- | --- |
| `POWER_CTRL GPIO46 driven LOW` | 电源轨已打开。 |
| `PA_CTRL GPIO3 level=1` | 功放控制脚已拉高。 |
| `PCB version V1.0 / XiaoBa V1.0` | 检测到 ES8311，按小八 V1.0 映射运行。 |
| `ES8311 not found` | 未探测到 ES8311，仍保持小八固定 GPIO 映射。 |
| `I2C scan start/end` | 触摸初始化前进行 I2C 扫描。 |
| `Touch IC detected at 0xXX` | 检测到 CST 触摸芯片。 |
| `Touch IC not detected on I2C` | 未检测到触摸，启用 TP_INT fallback。 |
| `TOUCH PRESS` | 检测到按下。 |
| `TOUCH RELEASE` | 检测到松手。 |
| `Right-swipe detected` | 识别右滑，进入 WEB MEDIA。 |
| `Left-swipe detected` | 识别左滑，退出 WEB MEDIA。 |
| `QMI8658 ready at 0xXX` | IMU 初始化成功。 |
| `QMI8658 raw all zero` | IMU 数据全零，需要检查寄存器或硬件。 |
| `Battery display` | 电池显示文本更新。 |
| `Shake detected` | 检测到摇晃。 |
| `Shake stopped` | 摇晃结束。 |
| `SD mounted at /sdcard` | SD 卡挂载成功。 |
| `SD mount failed` | SD 卡挂载失败。 |
| `Local media HTTP server started` | 8080 HTTP 服务启动成功。 |
| `Local media page` | 进入 WEB MEDIA 后显示访问 URL。 |
| `Mode switched to local media` | 已进入 WEB MEDIA。 |
| `Mode switched to xiaozhi` | 已退出 WEB MEDIA。 |
| `Entering chip deep sleep` | 设备准备进入深睡眠。 |

## 23. 常见问题排查

### 23.1 屏幕不亮

优先检查：

- `POWER_CTRL(GPIO46)` 是否被拉低。
- `DISPLAY_BACKLIGHT_PIN(GPIO44)` 是否输出正确。
- `DISPLAY_BACKLIGHT_OUTPUT_INVERT` 是否符合硬件背光极性。
- 初始化日志中是否出现背光诊断 HIGH/LOW。
- LCD QSPI 引脚是否与硬件一致。
- LCD RST GPIO47 是否连接正确。

### 23.2 有屏幕但无表情动画

检查：

- 是否启用 `CONFIG_USE_EMOTE_GEN_PLAYER=y`。
- 是否烧录 `emote-assets.bin` 到正确资源分区。
- `EmoteGenPlayerDisplay` 构造参数中的资源名是否为 `assets`。
- 分区表是否有足够空间放资源包。

### 23.3 无声音输出

检查：

- `AUDIO_CODEC_PA_PIN(GPIO3)` 是否拉高。
- 日志是否出现 `PA_CTRL GPIO3 level=1`。
- ES8311 I2C 是否能被探测到。
- I2S MCLK/BCLK/WS/DOUT 是否与硬件一致。
- `BoxAudioCodec::SelfTest()` 是否报错。

### 23.4 麦克风无输入

检查：

- ES7210 I2C 是否正常。
- I2S DIN GPIO12 是否正确。
- 采样率是否为 24kHz。
- `AUDIO_INPUT_REFERENCE` 是否符合算法/硬件需要。

### 23.5 触摸没有坐标

检查：

- I2C 扫描日志是否有触摸地址。
- `0xA7` chip ID 是否为 `0xB4` 到 `0xB8`。
- `TP_INT(GPIO4)` 按屏幕时是否会变化。
- 如果 I2C 触摸不可用，系统会退化为 TP_INT fallback，只能按屏幕切换 WEB MEDIA，不能判断左右滑。 

### 23.6 右滑无法进入 WEB MEDIA

检查：

- 当前设备状态是否为 Idle，非 Idle 会显示 BUSY。
- 触摸是否能产生 PRESS/HOLD/RELEASE。
- 滑动距离是否超过 60 像素。
- 水平方向距离是否大于竖直方向 2 倍。
- 如果没有 I2C 坐标，当前只能通过 TP_INT fallback 按压切换，无法识别右滑。

### 23.7 浏览器打不开 WEB MEDIA 页面

检查：

- 设备是否已连接 WiFi。
- 是否已经进入 WEB MEDIA 并在屏幕显示 `http://<ip>:8080`。
- 手机/电脑是否和设备在同一局域网。
- 浏览器访问地址是否为 `http://设备IP:8080`。
- 日志是否显示 `Local media HTTP server started`。
- 路由器是否隔离了无线客户端。

### 23.8 上传图片失败

检查：

- 是否先进入 WEB MEDIA。
- body 是否正好 259200 字节。
- 是否为 RGB565 格式。
- 是否使用 POST `/image`。
- 如果浏览器网页上传失败，先点 `Check Status` 查看模式。

### 23.9 音频播放卡顿或失败

检查：

- 是否使用 24kHz、16bit、mono PCM。
- `/audio` 单包是否不超过 48000 字节。
- 队列是否满，是否返回 `audio queue full`。
- WiFi 信号是否稳定。
- 当前 WiFi 是否保持性能模式。
- 播放前是否有其他语音助手输出占用 Codec。

### 23.10 IMU 无数据

检查：

- QMI8658 地址是否为 `0x6B` 或 `0x6A`。
- WHO_AM_I 是否为 `0x05`。
- 当前是否处于 Idle。
- 是否刚触摸过屏幕，触摸后 5 秒内 IMU 会被禁止读取。
- 是否处于 WEB MEDIA，WEB MEDIA 中 Dashboard 跳过 IMU。
- 是否出现 `QMI8658 raw all zero`。

### 23.11 SD 卡挂载失败

检查：

- SD 卡是否格式化为 FAT/FAT32。
- CS/SCK/MOSI/MISO 是否对应 GPIO16/17/18/8。
- SD 卡是否供电稳定。
- 日志是否有 `SD SPI bus init failed` 或 `SD mount failed`。
- 当前设置不会自动格式化 SD 卡，`format_if_mount_failed=false`。

## 24. 编译和烧录建议

基础命令：

```bash
idf.py set-target esp32s3
idf.py build
idf.py flash monitor
```

如果修改了 sdkconfig、分区、资源或板级配置，建议：

```bash
idf.py reconfigure
idf.py build
idf.py flash monitor
```

如果修改了分区表或资源分区位置，建议执行完整擦除后重新烧录，避免旧分区数据残留。

## 25. 维护注意事项

- **不要随意改变 I2C 访问策略**: 触摸、电池、IMU 共用 I2C0，IMU 必须让位触摸。
- **不要在触摸路径里加入长时间阻塞**: 会造成点击/滑动迟钝。
- **不要在 WEB MEDIA 中重新打开唤醒词**: 当前设计进入 WEB MEDIA 后关闭唤醒词，退出后恢复。
- **不要删除 TP_INT fallback**: 它用于触摸 I2C 不稳定或硬件诊断时继续操作 WEB MEDIA。
- **不要把本地音频队列改得过小**: 过小容易造成浏览器上传分块时卡顿或 queue full。
- **不要忽略 POWER_CTRL 低有效**: LCD 和背光依赖该电源轨。
- **不要把 WiFi 降到省电模式**: 本地媒体 HTTP 上传对实时性有要求，当前强制性能模式。
- **修改显示资源时要确认分区容量**: `emote-assets.bin` 较大，需要资源分区足够。
- **修改 LCD 引脚时同时检查 SPI host**: LCD 使用 SPI2，SD 使用 SPI3，二者不能混淆。
- **修改深睡眠逻辑时注意 GPIO hold**: 唤醒后必须释放 hold，否则 GPIO 电平可能无法改变。

## 26. 快速使用流程

### 26.1 普通小智模式

```text
开机
  -> 初始化硬件
  -> 连接 WiFi / 配网
  -> 进入 Idle
  -> 唤醒词或点击屏幕/Boot 开始对话
  -> 对话结束回到 Idle
  -> Dashboard 显示电池和 IMU 信息
```

### 26.2 进入本地媒体模式

```text
设备处于 Idle
  -> 右滑屏幕
  -> 屏幕显示 WEB MEDIA 和 http://设备IP:8080
  -> 手机/电脑浏览器打开该地址
  -> 上传图片或音频
```

### 26.3 退出本地媒体模式

```text
WEB MEDIA 中
  -> 左滑屏幕
  -> 停止音频
  -> 恢复表情动画
  -> 恢复唤醒词检测
  -> 回到 XIAOZHI 模式
```

如果触摸 I2C 不可用但 TP_INT 有反应：

```text
按一下屏幕 -> 进入 WEB MEDIA
再按一下屏幕 -> 退出 WEB MEDIA
```

## 27. 总结

该 `esp-vocat` 板级实现已经不只是基础 ESP-VoCat 适配，而是针对小八机器人 V1.0 做了完整的硬件和交互集成：

- 通过 `config.h` 固定小八 V1.0 的 LCD、音频、触摸、SD、电源、背光和 IMU 引脚。
- 通过 `esp_vocat.cc` 完成电源、I2C、音频、显示、触摸、电池、IMU、SD、本地 HTTP 服务、深睡眠等功能。
- 使用 EmoteGenPlayer 表情资源作为主要 UI。
- 通过右滑/左滑实现 XIAOZHI 与 WEB MEDIA 双模式切换。
- 通过 I2C 互斥和触摸后 5 秒 IMU 屏蔽机制，保证触摸优先。
- 通过 Dashboard 在空闲时显示电池、IMU 和摇晃表情反馈。
- 通过 8080 HTTP 服务扩展了浏览器上传图片和播放音频的能力。

整体代码的核心原则是：**保证触摸和语音助手主体验优先，同时扩展本地多媒体展示、姿态反馈和电源管理能力**。
