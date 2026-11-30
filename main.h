#ifndef MAIN_H
#define MAIN_H
#include <stdint.h>
#include <stdatomic.h>

#include "libretro.h"

struct retro_core {
    void *handle;
    struct retro_system_info rsi;
    void (*retro_set_environment)(retro_environment_t);
    void (*retro_set_video_refresh)(retro_video_refresh_t);
    void (*retro_set_audio_sample)(retro_audio_sample_t);
    void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*retro_set_input_poll)(retro_input_poll_t);
    void (*retro_set_input_state)(retro_input_state_t);
    void (*retro_init)(void);
    void (*retro_deinit)(void);
    unsigned (*retro_api_version)(void);
    void (*retro_get_system_info)(struct retro_system_info *info);
    void (*retro_get_system_av_info)(struct retro_system_av_info *info);
    void (*retro_set_controller_port_device)(unsigned port, unsigned device);
    void (*retro_reset)(void);
    void (*retro_run)(void);
    size_t (*retro_serialize_size)(void);
    bool (*retro_serialize)(void *data, size_t size);
    bool (*retro_unserialize)(const void *data, size_t size);
    void (*retro_cheat_reset)(void);
    void (*retro_cheat_set)(unsigned index, bool enabled, const char *code);
    bool (*retro_load_game)(const struct retro_game_info *game);
    bool (*retro_load_game_special)(unsigned game_type, const struct retro_game_info *info, size_t num_info);
    void (*retro_unload_game)(void);
    unsigned (*retro_get_region)(void);
    void *(*retro_get_memory_data)(unsigned id);
    size_t (*retro_get_memory_size)(unsigned id);
};

enum rt_controls {
    JOYPAD_BUTTONS = 0,
    JOYPAD_LEFT_X = 1,
    JOYPAD_LEFT_Y = 2,
    JOYPAD_RIGHT_X = 3,
    JOYPAD_RIGHT_Y = 4,
    MOUSE_BUTTONS = 5,
    MOUSE_X = 6,
    MOUSE_Y = 7,
    CONTROLS_MAX = 8,
    POINTER_X = 8, // lightpen/pointer
    POINTER_Y = 9, // lightpen/pointer
    LIGHT_BUTTONS = 10, // reuse 0?
    POINTER_PRESSED = 11, // reuse 0?
    POINTER_COUNT = 12, // what is this?
};

enum rt_message_type {
    LOAD_GAME = 1,
    START_GAME,
    PAUSE_GAME,
    LOAD_STATE,
    PREVIEW_STATE,
    DELETE_STATE,
    QUIT_CORE,
    SAVE_STATE,
    UNLOAD_GAME,
    FF_GAME,
    OPTION_SET, // char*[]
    SYNC_ON,
    SYNC_OFF,
    RESET_GAME,
    OPTION_DESC,
};

struct video_frame {
    int w, h, pitch, fmt;
    float aspect;
    atomic_flag mutex;
    int id;
};

struct message_keyboard_data {
        int type;
        uint8_t data[(RETROK_LAST + 7) >> 3];
    };
    struct message_input_data {
        int type;
        int port;
        int16_t data[CONTROLS_MAX];
    };
    struct message_video_out {
        int type;
        int posx, posy;
        int zoom;
    };
#define SAVE_STATE_ID_TITLE -2
#define SAVE_STATE_ID_AUTO -1
struct message_save_state {
    int type;
    int id;
};
#define MAX_PORTS 4
#define MAX_FRAME_SLOTS 6
struct shared_memory {
    struct slot_state {
        uint8_t frame_data[800*600*4];
        struct video_frame frame;
        int64_t timestamp;
        int32_t playtime_s;
        int32_t slot_pos, slot_prev_pos;
        int32_t slot_id;
    } slots[MAX_FRAME_SLOTS];
    atomic_flag saves_mutex;
    int32_t saves_changed;
    int32_t save_pos;
    uint8_t keyboard_state[(RETROK_LAST + 7) >> 3];
    int16_t joypad_state[MAX_PORTS][CONTROLS_MAX];
};
#define SHARED_MEM_SIZE (sizeof(struct shared_memory))

#include <stdatomic.h>
#define acquire(m) while (atomic_flag_test_and_set(m))
#define release(m) atomic_flag_clear(m)

#endif
