#include "emote_gen_player_display.h"

#if CONFIG_USE_EMOTE_GEN_PLAYER

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <utility>

#include <esp_log.h>

#include "assets/lang_config.h"

LV_FONT_DECLARE(font_puhui_20_4);

namespace emote {

namespace {

constexpr const char* TAG = "EmoteGenPlayer";

// File-local pointer to the active panel handle used by the gfx flush
// callback. esp_emote_gen_player_t exposes no user_data slot, so we rely on
// the single-display assumption that holds across the project.
esp_lcd_panel_handle_t s_panel_handle = nullptr;

// -----------------------------------------------------------------------------
// Emotion / state -> clip name mapping for the bundled "two eyes" pack
// (ESP Emote GFX Packer NEXT export, see boards/esp-vocat/emote-assets.bin).
// Clip names produced by Packer NEXT are kept verbatim so the lookup matches
// the strings embedded in the binary index.json.
// -----------------------------------------------------------------------------

struct ClipMap {
    const char* key;
    const char* clip;
};

constexpr ClipMap kEmotionMap[] = {
    // Core idle / neutral
    {"neutral",            "smile_static"},
    {"idle",               "smile_static"},
    {"staticstate",        "smile_static"},

    // Positive emotions
    {"happy",              "smile_05s"},
    {"laughing",           "laugh_05s_10"},
    {"funny",              "snigger_10s"},
    {"silly",              "snigger_10s"},
    {"winking",            "snigger_10s"},
    {"loving",             "smile_05s"},
    {"kissy",              "yummy_20_s"},
    {"delicious",          "yummy_20_s"},
    {"confident",          "confident_08"},
    {"relaxed",            "leisure_05s_"},
    {"embarrassed",        "shy_20s_40s"},

    // Negative / heavy emotions
    {"sad",                "sad_05s15s"},
    {"crying",             "cry_10s_20s"},
    {"angry",              "angry_20s"},

    // Surprise / shock
    {"panic",              "panic_05s_15"},
    {"surprised",          "panic_05s_15"},
    {"shocked",            "shocked_05s_"},

    // Thinking / confused
    {"thinking",           "ponder_05s"},
    {"confused",           "question_05s"},

    // Sleep / mute
    {"sleepy",             "asleep_215s"},
    {"mute",               "mute_05s"},
    {"yawn",               "yawn_20s"},
    {"sigh",               "sigh_20s_40s"},
    {"mock",               "mock_05s"},

    // Activity (mostly used by IMU shake / touch feedback)
    {"badminton",          "badminton_12"},
    {"music",              "music_25s"},
    {"investigate",        "investigate_"},

    // FontAwesome glyph names emitted by application.cc Alert(): map them to
    // sensible eye animations so the gen_player has something to show.
    {"triangle_exclamation", "panic_05s_15"},
    {"circle_xmark",         "shocked_05s_"},
    {"cloud_slash",          "panic_05s_15"},
    {"cloud_arrow_down",     "ponder_05s"},
    {"download",             "ponder_05s"},
    {"link",                 "investigate_"},
    {"microchip_ai",         "ponder_05s"},
};

constexpr const char* kDefaultIdleClip   = "smile_static";
constexpr const char* kListeningClip     = "investigate_";
constexpr const char* kSpeakingClip      = "smile_05s";
constexpr const char* kErrorClip         = "panic_05s_15";
constexpr const char* kConnectingClip    = "ponder_05s";
constexpr const char* kSleepClip         = "asleep_215s";

const char* MapEmotion(const char* emotion)
{
    if (emotion == nullptr || emotion[0] == '\0') {
        return kDefaultIdleClip;
    }
    for (const auto& entry : kEmotionMap) {
        if (std::strcmp(emotion, entry.key) == 0) {
            return entry.clip;
        }
    }
    return kDefaultIdleClip;
}

const char* MapStatus(const char* status)
{
    if (status == nullptr || status[0] == '\0') {
        return nullptr;
    }
    if (std::strcmp(status, Lang::Strings::LISTENING) == 0) {
        return kListeningClip;
    }
    if (std::strcmp(status, Lang::Strings::SPEAKING) == 0) {
        return kSpeakingClip;
    }
    if (std::strcmp(status, Lang::Strings::STANDBY) == 0) {
        return kDefaultIdleClip;
    }
    if (std::strcmp(status, Lang::Strings::ERROR) == 0) {
        return kErrorClip;
    }
    if (std::strcmp(status, Lang::Strings::CONNECTING) == 0) {
        return kConnectingClip;
    }
    return nullptr;  // do not override the active clip
}

}  // namespace

// -----------------------------------------------------------------------------
// Static callbacks
// -----------------------------------------------------------------------------

void EmoteGenPlayerDisplay::OnFlush(int x1, int y1, int x2, int y2,
                                    const void* data,
                                    emote_gen_player_handle_t handle)
{
    (void)handle;
    if (s_panel_handle != nullptr) {
        esp_lcd_panel_draw_bitmap(s_panel_handle, x1, y1, x2, y2, data);
    }
}

bool EmoteGenPlayerDisplay::OnFlushIoReady(esp_lcd_panel_io_handle_t panel_io,
                                           esp_lcd_panel_io_event_data_t* edata,
                                           void* user_ctx)
{
    (void)panel_io;
    (void)edata;
    auto* handle = static_cast<emote_gen_player_handle_t>(user_ctx);
    if (handle != nullptr) {
        emote_gen_player_notify_flush_finished(handle);
    }
    return true;
}

// -----------------------------------------------------------------------------
// Worker task: serialize anim switches off the render-lock holding contexts.
// -----------------------------------------------------------------------------

void EmoteGenPlayerDisplay::SwitchWorker(void* arg)
{
    auto* self = static_cast<EmoteGenPlayerDisplay*>(arg);
    SwitchMsg msg;
    while (true) {
        if (xQueueReceive(self->switch_queue_, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (self->player_ == nullptr) {
            continue;
        }
        if (!self->animation_visible_.load(std::memory_order_relaxed)) {
            continue;
        }
        esp_err_t err;
        if (msg.mode == SwitchMode::kFade) {
            err = emote_gen_player_anim_fade_name(self->player_, msg.name);
            if (err == ESP_ERR_NOT_FOUND) {
                err = emote_gen_player_anim_now_name(self->player_, msg.name);
            }
        } else {
            err = emote_gen_player_anim_now_name(self->player_, msg.name);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "switch to '%s' failed: %s", msg.name, esp_err_to_name(err));
        }
    }
}

void EmoteGenPlayerDisplay::EnqueueClip(const char* name, SwitchMode mode)
{
    if (name == nullptr || name[0] == '\0' || switch_queue_ == nullptr ||
        !animation_visible_.load(std::memory_order_relaxed)) {
        return;
    }
    if (std::strcmp(name, last_clip_) == 0) {
        return;  // already showing
    }
    SwitchMsg msg{};
    std::snprintf(msg.name, sizeof(msg.name), "%s", name);
    msg.mode = mode;
    std::snprintf(last_clip_, sizeof(last_clip_), "%s", name);
    if (xQueueSend(switch_queue_, &msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "switch queue full, drop '%s'", name);
    }
}

// -----------------------------------------------------------------------------
// EmoteGenPlayerDisplay implementation
// -----------------------------------------------------------------------------

EmoteGenPlayerDisplay::EmoteGenPlayerDisplay(esp_lcd_panel_handle_t panel,
                                             esp_lcd_panel_io_handle_t panel_io,
                                             int width, int height,
                                             const char* partition_label)
    : panel_(panel), panel_io_(panel_io)
{
    width_ = width;
    height_ = height;
    s_panel_handle = panel;
    std::snprintf(idle_clip_, sizeof(idle_clip_), "%s", kDefaultIdleClip);

    emote_gen_player_config_t cfg = {};
    cfg.flags.swap = true;
    cfg.flags.double_buffer = true;
    cfg.flags.buff_dma = true;
    cfg.flags.buff_spiram = false;
    cfg.gfx_emote.h_res = width;
    cfg.gfx_emote.v_res = height;
    cfg.gfx_emote.fps = 30;
    cfg.buffers.buf_pixels = static_cast<size_t>(width) * 16U;
    cfg.task.task_priority = 5;
    cfg.task.task_stack = 6 * 1024;
    cfg.task.task_affinity = 0;
    cfg.task.task_stack_in_ext = false;
    cfg.flush_cb = &EmoteGenPlayerDisplay::OnFlush;
    cfg.update_cb = nullptr;

    player_ = emote_gen_player_init(&cfg);
    if (player_ == nullptr) {
        ESP_LOGE(TAG, "emote_gen_player_init failed");
        return;
    }

    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = &EmoteGenPlayerDisplay::OnFlushIoReady,
    };
    esp_lcd_panel_io_register_event_callbacks(panel_io, &cbs, player_);

    emote_gen_player_data_t assets = {};
    assets.type = EMOTE_GEN_PLAYER_SOURCE_PARTITION;
    assets.source.partition_label = partition_label;
    assets.flags.mmap_enable = 1;
    esp_err_t err = emote_gen_player_mount_assets(player_, &assets);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mount_assets(%s) failed: %s",
                 partition_label ? partition_label : "(null)",
                 esp_err_to_name(err));
        emote_gen_player_deinit(player_);
        player_ = nullptr;
        return;
    }

    size_t entries = emote_gen_player_get_index_count(player_);
    ESP_LOGI(TAG, "mounted '%s', %u clip(s)", partition_label, static_cast<unsigned>(entries));
    for (size_t i = 0; i < entries; i++) {
        const auto* e = emote_gen_player_get_index_entry(player_, i);
        if (e != nullptr) {
            ESP_LOGI(TAG, "  [%2u] %s", static_cast<unsigned>(i), e->name);
        }
    }

    switch_queue_ = xQueueCreate(8, sizeof(SwitchMsg));
    if (switch_queue_ != nullptr) {
        xTaskCreatePinnedToCore(&EmoteGenPlayerDisplay::SwitchWorker,
                                "emote_sw", 4 * 1024, this, 5,
                                &switch_task_, 1);
    } else {
        ESP_LOGE(TAG, "failed to create switch queue");
    }

    // Kick off the default idle animation immediately.
    if (emote_gen_player_anim_now_name(player_, kDefaultIdleClip) == ESP_OK) {
        std::snprintf(last_clip_, sizeof(last_clip_), "%s", kDefaultIdleClip);
    }
}

