#pragma once

#include "sdkconfig.h"

#if CONFIG_USE_EMOTE_GEN_PLAYER

#include "display.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <atomic>
#include <vector>

#include "emote_gen_player.h"

namespace emote {

// Display backend that drives espressif2022/esp_emote_gen_player over an
// existing ESP-LCD panel. Animation clips are loaded from a mmap pack
// flashed to the "assets" partition (see CONFIG_FLASH_EMOTE_GEN_ASSETS).
// Xiaozhi emotion strings and Lang::Strings::* status strings are mapped
// to the clip names produced by ESP Emote GFX Packer NEXT.
class EmoteGenPlayerDisplay : public Display {
public:
    EmoteGenPlayerDisplay(esp_lcd_panel_handle_t panel,
                          esp_lcd_panel_io_handle_t panel_io,
                          int width, int height,
                          const char* partition_label = "assets");
    virtual ~EmoteGenPlayerDisplay();

    virtual void SetEmotion(const char* emotion) override;
    virtual void SetStatus(const char* status) override;
    virtual void SetChatMessage(const char* role, const char* content) override;
    virtual void SetTheme(Theme* theme) override;
    virtual void ShowNotification(const char* notification, int duration_ms = 3000) override;
    virtual void UpdateStatusBar(bool update_all = false) override;
    virtual void SetPowerSaveMode(bool on) override;
    void SetBatteryText(const char* text);
    bool ShowCenterText(const char* text);
    bool ShowRgb565Image(const uint8_t* data, size_t size, int width, int height);
    bool ShowRgb565Image(std::vector<uint8_t>&& data, int width, int height);
    void SetAnimationVisible(bool visible);

    emote_gen_player_handle_t GetPlayerHandle() const { return player_; }

private:
    virtual bool Lock(int timeout_ms = 0) override;
    virtual void Unlock() override;

    enum class SwitchMode {
        kImmediate,   // emote_gen_player_anim_now_name
        kFade,        // emote_gen_player_anim_fade_name (drain then switch)
    };

    struct SwitchMsg {
        char name[64];
        SwitchMode mode;
    };

    void EnqueueClip(const char* name, SwitchMode mode);
    static void SwitchWorker(void* arg);

    static void OnFlush(int x1, int y1, int x2, int y2, const void* data,
                        emote_gen_player_handle_t handle);
    static bool OnFlushIoReady(esp_lcd_panel_io_handle_t panel_io,
                               esp_lcd_panel_io_event_data_t* edata,
                               void* user_ctx);

    emote_gen_player_handle_t player_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    std::vector<uint8_t> image_buffer_;
    gfx_image_dsc_t image_dsc_ = {};
    gfx_obj_t* image_obj_ = nullptr;
    gfx_obj_t* center_label_obj_ = nullptr;

    QueueHandle_t switch_queue_ = nullptr;
    TaskHandle_t switch_task_ = nullptr;
    std::atomic<bool> animation_visible_{true};

    char last_clip_[64] = {0};
    char idle_clip_[64] = {0};
};

}  // namespace emote

#endif  // CONFIG_USE_EMOTE_GEN_PLAYER
