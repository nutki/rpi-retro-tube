#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include "libretro.h"
#include <stdarg.h>
#include <signal.h>
#include <sys/types.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/prctl.h>
#include "main.h"
#include "mainlog.h"
#include "mainsave.h"
#include <stdatomic.h>
#define MAX_FF_X_SPEED 5

int play_state = 0;

void retro_set_led_state(int led, int state) {
    rt_log("LED: %d %d\n", led, state);
}
void retro_log(enum retro_log_level level, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    rt_log_v(fmt, level, args);
    va_end(args);
}

#include <alsa/asoundlib.h>
snd_pcm_t *alsa;
double audio_buffer_level = 0;
int audio_reset_count = 0;
int64_t audio_wait = 0;
void alsa_init(int fq) {
    int err;
    if ((err = snd_pcm_open(&alsa, "default:CARD=Headset", SND_PCM_STREAM_PLAYBACK, 0)) < 0) {
        printf("Playback open error: %s\n", snd_strerror(err));
        exit(EXIT_FAILURE);
    }
    if ((err = snd_pcm_set_params(alsa,
                      SND_PCM_FORMAT_S16,
                      SND_PCM_ACCESS_RW_INTERLEAVED,
                      2,
                      fq,
                      1,
                      100000)) < 0) {   /* 0.1sec */
        printf("Playback open error: %s\n", snd_strerror(err));
        exit(EXIT_FAILURE);
    }
}
uint32_t tmp_audio_buffer[4096];
void alsa_write(int16_t *buffer, int len) {
    snd_pcm_sframes_t f1 = -1,f2=-1;
    if (play_state == 2) {
        len /= MAX_FF_X_SPEED;
        for (int i = 1; i < len; i++) {
            buffer[i * 2] = buffer[i * 2 * MAX_FF_X_SPEED];
            buffer[i * 2 + 1] = buffer[i * 2 * MAX_FF_X_SPEED + 1];
        }
    }
    int64_t t0 = timestamp();
    if (!alsa) {
        rt_log("audio frame without alsa (%d)\n", len);
        return;
    }
    int e = snd_pcm_avail_delay(alsa, &f1, &f2);
    if (e < 0) {
        snd_pcm_recover(alsa, e, 1);
        e = snd_pcm_avail_delay(alsa, &f1, &f2);
        audio_reset_count++;
    }
    audio_buffer_level = !e && f1 + f2 ? 100. * f2 / (f1 + f2) : -1;
    e = snd_pcm_writei(alsa, buffer, len);
    if (e < 0) {
        snd_pcm_recover(alsa, e, 1);
        snd_pcm_writei(alsa, buffer, len);
        audio_reset_count++;
    } else if (e < len) {
        rt_log("alsa short write (expected %i, wrote %li)\n", len, e);
    }
    audio_wait += timestamp() - t0;
}

enum retro_pixel_format pixel_format;
struct retro_system_av_info rsavi;
retro_keyboard_event_t retro_keyboard_event = 0;
uint8_t keyboardstate[RETROK_LAST];

struct core_options {
    char *key;
    char *value;
} core_options[1024];
int num_core_options = 0;