EmoteGenPlayerDisplay::~EmoteGenPlayerDisplay()
{
    if (switch_task_ != nullptr) {
        vTaskDelete(switch_task_);
        switch_task_ = nullptr;
    }
    if (switch_queue_ != nullptr) {
        vQueueDelete(switch_queue_);
        switch_queue_ = nullptr;
    }
    if (player_ != nullptr) {
        emote_gen_player_deinit(player_);
        player_ = nullptr;
    }
    s_panel_handle = nullptr;
}

void EmoteGenPlayerDisplay::SetEmotion(const char* emotion)
{
    if (player_ == nullptr || emotion == nullptr) {
        return;
    }
    const char* clip = MapEmotion(emotion);
    ESP_LOGI(TAG, "SetEmotion '%s' -> '%s'", emotion, clip);
    EnqueueClip(clip, SwitchMode::kFade);
}

void EmoteGenPlayerDisplay::SetStatus(const char* status)
{
    if (player_ == nullptr || status == nullptr) {
        return;
    }
    const char* clip = MapStatus(status);
    ESP_LOGI(TAG, "SetStatus '%s' -> '%s'", status, clip ? clip : "(no-op)");
    if (clip != nullptr) {
        EnqueueClip(clip, SwitchMode::kFade);
    }
    // Always update the on-screen tip strip with the human-readable status.
    emote_gen_player_set_tip_text(player_, status);
}

void EmoteGenPlayerDisplay::SetChatMessage(const char* role, const char* content)
{
    if (player_ == nullptr || content == nullptr) {
        return;
    }
    (void)role;
    // The gen_player only exposes the top tip label; reuse it for short
    // notifications (e.g. WiFi config QR text is left to other widgets).
    emote_gen_player_set_tip_text(player_, content);
}

void EmoteGenPlayerDisplay::SetTheme(Theme* theme)
{
    (void)theme;
}

void EmoteGenPlayerDisplay::ShowNotification(const char* notification, int duration_ms)
{
    (void)duration_ms;
    if (player_ != nullptr && notification != nullptr) {
        emote_gen_player_set_tip_text(player_, notification);
    }
}

void EmoteGenPlayerDisplay::SetBatteryText(const char* text)
{
    if (player_ != nullptr) {
        emote_gen_player_set_battery_text(player_, text);
    }
}

bool EmoteGenPlayerDisplay::ShowCenterText(const char* text)
{
    if (player_ == nullptr) {
        return false;
    }

    auto gfx = emote_gen_player_get_gfx_handle(player_);
    auto disp = emote_gen_player_get_disp(player_);
    if (gfx == nullptr || disp == nullptr) {
        return false;
    }

    if (gfx_emote_lock(gfx) != ESP_OK) {
        return false;
    }

    if (center_label_obj_ == nullptr) {
        center_label_obj_ = gfx_label_create(disp);
        if (center_label_obj_ != nullptr) {
            gfx_obj_set_size(center_label_obj_, width_ - 24, 120);
            gfx_label_set_text_align(center_label_obj_, GFX_TEXT_ALIGN_CENTER);
            gfx_label_set_long_mode(center_label_obj_, GFX_LABEL_LONG_WRAP);
            gfx_label_set_font(center_label_obj_, (void *)&font_puhui_20_4);
            gfx_label_set_color(center_label_obj_, GFX_COLOR_HEX(0xFFFFFF));
            gfx_label_set_bg_enable(center_label_obj_, true);
            gfx_label_set_bg_color(center_label_obj_, GFX_COLOR_HEX(0x000000));
            gfx_label_set_opa(center_label_obj_, 255);
        }
    }

    bool ok = center_label_obj_ != nullptr;
    if (ok) {
        ok = gfx_label_set_text(center_label_obj_, text != nullptr ? text : "") == ESP_OK &&
             gfx_obj_align(center_label_obj_, GFX_ALIGN_CENTER, 0, 0) == ESP_OK &&
             gfx_obj_set_visible(center_label_obj_, text != nullptr && text[0] != '\0') == ESP_OK;
    }
    gfx_emote_unlock(gfx);
    return ok;
}