const char *get_option(const char *key) {
    const struct core_options *option = core_options;
    for(; option; option++) {
//        rt_log("%p %s\n", option, option->key);
        if (!option->key) break;
        if (!strcmp(key, option->key)) {
//            rt_log("option found %s = %s\n", key, option->default_value);
            return option->value;
        }
    }
    rt_log("option not found %s\n", key);
//    exit(0);
    return NULL;
}
char framebuffer[1024*1024*100];
int core_needs_reset = 0;
bool retro_environment(unsigned int cmd, void *data) {
//    rt_log("ENV: cmd %d\n", cmd & 255);
    switch(cmd) {
        case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION: {
            unsigned *version = data;
            *version = 0;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION\n");
            return true;
        }
        case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE: {
            //struct retro_rumble_interface *iface;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE\n");
            return false;            
        }
        case RETRO_ENVIRONMENT_GET_CAN_DUPE: {
            bool *can_dupe = data;
            *can_dupe = true;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_CAN_DUPE\n");
            return true;
        }
        case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL: {
            const unsigned *level = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL %d\n", *level);
            return true;
        }
        case RETRO_ENVIRONMENT_GET_LANGUAGE: {
            unsigned *lang = data;
            *lang = 0;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_LANGUAGE\n");
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY: {
            void **ptr = data;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY\n");
            *ptr = ".";
            return true;
        }
        case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY: {
            void **ptr = data;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY\n");
            *ptr = ".";
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: {
            void **ptr = data;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY\n");
            *ptr = ".";
            return true;
        }
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: {
            unsigned *version = data;
            *version = 2;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION = %d\n", *version); 
            return true;
        }
        case RETRO_ENVIRONMENT_SET_VARIABLES: {
            const struct retro_variable *variables = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_VARIABLES\n");
            for(; variables->key; variables++) {
                core_options[num_core_options].key = strdup(variables->key);
                const char *default_value = strstr(variables->value, "; ");
                if (!default_value) {
                    rt_log("BAD value %s\n", variables->value);
                    exit(0);
                }
                default_value+=2;
                const char *default_value_end = strchr(default_value, '|');
                if (!default_value_end) {
                    rt_log("BAD value %s\n", variables->value);
                    exit(0);
                }
                core_options[num_core_options].value = strndup(default_value, default_value_end - default_value);
                rt_log("ENV: VAR '%s' = (%s) '%s'\n", variables->key, core_options[num_core_options].value, variables->value);
                num_core_options++;
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS: {
            const struct retro_core_option_definition *option = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_CORE_OPTIONS\n");
            for(; option->key; option++) {
                  core_options[num_core_options].key = strdup(option->key);
                  core_options[num_core_options].value = strdup(option->default_value);
                  num_core_options++;
                rt_log("ENV: VAR '%s' = '%s'\n", option->key, option->default_value);
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
            rt_log("ENV: RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL\n");
            const struct retro_core_option_definition **options_intl = data, *option = options_intl[0];
            for(; option->key; option++) {
                  core_options[num_core_options].key = strdup(option->key);
                  core_options[num_core_options].value = strdup(option->default_value);
                  num_core_options++;
                rt_log("ENV: VAR '%s' = '%s'\n", option->key, option->default_value);
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: {
            const struct retro_core_options_v2 *option2 = data;
            const struct retro_core_option_v2_definition *option = option2->definitions;

            rt_log("ENV: RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2\n");
            for(; option->key; option++) {
                  core_options[num_core_options].key = strdup(option->key);
                  core_options[num_core_options].value = option->default_value ? strdup(option->default_value) : 0;
                  num_core_options++;
                rt_log("ENV: VAR%d '%s' = '%s'\n", num_core_options, option->key, option->default_value);
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
            const struct retro_core_options_v2_intl *option2i = data;
            const struct retro_core_options_v2 *option2 = option2i->us;
            const struct retro_core_option_v2_definition *option = option2->definitions;

            rt_log("ENV: RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2\n");
            for(; option->key; option++) {
                  core_options[num_core_options].key = strdup(option->key);
                  core_options[num_core_options].value = option->default_value ? strdup(option->default_value) : 0;
                  num_core_options++;
                rt_log("ENV: VAR%d '%s' = '%s'\n", num_core_options, option->key, option->default_value);
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO: {
            const struct retro_controller_info *info = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_CONTROLLER_INFO\n");
            for (int i = 0; i < info->num_types; i++) {
                rt_log("ENV: %d: %s, %d\n", i, info->types[i].desc, info->types[i].id);
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME: {
            const bool * no_game = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME = %d\n", *no_game);
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VFS_INTERFACE: {
            struct retro_vfs_interface_info *vfs_info = data;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_VFS_INTERFACE v%d (not supported)\n", vfs_info->required_interface_version);
            return false;
        }
        case RETRO_ENVIRONMENT_GET_LED_INTERFACE: {
            struct retro_led_interface *led_info = data;
            led_info->set_led_state = retro_set_led_state;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_LED_INTERFACE\n");
            return true;
        }
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
            struct retro_log_callback *log_iface = data;
            log_iface->log = retro_log;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_LOG_INTERFACE\n");
            return true;
        }
        case RETRO_ENVIRONMENT_GET_PERF_INTERFACE: {
            //struct retro_perf_callback *perf_iface = data;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_PERF_INTERFACE (not supported)\n");
            return false;
        }
        case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION: {
            unsigned *version = data;
            *version = 0;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION\n");
            return true;
        }
        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE: {
            const struct retro_disk_control_callback *disk_ctrl = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE %p\n", disk_ctrl ? disk_ctrl->get_num_images : NULL);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS: {
            u_int64_t *q = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS %016lx\n", *q);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS: {
//            const struct retro_input_descriptor *desc = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS\n");
            // for (; desc->description; desc++) {
            //     rt_log("ENV:  %s\n", desc->description);
            // }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
            const enum retro_pixel_format *fmt = data;
            pixel_format = *fmt;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_PIXEL_FORMAT %d\n", *fmt);
            return true;
        }
        case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS: {
            //bool *b = data;
//            *b = true;
            rt_log("ENV: RETRO_ENVIRONMENT_GET_INPUT_BITMASKS %p\n", data);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE: {
            //const struct retro_fastforwarding_override *ff = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE\n");
            return true;
        }
        case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK: {
            const struct retro_keyboard_callback *cb = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK %p\n", *cb);
            retro_keyboard_event = cb->callback;
            return true;
        }
        case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS: {
            const bool *value = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS %d\n", *value);
            return false;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            struct retro_variable *var = data;
            if (!strcmp(var->key, "mame2003_skip_disclaimer")) {
                var->value = "enabled";
                return true;
            }
            if (!strcmp(var->key, "duckstation_GPU.Renderer")) {
                var->value = "Software";
                return true;
            }
            if (!strcmp(var->key, "duckstation_Display.CropMode")) {
                var->value = "None";
                return true;
            }
            // if (!strcmp(var->key, "atari800_system")) {
            //     var->value = "5200";
            //     return true;
            // }
            // if (!strcmp(var->key, "dosbox_pure_savestate")) {
            //     var->value = "rewind";
            //     return true;
            // }
            if (!strcmp(var->key, "dosbox_pure_force60fps")) {
                var->value = "true";
                return true;
            }
            if (!strcmp(var->key, "dosbox_pure_aspect_correction")) {
                var->value = "true";
                return true;
            }
            if (!strcmp(var->key, "dosbox_pure_latency")) {
                var->value = "variable";
                return true;
            }
            if (!strcmp(var->key, "vice_resid_sampling")) {
                var->value = "fast";
                return true;
            } else if (!strcmp(var->key, "cap32_scr_intensity")) {
                var->value = get_option(var->key);
                rt_log("ENV: RETRO_ENVIRONMENT_GET_VARIABLE %s = %s\n", var->key, var->value);
                return false;
            }
            if (!strcmp(var->key, "hatari_tosimage")) {
                var->value = "./tos.img";
                return true;
            }
            if (!strcmp(var->key, "hatari_machinetype")) {
                var->value = "ST";
                return true;
            }
            if (!strcmp(var->key, "hatari_writeprotect_floppy")) {
                var->value = "off";
                return true;
            }
            if (!strcmp(var->key, "hatari_writeprotect_hd")) {
                var->value = "off";
                return true;
            }
            if (!strcmp(var->key, "hatari_boot_hd")) {
                var->value = "off";
                return true;
            }
            var->value = get_option(var->key);
//            rt_log("ENV: RETRO_ENVIRONMENT_GET_VARIABLE %s = %s\n", var->key, var->value);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY: {
            //struct retro_core_option_display *opt = data;
//            rt_log("ENV: RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY %s %d\n", opt->key, opt->visible);
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: {
            //bool *updated = data;
  //          rt_log("ENV: RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE %d\n", *updated);
            return false;
        }
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
            const struct retro_system_av_info *avi = data;
            rsavi = *avi;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO %d x %d %lf\n", avi->geometry.base_height, avi->geometry.base_width, avi->timing.fps);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_MEMORY_MAPS: {
            //const struct retro_memory_map * map = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_MEMORY_MAPS\n");
            return false;
        }
        case RETRO_ENVIRONMENT_SET_MESSAGE: {
            const struct retro_message *msg = data;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_MESSAGE '%s' for %d\n", msg->msg, msg->frames);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_GEOMETRY: {
            const struct retro_game_geometry *info = data;
            rsavi.geometry = *info;
            rt_log("ENV: RETRO_ENVIRONMENT_SET_GEOMETRY %dx%d %.4f/9\n", info->base_width, info->base_height, info->aspect_ratio*9);
            return true;
        }
        case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER: {
            // struct retro_framebuffer *buf = data;
            // buf->data = framebuffer;
            // buf->memory_flags = 0;
            // buf->pitch = buf->width * 2;
            // buf->format = RETRO_PIXEL_FORMAT_RGB565;
//            rt_log("ENV: RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER\n");
//            return true;
            return false;
        }
        case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: {
            //int *bits = data;
            // * Bit 0 (value 1): Enable Video
            // * Bit 1 (value 2): Enable Audio
            // * Bit 2 (value 4): Use Fast Savestates.
            // * Bit 3 (value 8): Hard Disable Audio
            return false;
        }
        case RETRO_ENVIRONMENT_GET_THROTTLE_STATE: {
            struct retro_throttle_state *tstate = data;
            tstate->mode = RETRO_THROTTLE_NONE;
            tstate->rate = rsavi.timing.fps;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_FASTFORWARDING: {
            bool *ff = data;
            *ff = false;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE: {
            float *rate = data;
            *rate = rsavi.timing.fps;
            return true;
        }
        case RETRO_ENVIRONMENT_SHUTDOWN: {
            core_needs_reset = 1;
            return true;
        }
        case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY: {
            const unsigned *latency = data;
            rt_log("RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY = %d\n", *latency);
            return true;
        }
    }
    rt_log("ENV: unkown cmd %d\n", cmd & 255);
//    exit(0);
    return false;
} 
int dry_run;
struct slot_state *current_slot;
#define last_frame (&current_slot->frame)
int frame_cnt = 0;
struct shared_memory *shared_mem;
int frame_sync;
float par50, par60;
int skip_frames;
struct par_table {
    int w, is50hz;
    float par;
} *par_table;
int video_frame_drops = 0;
int64_t video_wait;
void retro_video_refresh(const void *data, unsigned int w, unsigned int h, size_t pitch) {
    uint64_t t0 = timestamp();
    if (dry_run) return;
    if (skip_frames) {
        skip_frames--;
        return;
    }
    int is50hz = rsavi.timing.fps > 48 && rsavi.timing.fps < 52;
    float par_override = is50hz ? par50 : par60;
    for (struct par_table *pt = par_table; pt && pt->w; pt++) {
        if (pt->w == w && pt->is50hz == is50hz) {
            par_override = pt->par;
            break;
        }
    }
    frame_cnt++;
    if (!data) {
        return;
    }
    acquire(&last_frame->mutex);
    int t = 0;
    if (frame_sync && play_state != 2) for (t = 0; last_frame->id && t < 25; t++) {
        release(&last_frame->mutex);
        usleep(1000);
        acquire(&last_frame->mutex);
    }
    if (last_frame->id) video_frame_drops++;
    last_frame->w = w;
    last_frame->h = h;
    last_frame->pitch = pitch;
    last_frame->aspect = par_override ? par_override * w / h : rsavi.geometry.aspect_ratio;
    last_frame->fmt = pixel_format;
    last_frame->id = 1;
    memcpy(shared_mem->slots[0].frame_data, data, h * pitch);
    release(&last_frame->mutex);
    video_wait += timestamp() - t0;
}
#define MAX_AUDIO_SAMPLES 1000
int16_t audiobuf[MAX_AUDIO_SAMPLES * 2];
int audiobufpos = 0;
void retro_audio_sample(int16_t l, int16_t r) {
      if (audiobufpos == MAX_AUDIO_SAMPLES) {
          alsa_write(audiobuf, audiobufpos);
          //printf("%d %d\n", (int)audiobuf[0], (int)audiobuf[1]);
          audiobufpos = 0;
      }
    audiobuf[audiobufpos * 2] = l;
    audiobuf[audiobufpos * 2 + 1] = r;
    audiobufpos++;
//    rt_log("AUD: 1 sample\n");
//    used by atari800
}
size_t retro_audio_sample_batch(const int16_t *data, size_t frames) {
//    rt_log("AUD: batch %d samples\n", frames);
    alsa_write(data, frames);
    //printf("%d %d\n", (int)data[0], (int)data[1]);
    return frames;
}
void retro_input_poll(void) {
//    rt_log("INP: poll\n");
}
int16_t retro_input_state(unsigned int port, unsigned int device, unsigned int index, unsigned int id) {
//    rt_log("INP: get state %d/%d/%d/%d\n", port, device, index, id);
    if (device == RETRO_DEVICE_KEYBOARD) {
        return (shared_mem->keyboard_state[id >> 3] >> (id & 7)) & 1;
    }
    if (port >= MAX_PORTS) return 0;
    int16_t *port_state = shared_mem->joypad_state[port];
    if (device == RETRO_DEVICE_ANALOG) {
        if (id == RETRO_DEVICE_ID_ANALOG_X && index == RETRO_DEVICE_INDEX_ANALOG_LEFT) return port_state[JOYPAD_LEFT_X];
        if (id == RETRO_DEVICE_ID_ANALOG_Y && index == RETRO_DEVICE_INDEX_ANALOG_LEFT) return port_state[JOYPAD_LEFT_Y];
        if (id == RETRO_DEVICE_ID_ANALOG_X && index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) return port_state[JOYPAD_RIGHT_X];
        if (id == RETRO_DEVICE_ID_ANALOG_Y && index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) return port_state[JOYPAD_RIGHT_Y];
    }
    if (device == RETRO_DEVICE_JOYPAD || (device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_BUTTON)) {
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return port_state[JOYPAD_BUTTONS];
        return port_state[JOYPAD_BUTTONS] & (1 << id) ? 1 : 0;
    }
    if (device == RETRO_DEVICE_MOUSE) {
//        rt_log("query mouse port %d = %d %d %d\n", port, port_state[MOUSE_BUTTONS], port_state[MOUSE_X], port_state[MOUSE_Y]);
        if (id == RETRO_DEVICE_ID_MOUSE_X) return port_state[MOUSE_X];
        if (id == RETRO_DEVICE_ID_MOUSE_Y) return port_state[MOUSE_Y];
        if (id <= RETRO_DEVICE_ID_MOUSE_BUTTON_5) return port_state[MOUSE_BUTTONS] & (1 << id) ? 1 : 0;
    }
    return 0;
}
struct retro_core core;
int load_core(struct retro_core *core, const char *lib_file_path) {
//    core->handle = dlmopen(LM_ID_NEWLM, lib_file_path, RTLD_LAZY|RTLD_LOCAL);
    core->handle = dlopen(lib_file_path, RTLD_LAZY|RTLD_LOCAL);
    if (!core->handle) {
        rt_log("dlopen error: %s\n", dlerror());
        return -1;
    }
#define LOAD_SYM(name)    *(void**)(&core->name) = dlsym(core->handle, #name); if(!core->name) { rt_log("core symbol missing: %s\n", #name); dlclose(core->handle); return -1; }

    LOAD_SYM(retro_set_environment)
    LOAD_SYM(retro_set_video_refresh)
    LOAD_SYM(retro_set_audio_sample)
    LOAD_SYM(retro_set_audio_sample_batch)
    LOAD_SYM(retro_set_input_poll)
    LOAD_SYM(retro_set_input_state)
    LOAD_SYM(retro_init)
    LOAD_SYM(retro_deinit)
    LOAD_SYM(retro_api_version)
    LOAD_SYM(retro_get_system_info)
    LOAD_SYM(retro_get_system_av_info)
    LOAD_SYM(retro_set_controller_port_device)
    LOAD_SYM(retro_reset)
    LOAD_SYM(retro_run)
    LOAD_SYM(retro_serialize_size)
    LOAD_SYM(retro_serialize)
    LOAD_SYM(retro_unserialize)
    LOAD_SYM(retro_cheat_reset)
    LOAD_SYM(retro_cheat_set)
    LOAD_SYM(retro_load_game)
    LOAD_SYM(retro_load_game_special)
    LOAD_SYM(retro_unload_game)
    LOAD_SYM(retro_get_region)
    LOAD_SYM(retro_get_memory_data)
    LOAD_SYM(retro_get_memory_size)
    struct retro_system_info *rsi = &core->rsi;
    core->retro_get_system_info(rsi);
    rt_log("%s %s %s fullpath=%d\n", rsi->library_name, rsi->library_version, rsi->valid_extensions, rsi->need_fullpath);
    return 0;
}

char game_data[1024*1024*20];
int load_game(const char *path) {
    struct retro_game_info game;
    bool result;
    if (path) {
        game.path = path;
        game.meta = 0;
        game.data = 0;
        game.size = 0;
        if (!core.rsi.need_fullpath) {
            FILE * f = fopen (path, "rb");
            game.size = fread (game_data, 1, sizeof(game_data), f);
            game.data = game_data;
            fclose(f);
            rt_log("game_loaded size = %d\n", game.size);
        }
        result = core.retro_load_game(&game);
    } else {
        result = core.retro_load_game(NULL);
    }
//    core.retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0));
    core.retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    core.retro_set_controller_port_device(1, RETRO_DEVICE_JOYPAD);
    if (!result) {
        rt_log("game load failed\n");
        return -1;
    }
    rt_log("game loaded\n");
    core.retro_get_system_av_info(&rsavi);
    rt_log("%d x %d, fps %lf, aspect %f audio fq %lf\n", rsavi.geometry.base_width, rsavi.geometry.base_height, rsavi.timing.fps, rsavi.geometry.aspect_ratio, rsavi.timing.sample_rate);
    alsa_init(rsavi.timing.sample_rate);
    return 0;
}
int comm_socket = -1;
void setnonblocking(int sock) {
    int opt;

    opt = fcntl(sock, F_GETFL);
    if (opt < 0) {
        printf("fcntl(F_GETFL) fail.");
    }
    opt |= O_NONBLOCK;
    if (fcntl(sock, F_SETFL, opt) < 0) {
        printf("fcntl(F_SETFL) fail.");
    }
}
static int done = 0;
void emit_key_events() {
    if (!retro_keyboard_event) return;
    int len = sizeof(shared_mem->keyboard_state);
    for (int i = 0; i < len; i++) if (keyboardstate[i] != shared_mem->keyboard_state[i]) {
        for (int j = 0; j < 8; j++) {
            int id = i * 8 + j;
            if ((keyboardstate[i] ^ shared_mem->keyboard_state[i]) & (1<<j)) {
                retro_keyboard_event(shared_mem->keyboard_state[i] & (1<<j) ? 1 : 0, id, 0, 0);
            }
        }
        keyboardstate[i] = shared_mem->keyboard_state[i];
    }
}
int playtime_s;
int preview_save_pos = -1;
void preload_save_slot(int pos, int prev_pos) {
    int best = 0, best_score = 0;
    if (pos < -1 || pos >= get_num_saves()) {
        // rt_log("%d out of range no preload\n", pos);
        return;
    }
    for (int i = 1; i < MAX_FRAME_SLOTS; i++) {
        int slot_pos = shared_mem->slots[i].slot_pos;
        int score = abs(slot_pos - preview_save_pos);
        // if (slot_pos == pos) rt_log("%d already loaded no preload\n", pos);
        if (slot_pos == pos) return;
        if (!best || score > best_score) {
            best = i;
            best_score = score;
        }
    }
    // rt_log("%d overwriting %d\n", pos, shared_mem->slots[best].slot_pos);
    load_state_1(pos, &shared_mem->slots[best], 1);
    shared_mem->slots[best].slot_prev_pos = prev_pos != -100 ? prev_pos : pos == preview_save_pos ? pos : pos > preview_save_pos ? pos + 2 : pos - 2;
}
void set_preview_pos(int new_pos) {
    for (int i = 1; i < MAX_FRAME_SLOTS; i++) shared_mem->slots[i].slot_prev_pos = shared_mem->slots[i].slot_pos;
    preview_save_pos = new_pos;
    shared_mem->save_pos = new_pos;
    rt_log("NEW POS = %d id = %d\n", new_pos, save_pos_to_id(new_pos));
    preload_save_slot(new_pos - 2, -100);
    preload_save_slot(new_pos - 1, -100);
    preload_save_slot(new_pos + 0, -100);
    preload_save_slot(new_pos + 1, -100);
    preload_save_slot(new_pos + 2, -100);
    rt_log("SLOTS: %d %d %d %d %d\n",
        shared_mem->slots[1].slot_pos,
        shared_mem->slots[2].slot_pos,
        shared_mem->slots[3].slot_pos,
        shared_mem->slots[4].slot_pos,
        shared_mem->slots[5].slot_pos
    );
    shared_mem->saves_changed = 1;
}
void read_comm() {
    if (comm_socket == -1) return;
    setnonblocking(comm_socket);
    char buf[4096];
    while(read(comm_socket, buf, sizeof(buf)) > 0) {
        int msg_type = *(int*)buf;
        if (msg_type == PAUSE_GAME) {
            play_state = 0;
        } else if (msg_type == START_GAME) {
            play_state = 1;
        } else if (msg_type == FF_GAME) {
            play_state = 2;
        } else if (msg_type == QUIT_CORE) {
            done = 1;
        } else if (msg_type == SYNC_ON) {
            frame_sync = 1;
            rt_log("frame sync ON\n");
        } else if (msg_type == SYNC_OFF) {
            frame_sync = 0;
            rt_log("frame sync OFF\n");
        } else if (msg_type == LOAD_STATE) {
            set_preview_pos(-1);
        } else if (msg_type == PREVIEW_STATE) {
            struct message_save_state *msg = (void*)buf;
            int new_save_pos = msg->id < 0 ? preview_save_pos - 1 : msg->id > 0 ? preview_save_pos + 1 : SAVE_STATE_ID_AUTO;
            if (new_save_pos >= -1 && new_save_pos < get_num_saves()) {
                if (preview_save_pos == -1) {
                    save_state(&core, SAVE_STATE_ID_AUTO, playtime_s, last_frame, shared_mem->slots[0].frame_data);
                    for (int i = 1; i < MAX_FRAME_SLOTS; i++) {
                        struct slot_state *slot = &shared_mem->slots[i];
                        if (slot->slot_pos == -1) {
                            // TODO - inefficient loading just saved metadata
                            load_state_1(SAVE_STATE_ID_AUTO, slot, 1);
                        };
                    }
                }
                set_preview_pos(new_save_pos);
                load_state_1(preview_save_pos, 0, 0);
                playtime_s = load_state_2(&core);
            } else {
                rt_log("save pos out of range %d\n", new_save_pos);
            }
        } else if (msg_type == SAVE_STATE) {
            if (preview_save_pos == -1) {
                int new_save_pos = new_save_entry();
                if (new_save_pos != -1) {
                    save_state(&core, new_save_pos, playtime_s, last_frame, shared_mem->slots[0].frame_data);
                }
                for (int i = 1; i < MAX_FRAME_SLOTS; i++) {
                    struct slot_state *slot = &shared_mem->slots[i];
                    slot->slot_prev_pos = slot->slot_pos;
                    if (slot->slot_pos >= 0) slot->slot_pos++;
                }
                int new_pos = -1;
                preload_save_slot(new_pos - 2, -100);
                preload_save_slot(new_pos - 1, -100);
                preload_save_slot(new_pos + 0, -100);
                preload_save_slot(new_pos + 1, -1);
                preload_save_slot(new_pos + 2, -100);
                shared_mem->saves_changed = 1;
            }
        } else if (msg_type == DELETE_STATE && preview_save_pos == -1) {
        } else if (msg_type == DELETE_STATE && preview_save_pos != -1) {
            rt_log("deleting state %d\n", save_pos_to_id(preview_save_pos));
            delete_save_entry(preview_save_pos);
            for (int i = 1; i < MAX_FRAME_SLOTS; i++) {
                struct slot_state *slot = &shared_mem->slots[i];
                slot->slot_prev_pos = slot->slot_pos;
                if (slot->slot_pos == preview_save_pos) slot->slot_pos = -100;
                if (slot->slot_pos > preview_save_pos) {
                    slot->slot_pos--;
                }
            }
            if (preview_save_pos == get_num_saves()) {
                preview_save_pos--;
                shared_mem->save_pos--;
            }
            int new_pos = preview_save_pos;
            preload_save_slot(new_pos - 2, -100);
            preload_save_slot(new_pos - 1, -100);
            preload_save_slot(new_pos + 0, -100);
            preload_save_slot(new_pos + 1, -100);
            preload_save_slot(new_pos + 2, -100);
            shared_mem->saves_changed = 1;
        } else if (msg_type == RESET_GAME) {
            core.retro_reset();
        } else {
            rt_log("GOT MESSAGE %d\n", msg_type);
        }
    };
}

/*
 1:1 NTSC P -> 6.136Mhz
 1:1 PAL P -> 7.375Mhz

 par = (1:1 dot clock) / (dot clock)

  PSX.256-pix Dotclock =  5.322240MHz (44100Hz*300h*11/7/10)
  PSX.320-pix Dotclock =  6.652800MHz (44100Hz*300h*11/7/8)
  PSX.368-pix Dotclock =  7.603200MHz (44100Hz*300h*11/7/7)
  PSX.512-pix Dotclock = 10.644480MHz (44100Hz*300h*11/7/5)
  PSX.640-pix Dotclock = 13.305600MHz (44100Hz*300h*11/7/4)
*/
// https://pineight.com/mw/page/Dot_clock_rates.xhtml
// https://pineight.com/mw/page/Talk_Dot_clock_rates.xhtml
// https://forums.atariage.com/topic/189995-confusion-with-aspect-ratios/
// https://www.nesdev.org/wiki/Overscan
// https://www.nesdev.org/wiki/Cycle_reference_chart
// https://wiki.superfamicom.org/timing
// https://codebase64.org/doku.php?id=base:pixel_aspect_ratio
// http://www.retroisle.com/general/tedchip.php
// https://retrocomputing.stackexchange.com/questions/25107/what-is-the-size-of-the-border-of-the-zx-spectrum-in-scanlines-pixels-bytes
struct par_table par_table_psx[] = {
    {256, 0, 1.143},
    {320, 0, 0.914},
    {368, 0, 0.800},
    {384, 0, 0.800},
    {512, 0, 0.571},
    {640, 0, 0.457},
    {256, 1, 1.386},
    {320, 1, 1.109},
    {368, 1, 0.970},
    {512, 1, 0.693},
    {640, 1, 0.554},
    {0},
};

struct core_info {
    char *name;
    char *path;
    int dry_run_frames, skip_frames;
    float par50, par60;
    struct par_table *par;
} cores[] = {
    { "cplus4", "/home/pi/GIT/vice-libretro/vice_xplus4_libretro.so" },
    { "c64", "./vice_x64_libretro.so" },
    { "c64x", "/home/pi/GIT/vice-libretro/vice_x64_libretro.so" },
    { "c128", "/opt/retropie/libretrocores/lr-vice/vice_x128_libretro.so" },
    { "amstrad", "/opt/retropie/libretrocores/lr-caprice32/cap32_libretro.so", skip_frames : 1 },
    { "psx", "/opt/retropie/libretrocores/lr-pcsx-rearmed/pcsx_rearmed_libretro.so", par : par_table_psx, skip_frames : 1 },
    { "psx-ds", "./duckstation_libretro.so" },
    { "nes", "/opt/retropie/libretrocores/lr-fceumm/fceumm_libretro.so", par60 : 1.1428, par50 : 1.3861 },
    { "amiga2021", "/opt/retropie/libretrocores/lr-puae2021/puae2021_libretro.so" },
    { "amigab", "/home/pi/GIT/amiberry/libretro/amiberry_libretro.so" },
    { "amiga", "/opt/retropie/libretrocores/lr-puae/puae_libretro.so" },
    { "gba", "/opt/retropie/libretrocores/lr-mgba/mgba_libretro.so" },
    { "gba2", "/opt/retropie/libretrocores/lr-vba-next/vba_next_libretro.so" },
    { "gb", "/opt/retropie/libretrocores/lr-gambatte/gambatte_libretro.so" },
    { "zx", "/opt/retropie/libretrocores/lr-fuse/fuse_libretro.so", dry_run_frames : 1 },
    { "atari", "/opt/retropie/libretrocores/lr-atari800/atari800_libretro.so" },
    { "atari5200", "/home/pi/GIT/libretro-atari800lib/libatari800-5200_libretro.so" },
    { "atari800", "/home/pi/GIT/libretro-atari800lib/libatari800_libretro.so" }, // par OK
    { "atari2600", "/opt/retropie/libretrocores/lr-stella2014/stella2014_libretro.so", par60 : 1.714 },
    { "snes", "/opt/retropie/libretrocores/lr-snes9x2005/snes9x2005_libretro.so", par60 : 1.1428, par50 : 1.3862 },
//  { "snes", "/opt/retropie/libretrocores/lr-snes9x/snes9x_libretro.so" }, // gfx shifted (pitch not multiple of 32)
    { "sega", "/opt/retropie/libretrocores/lr-genesis-plus-gx/genesis_plus_gx_libretro.so" }, // par60 OK
    { "mame", "/opt/retropie/libretrocores/lr-mame2003/mame2003_libretro.so", dry_run_frames : 3 },
    { "mame2000", "/opt/retropie/libretrocores/lr-mame2000/mame2000_libretro.so", dry_run_frames : 3 },
    { "mama2003plus", "/opt/retropie/libretrocores/lr-mame2003-plus/mame2003_plus_libretro.so", dry_run_frames : 3 },
    { "mame2010", "/opt/retropie/libretrocores/lr-mame2010/mame2010_libretro.so", dry_run_frames : 3 },
    { "dosbox", "/opt/retropie/libretrocores/lr-dosbox-pure/dosbox_pure_libretro.so", dry_run_frames : 1, skip_frames : 2 },
    { "st", "/opt/retropie/libretrocores/lr-hatari/hatari_libretro.so"},
    { "wswan", "/opt/retropie/libretrocores/lr-beetle-wswan/mednafen_wswan_libretro.so" },
    { "msx", "/opt/retropie/libretrocores/lr-fmsx/fmsx_libretro.so" },
    { "pce", "/opt/retropie/libretrocores/lr-beetle-pce/mednafen_pce_libretro.so" },
    { "hatari", "/opt/retropie/libretrocores/lr-hatari/hatari_libretro.so" },
    { "gw", "/opt/retropie/libretrocores/lr-gw/gw_libretro.so" },
    { "lynx", "/opt/retropie/libretrocores/lr-beetle-lynx/mednafen_lynx_libretro.so" },
    { "pmini", "/opt/retropie/libretrocores/lr-pokemini/pokemini_libretro.so" },
    { "neogeo", "/opt/retropie/libretrocores/lr-fbneo/fbneo_libretro.so" },
    // more: lynx atarist g&w wanderswan (color) pokemonmini dosbox
    { 0 },
};

#include <sys/mman.h>
#pragma GCC optimize ("O0")
int main(int argc, char** argv) {
    const char *cname = 0, *path = 0;
    const char *env_socket = getenv("S");
    const char *env_mmapfd = getenv("M");
    rt_log_init('C');
    signal(SIGINT, SIG_IGN);
    if (env_socket) comm_socket = atoi(getenv("S"));
    if (env_mmapfd) {
        int mem_fd = atoi(env_mmapfd);
        shared_mem = mmap(0, SHARED_MEM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, 0);
        if (!shared_mem) return 0;
        current_slot = &shared_mem->slots[0];
        release(&last_frame->mutex);
    }
    char prname[16] = {0};
    snprintf(prname, 16, "rt: %s", argv[1]);
    prctl(PR_SET_NAME, (unsigned long)prname);
    rt_log("COMM SOCKET %d\n", comm_socket);
//    init_input();
//    rt_log("INPUT STARTED\n");

    if (argc < 2) {
        return 0;
    }
    int dry_run_frames = 0;
    for (struct core_info *c = cores; c->name; c++) if (!strcmp(c->name, argv[1])) {
        dry_run_frames = c->dry_run_frames;
        skip_frames = c->skip_frames;
        par50 = c->par50;
        par60 = c->par60;
        par_table = c->par;
        cname = c->path;
    }
    if (argc >= 3) {
        path = argv[2];
    } 
    if (!cname) exit(0);
    read_comm();
    rt_log("STARTED\n");
    if (path) {
        set_sate_state_name_prefix(path);
    } else {
        char tmp[256] = { 0 };
        snprintf(tmp, sizeof(tmp) - 1, "./nocontent-%s", argv[1]);
        set_sate_state_name_prefix(tmp);
    }
    for (int i = 0; i < MAX_FRAME_SLOTS; i++) {
        shared_mem->slots[i].slot_pos = -100;
        shared_mem->slots[i].slot_prev_pos = -100;
    }
    int num_saves = enumerate_saves();
    rt_log("saves num %d\n", num_saves);
    set_preview_pos(-1);
    int has_state_data = load_state_1(SAVE_STATE_ID_AUTO, &shared_mem->slots[0], 0);
    rt_log("save preloaded\n");

    int res = load_core(&core, cname);
    rt_log("CORE LOADED %d\n", res);

    core.retro_set_environment(retro_environment);
    core.retro_set_audio_sample(retro_audio_sample);
    core.retro_set_audio_sample_batch(retro_audio_sample_batch);
    core.retro_set_video_refresh(retro_video_refresh);
    core.retro_set_input_poll(retro_input_poll);
    core.retro_set_input_state(retro_input_state);
    rt_log("callbacks initialized\n");
    core.retro_init();
    rt_log("core initialized\n");

    if (load_game(path) < 0) return -1;

    if (has_state_data && dry_run_frames) {
        dry_run = 1;
        for (int i = 0; i < dry_run_frames; i++) {
            core.retro_run();
        }
        dry_run = 0;
    }
    playtime_s = load_state_2(&core);

    int64_t t0 = timestamp();
    int64_t emu_time = 0;
    for(int i = 0; !done; i++) {
        if (core_needs_reset) {
            core.retro_reset();
            core_needs_reset = 0;
        }
        read_comm();
        int64_t s = timestamp();
        if (play_state) {
            emit_key_events();
            core.retro_run();
        }
        int64_t frame_time_ms = 1000000 / rsavi.timing.fps;
        int64_t now = timestamp();
        int64_t d = now - s;
        emu_time += d;
        if (play_state == 2) frame_time_ms /= MAX_FF_X_SPEED;
        if (frame_time_ms > d && !(frame_sync && play_state != 2)) usleep(frame_time_ms - d);
        int64_t elapsed = now - t0;
        if (play_state &&  elapsed > 1000000) {
            float aspect = last_frame->aspect;
            static int prev_frame_cnt = 0;
            static int64_t prev_now = -1;
            int64_t precise_elapsed = prev_now == -1 ? elapsed : now - prev_now;
            if (precise_elapsed <= 0) precise_elapsed = 1;
            float usage_emu = 100. * (emu_time - audio_wait - video_wait)/precise_elapsed;
            float usage_audio = 100. * audio_wait/precise_elapsed;
            float usage_video = 100. * video_wait/precise_elapsed;
            int frames = frame_cnt - prev_frame_cnt;
            prev_frame_cnt = frame_cnt;
            prev_now = now;
            int w = last_frame->w, h = last_frame->h, pitch = last_frame->pitch;
            if (0) rt_log("V: %dfps %d x %d pitch %d par %.3f -> %.3f (%d), A:%5.1f %d E:%4.1f%%e %4.1f%%v %4.1f%%a\n",
                frames, w, h, pitch, rsavi.geometry.aspect_ratio, aspect, video_frame_drops,
                audio_buffer_level, audio_reset_count,
                usage_emu, usage_video, usage_audio);
            audio_reset_count = video_frame_drops = 0;
            emu_time = video_wait = audio_wait = 0;
            if (preview_save_pos < 0)
                playtime_s += elapsed / 1000000;
            t0 += elapsed / 1000000 * 1000000;
        }
    }
    rt_log("core run\n");

    save_state(&core, SAVE_STATE_ID_AUTO, playtime_s, last_frame, shared_mem->slots[0].frame_data);

    core.retro_unload_game();
    rt_log("game unloaded\n");
    core.retro_deinit();
    rt_log("core deinitialized\n");
    dlclose(core.handle);

    return EXIT_SUCCESS;
}
#pragma GCC reset_options