bool EmoteGenPlayerDisplay::ShowRgb565Image(const uint8_t* data, size_t size, int width, int height)
{
    if (player_ == nullptr || data == nullptr || width <= 0 || height <= 0) {
        return false;
    }
    size_t expected_size = static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(uint16_t);
    if (size != expected_size) {
        ESP_LOGW(TAG, "invalid RGB565 image size: %u, expected: %u",
                 static_cast<unsigned>(size), static_cast<unsigned>(expected_size));
        return false;
    }

    std::vector<uint8_t> image(data, data + size);
    return ShowRgb565Image(std::move(image), width, height);
}

bool EmoteGenPlayerDisplay::ShowRgb565Image(std::vector<uint8_t>&& data, int width, int height)
{
    if (player_ == nullptr || data.empty() || width <= 0 || height <= 0) {
        return false;
    }
    size_t expected_size = static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(uint16_t);
    if (data.size() != expected_size) {
        ESP_LOGW(TAG, "invalid RGB565 image size: %u, expected: %u",
                 static_cast<unsigned>(data.size()), static_cast<unsigned>(expected_size));
        return false;
    }

    auto gfx = emote_gen_player_get_gfx_handle(player_);
    auto disp = emote_gen_player_get_disp(player_);
    if (gfx == nullptr || disp == nullptr) {
        return false;
    }

    if (gfx_emote_lock(gfx) != ESP_OK) {
        return false;
    }
    image_buffer_ = std::move(data);
    image_dsc_ = {};
    image_dsc_.header.magic = C_ARRAY_HEADER_MAGIC;
    image_dsc_.header.cf = GFX_COLOR_FORMAT_RGB565;
    image_dsc_.header.w = width;
    image_dsc_.header.h = height;
    image_dsc_.header.stride = width * sizeof(uint16_t);
    image_dsc_.data_size = image_buffer_.size();
    image_dsc_.data = image_buffer_.data();

    if (image_obj_ == nullptr) {
        image_obj_ = gfx_img_create(disp);
    }
    bool ok = image_obj_ != nullptr;
    if (ok) {
        if (center_label_obj_ != nullptr) {
            gfx_obj_set_visible(center_label_obj_, false);
        }
        ok = gfx_img_set_src(image_obj_, &image_dsc_) == ESP_OK &&
             gfx_obj_align(image_obj_, GFX_ALIGN_CENTER, 0, 0) == ESP_OK &&
             gfx_obj_set_visible(image_obj_, true) == ESP_OK;
    }
    gfx_emote_unlock(gfx);
    return ok;
}

void EmoteGenPlayerDisplay::SetAnimationVisible(bool visible)
{
    if (player_ != nullptr) {
        animation_visible_.store(visible, std::memory_order_relaxed);
        if (!visible && switch_queue_ != nullptr) {
            xQueueReset(switch_queue_);
        }
        emote_gen_player_set_anim_visible(player_, visible);
        auto gfx = emote_gen_player_get_gfx_handle(player_);
        if (visible && gfx != nullptr && gfx_emote_lock(gfx) == ESP_OK) {
            if (image_obj_ != nullptr) {
                gfx_obj_set_visible(image_obj_, false);
            }
            if (center_label_obj_ != nullptr) {
                gfx_obj_set_visible(center_label_obj_, false);
            }
            gfx_emote_unlock(gfx);
        }
    }
}

void EmoteGenPlayerDisplay::UpdateStatusBar(bool update_all)
{
    (void)update_all;
}

void EmoteGenPlayerDisplay::SetPowerSaveMode(bool on)
{
    if (player_ == nullptr) {
        return;
    }
    if (on) {
        EnqueueClip(kSleepClip, SwitchMode::kFade);
    } else {
        EnqueueClip(kDefaultIdleClip, SwitchMode::kFade);
    }
}

bool EmoteGenPlayerDisplay::Lock(int timeout_ms)
{
    (void)timeout_ms;
    return true;
}

void EmoteGenPlayerDisplay::Unlock()
{
}

}  // namespace emote

#endif  // CONFIG_USE_EMOTE_GEN_PLAYER
