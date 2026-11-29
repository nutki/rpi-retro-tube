#include <sys/socket.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <time.h>
#include "maininput.h"
#include "main.h"
#include "mainlog.h"
#include "maindispmanx.h"

struct core_worker {
    int comm_socket;
    int worker_pid;
    // int last_id;
    struct shared_memory *memory;
};

void core_message(struct core_worker *core, int message);

struct animation {
    int src_x, src_y, src_zoom;
    int dst_x, dst_y, dst_zoom;
    int frame, num_frames;
    int prev_fullscreen, dst_fullscreen;
};

void animate_init(struct animation *a) {
    a->frame = a->num_frames = 0;
}
void animate_set_pos(struct animation *a, int x, int y, int zoom, int fullscreen) {
    a->src_x = a->dst_x;
    a->src_y = a->dst_y;
    a->src_zoom = a->dst_zoom;
    a->dst_x = x;
    a->dst_y = y;
    a->dst_zoom = zoom;
    a->dst_fullscreen = fullscreen;
    a->frame = a->num_frames ? 0 : 15;
    a->num_frames = 16;
}
int animate_linear(int src, int dst, int t, int len) {
    return src + (dst - src) * t / (len - 1);
}
void animate_next_frame(struct animation *a, struct frame_element *g, struct core_worker *core) {
    if (a->frame == a->num_frames) return;
    int x = animate_linear(a->src_x, a->dst_x, a->frame, a->num_frames);
    int y = animate_linear(a->src_y, a->dst_y, a->frame, a->num_frames);
    int zoom = animate_linear(a->src_zoom, a->dst_zoom, a->frame, a->num_frames);
    dispmanx_set_pos(g, x, y, zoom);
    if (a->frame == a->num_frames - 1 && a->dst_fullscreen && a->prev_fullscreen != a->dst_fullscreen) {
        core_message(core, SYNC_ON);
        a->prev_fullscreen = a->dst_fullscreen;
    }
    if (a->frame == 1 && !a->dst_fullscreen && a->prev_fullscreen != a->dst_fullscreen) {
        core_message(core, SYNC_OFF);
        a->prev_fullscreen = a->dst_fullscreen;
    }
    a->frame++;
}

struct core_worker *core_start(char *id, char *content) {
    int s[2];
    if (socketpair(AF_LOCAL, SOCK_DGRAM, 0, s) < 0) {
        perror("socketpair");
        return NULL;
    }
    int m = memfd_create("mmap", 0);
    ftruncate(m, SHARED_MEM_SIZE);
    void *mem = mmap(0, SHARED_MEM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
    if (!mem) {
        perror("mmap");
        return NULL;
    }
    int pid = fork();
    if (pid < 0) {
        perror("fork");
        return NULL;
    }
    if (!pid) {
        char sockno[20], memno[20];
        sprintf(sockno, "S=%d", s[1]);
        sprintf(memno, "M=%d", m);
        char * env[] = { sockno, memno, NULL };
        char * arg[] = { "main", id, content, NULL };
        execve("./main", arg, env);
        perror("exec");
        exit(-1);
    }
    close(m);
    close(s[1]);
    struct core_worker *worker = malloc(sizeof(struct core_worker));
    if (!worker) return NULL;
    worker->comm_socket = s[0];
    worker->worker_pid = pid;
    worker->memory = mem;
    // worker->last_id = 0;
    return worker;
}
void core_message(struct core_worker *core, int message) {
    write(core->comm_socket, &message, sizeof(message));
}
void core_message_keyboard_data(struct core_worker *core, uint8_t *data) {
    if (data) memcpy(core->memory->keyboard_state, data, sizeof(core->memory->keyboard_state));
    else memset(core->memory->keyboard_state, 0, sizeof(core->memory->keyboard_state));
}
void core_message_input_data(struct core_worker *core, int port, int16_t *data) {
    if (data) memcpy(core->memory->joypad_state[port], data, sizeof(core->memory->joypad_state[port]));
    else memset(core->memory->joypad_state[port], 0, sizeof(core->memory->joypad_state[port]));
}
void core_message_save_state(struct core_worker *core) {
    struct message_save_state message = { type : SAVE_STATE };
    write(core->comm_socket, &message, sizeof(message));
}
void core_message_load_state(struct core_worker *core) {
    struct message_save_state message = { type : LOAD_STATE };
    write(core->comm_socket, &message, sizeof(message));
}
void core_message_preview_state(struct core_worker *core, int dir) {
    struct message_save_state message = { type : PREVIEW_STATE, id : dir };
    write(core->comm_socket, &message, sizeof(message));
}
void core_message_delete_state(struct core_worker *core) {
    struct message_save_state message = { type : DELETE_STATE };
    write(core->comm_socket, &message, sizeof(message));
}
void core_stop(struct core_worker *core) {
    core_message(core, QUIT_CORE);
    if (core->memory) munmap(core->memory, SHARED_MEM_SIZE);
    if (core->comm_socket >= 0) close(core->comm_socket);
    free(core);
}
void core_input_focus(struct core_worker *core, int on) {
    core_message_input_data(core, 0, on ? get_gamepad_state(0) : 0);
    core_message_input_data(core, 1, on ? get_gamepad_state(1) : 0);
    core_message_input_data(core, 2, on ? get_gamepad_state(2) : 0);
    core_message_input_data(core, 3, on ? get_gamepad_state(3) : 0);
    core_message_keyboard_data(core, on ? get_keyboard_state() : 0);
}
static int ui_focus = 1;
#define UI_FOCUS_CHANGE (1<<16)
int get_ui_controls(int r) {
    static int last_home_state = 0;
    static int last_controls_state = 0;
    static int autorepeat_clock = 0;
    int home_state = r & 32 ? 1 : 0;
    int controls_state = ui_focus ? get_gamepad_state(-1)[0] : 0;
    int ui_focus_change = 0;
    if (home_state && !last_home_state) {
        ui_focus = !ui_focus;
        last_controls_state = 0;
        controls_state = 0;
        ui_focus_change = UI_FOCUS_CHANGE;
    }
    autorepeat_clock = controls_state && controls_state == last_controls_state ? autorepeat_clock + 1 : 0;
    int pressed_buttons = controls_state & ~last_controls_state;
    if (autorepeat_clock >= 30 && (autorepeat_clock - 30) % 6 == 0) pressed_buttons = controls_state;
    last_controls_state = controls_state;
    last_home_state = home_state;
    return pressed_buttons | ui_focus_change;
}
#define MAX_CONTENT 256
#define CONTENT_QUEUE_FILE "./.rt.queue"
struct content_list {
    char *core, *filename;
    struct core_worker *worker;
    struct frame_element *gfx_id;
    struct animation anim;
    char *label;
} list[MAX_CONTENT];
char *content_get_label(struct content_list *c) {
    char *ret = 0;
    if (!c->filename) asprintf(&ret, "[%s]", c->core);
    else {
        char *last_slash = strrchr(c->filename, '/');
        char *start = last_slash ? last_slash + 1 : c->filename;
        char *last_dot = strrchr(start, '.');
        char len = last_dot ? last_dot - start : strlen(start);
        asprintf(&ret, "[%s] %.*s", c->core, len, start);
    }
    return ret;
}
int load_content_queue() {
    char line[FILENAME_MAX * 2];
    int i = 0;
    FILE *f = fopen(CONTENT_QUEUE_FILE, "r");
    if (!f) return 0;
    while(fgets(line, sizeof(line), f)) {
        int len = strlen(line);
        if (line[len - 1] == '\n') line[--len] = 0;
        if (!len || *line == '#') continue;
        int single = *line == '!';
        char *s = strchr(line, ' ');
        if (s) *s++ = 0;
        if (single) i = 0;
        list[i].core = strdup(line + single);
        list[i].filename = s ? strdup(s) : 0;
        list[i].label = content_get_label(&list[i]);
        printf("<%s> <%s>\n", line, s);
        if (single) return 1;
        i++;
    }
    return i;
}
static int done = 0;
void term(int signum) {
    rt_log("term signal\n");
    done = 1;
}
#include "vcrfont.h"
#define LABELS_H 448
#define LABELS_W 640
struct frame_element *labels;
struct video_frame labels_frame = {
    LABELS_W, LABELS_H, LABELS_W * 2, RETRO_PIXEL_FORMAT_RGB565, (float)LABELS_W/LABELS_H
};
uint16_t labels_data[LABELS_W * LABELS_H];
static const char *save_label = "None";
static int put_pixel_dx, put_pixel_dy;
void put_pixel(int x, int y, int v) {
    labels_data[x + put_pixel_dx + (y + put_pixel_dy) * LABELS_W] = v ? 0xFFFF : 0;
}
void labeltext(int x, int y, int maxy, const char *str) {
    put_pixel_dx = x;
    put_pixel_dy = y;
    render_text(str, put_pixel, maxy);
}
static void format_playtime(char *out, size_t size, long seconds) {
    if (seconds < 60) snprintf(out, size, "%lds", seconds);
    else if (seconds < 3600) snprintf(out, size, "%ldm %lds", seconds / 60, seconds % 60);
    else snprintf(out, size, "%ldh %ldm", seconds / 3600, (seconds % 3600) / 60);
}
static void format_saved_ago(char *out, size_t size, time_t timestamp, time_t now) {
    time_t age = now - timestamp;
    if (age < 0) age = 0;
    if (age < 5) snprintf(out, size, "now");
    else if (age < 60) snprintf(out, size, "%lds ago", (long)age);
    else if (age < 3600) snprintf(out, size, "%ldm ago", (long)(age / 60));
    else if (age < 25 * 3600) snprintf(out, size, "%ldh ago", (long)(age / 3600));
    else {
        struct tm saved_tm, now_tm, yesterday_tm;
        if (!localtime_r(&timestamp, &saved_tm) || !localtime_r(&now, &now_tm)) {
            out[0] = 0;
            return;
        }
        yesterday_tm = now_tm;
        yesterday_tm.tm_hour = yesterday_tm.tm_min = yesterday_tm.tm_sec = 0;
        yesterday_tm.tm_mday--;
        mktime(&yesterday_tm);
        if (saved_tm.tm_year == yesterday_tm.tm_year && saved_tm.tm_yday == yesterday_tm.tm_yday)
            snprintf(out, size, "yesterday");
        else if (age < 8 * 24 * 3600) {
            static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
            snprintf(out, size, "last %s", days[saved_tm.tm_wday]);
        } else out[0] = 0;
    }
}
int current_content_idx = 0;
static int label_dirty = 1;
void update_label() {
    if (!label_dirty) return;
    memset(labels_data + 85 * LABELS_W, 0, 2 * LABELS_W * VCR_FONT_H);
    labeltext(0, 85, LABELS_W, list[current_content_idx].label);
    memset(labels_data + 400 * LABELS_W, 0, 2 * LABELS_W * VCR_FONT_H);
    labeltext(0, 400, LABELS_W, save_label);
    dispmanx_update_frame(labels, &labels_frame, labels_data);
    label_dirty = 0;
}
void update_workers() {
    label_dirty = 1;
    for (int i = 0; i < MAX_CONTENT && list[i].core; i++) {
        int diff = i - current_content_idx;
        if (diff >= -1 && diff <= 3) {
            if (!list[i].worker) {
                list[i].worker = core_start(list[i].core, list[i].filename);
                list[i].gfx_id = dispmanx_new_element(10);
                animate_init(&list[i].anim);
                animate_set_pos(&list[i].anim, -180 + (i - current_content_idx) * 250, 0, i == current_content_idx ? 0xC0 : 0x80, 0);
            }
        } else {
            if (list[i].worker) {
                dispmanx_free_element(list[i].gfx_id);
                core_stop(list[i].worker);
                list[i].worker = 0;
                list[i].gfx_id = 0;
            }
        }
    }
}
static struct {
    struct frame_element *gfx_id;
    struct animation anim;
    int pos;
} save_elements[5];
void update_saves(int current_pos, struct content_list *current_elem) {
    // return;

    for (int i = 0; i < 5; i++) {
        int diff = save_elements[i].pos - current_pos;
        if (save_elements[i].gfx_id && (diff < -2 || diff > 2)) {
            dispmanx_free_element(save_elements[i].gfx_id);
            save_elements[i].gfx_id = 0;
            save_elements[i].pos = 0;
        }
    }

    for (int i = current_pos - 2; i <= current_pos + 2; i++) {
        struct frame_element *current = 0;
        struct animation *anim = 0;

        if (i == current_pos) {
            current = current_elem->gfx_id;
            anim = &current_elem->anim;
        } else {
            for (int j = 0; j < 5; j++) {
                if (save_elements[j].gfx_id && save_elements[j].pos == i) {
                    current = save_elements[j].gfx_id;
                    anim = &save_elements[j].anim;
                    break;
                }
            }
            if (!current) {
                for (int j = 0; j < 5; j++) {
                    if (!save_elements[j].gfx_id) {
                        save_elements[j].gfx_id = dispmanx_new_element(11);
                        save_elements[j].pos = i;
                        animate_init(&save_elements[j].anim);
                        current = save_elements[j].gfx_id;
                        anim = &save_elements[j].anim;
                        break;
                    }
                }
            }
            if (current && i != current_pos) {
                struct shared_memory *sm = current_elem->worker->memory;
                acquire(&sm->slots[0].frame.mutex);
                for (int j = 1; j < MAX_FRAME_SLOTS; j++) {
                    if (sm->slots[j].slot_pos == i) {
                        rt_log("found save %d in slot %d\n", i, j);
                        // memset(sm->slots[j].frame_data, 255, 640*480);
                        rt_log("frame size %dx%d fmt %d\n", sm->slots[j].frame.w, sm->slots[j].frame.h, sm->slots[j].frame.fmt);
                        // dispmanx_update_frame(current, &sm->slots[j].frame, sm->slots[j].frame_data);
                        break;
                    }
                }
                release(&sm->slots[0].frame.mutex);
            }
        }

        if (current && anim) animate_set_pos(anim, 70 - 250, (i - current_pos) * 160, i == current_pos ? 0xC0 : 0x80, 0);
    }
}
static int ff_state = 0;
int main() {
    rt_log_init(' ');
    signal(SIGTERM, term);
    signal(SIGINT, term);
    input_handler_init();
    dispmanx_init();
    labels = dispmanx_new_element(9);
    dispmanx_set_pos(labels, 0, 1, 0x200);
    dispmanx_update_frame(labels, &labels_frame, labels_data);
    rt_log("udev input initialized\n");
    int num_content = load_content_queue();
    update_workers();
    rt_log("cores spawned\n");
    core_message(list[0].worker, START_GAME);
    for (;!done;) {
        int r = poll_devices();
        int ui_controls = get_ui_controls(r);
//        if (ui_controls) printf("%04x\n", ui_controls);
        if (ui_controls & ((1 << RETRO_DEVICE_ID_JOYPAD_LEFT) | (1 << RETRO_DEVICE_ID_JOYPAD_RIGHT))) {
            current_content_idx = ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_LEFT) ? current_content_idx + num_content - 1 : current_content_idx + 1;
            current_content_idx %= num_content;
            update_workers();
            ff_state = 0;
            for (int i = 0; i < num_content; i++) if (list[i].worker) {
                core_message(list[i].worker, i == current_content_idx ? START_GAME : PAUSE_GAME);
                animate_set_pos(&list[i].anim, -180 + (i - current_content_idx) * 250, 0, i == current_content_idx ? 0xC0 : 0x80, 0);
            }
        }
        if (ui_focus && list[current_content_idx].worker) {
            struct shared_memory *sm = list[current_content_idx].worker->memory;
            static char s[80];
            char updated_save_label[80] = "?";
            static int last_save_pos = -1;
            int save_pos = sm->save_pos;
            if (save_pos < 0) updated_save_label[0] = 0;
            else for (int i = 1; i < MAX_FRAME_SLOTS; i++) {
                if (save_pos == sm->slots[i].slot_pos) {
                    char playtime[32], saved[32], saved_at[24];
                    time_t timestamp = (time_t)sm->slots[i].timestamp;
                    time_t now = time(NULL);
                    struct tm saved_tm;
                    format_playtime(playtime, sizeof(playtime), sm->slots[i].playtime_s);
                    format_saved_ago(saved, sizeof(saved), timestamp, now);
                    if (localtime_r(&timestamp, &saved_tm)) strftime(saved_at, sizeof(saved_at), "%y-%m-%d %H:%M", &saved_tm);
                    else saved_at[0] = 0;
                    snprintf(updated_save_label, sizeof(updated_save_label), "S%d, pt %s, %s %s", sm->slots[i].slot_pos, playtime, saved, saved_at);
                }
            }
            if (strcmp(save_label, updated_save_label)) {
                snprintf(s, sizeof(s), "%s", updated_save_label);
                save_label = s;
                label_dirty = 1;
            }
            if (last_save_pos != save_pos) {
                update_saves(save_pos, &list[current_content_idx]);
                rt_log("update saves %d -> %d\n", last_save_pos, save_pos);
            }
            last_save_pos = save_pos;
        }
        if (ui_controls & ((1 << RETRO_DEVICE_ID_JOYPAD_UP) | (1 << RETRO_DEVICE_ID_JOYPAD_DOWN))) {
            core_message_preview_state(list[current_content_idx].worker, ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_UP) ? 1 : -1);
        }
        if (ui_controls && list[current_content_idx].worker) {
            if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_SELECT)) {
                core_message(list[current_content_idx].worker, RESET_GAME);
            }
            if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_X)) {
                core_message_delete_state(list[current_content_idx].worker);
            }
            if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_R)) {
                core_message_load_state(list[current_content_idx].worker);
            }
            if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_L)) {
                core_message_save_state(list[current_content_idx].worker);
            }
            if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_R2)) {
                ff_state = !ff_state;
                core_message(list[current_content_idx].worker, ff_state ? FF_GAME : START_GAME);
            }
        }
        if (ui_controls & (1 << RETRO_DEVICE_ID_JOYPAD_A)) {
            ui_controls |= UI_FOCUS_CHANGE;
            ui_focus = 0;
        }
        if (ui_controls & UI_FOCUS_CHANGE) {
            if (!ui_focus) {
                core_message_load_state(list[current_content_idx].worker);
                for (int i = 0; i < num_content; i++) if (list[i].worker) {
                    core_input_focus(list[i].worker, i == current_content_idx);
                    animate_set_pos(&list[i].anim, (i - current_content_idx) * 667, 0, i == current_content_idx ? 0x200 : 0x155, i == current_content_idx);
                }
            } else {
                for (int i = 0; i < num_content; i++) if (list[i].worker) {
                    core_input_focus(list[i].worker, 0);
                    animate_set_pos(&list[i].anim, -180 + (i - current_content_idx) * 250, 0, i == current_content_idx ? 0xC0 : 0x80, 0);
                }
            }
        }
        if ((r & 31) && !ui_focus) {
            struct core_worker *c_focus = list[current_content_idx].worker;
            if (r&1 && c_focus) core_message_input_data(c_focus, 0, get_gamepad_state(0));
            if (r&2 && c_focus) core_message_input_data(c_focus, 1, get_gamepad_state(1));
            if (r&4 && c_focus) core_message_input_data(c_focus, 2, get_gamepad_state(2));
            if (r&8 && c_focus) core_message_input_data(c_focus, 3, get_gamepad_state(3));
            if (r&16 && c_focus) core_message_keyboard_data(c_focus, get_keyboard_state());
        }
        for (int i = 0; i < num_content; i++) if (list[i].worker && list[i].worker->memory) {
            struct core_worker *worker = list[i].worker;
            struct video_frame *last_frame = &list[i].worker->memory->slots[0].frame;
            animate_next_frame(&list[i].anim, list[i].gfx_id, list[i].worker);
            acquire(&last_frame->mutex);
            if (last_frame->id == 0) {
                // TODO use id as age, producer (main) sets to 0, consumer (here) increments, so producer can track
                // both drops and dups
            //    rt_log("frame dupped\n");
            } else {
                dispmanx_update_frame(list[i].gfx_id, last_frame, list[i].worker->memory->slots[0].frame_data);
                // if (worker->last_id + 1 != last_frame->id) {
                //     rt_log("%d frame(s) dropped\n", last_frame->id - worker->last_id - 1);
                // }
                // worker->last_id = last_frame->id;
                last_frame->id = 0;
            }
            release(&last_frame->mutex);
        }
        if (ui_focus) update_label();
        dispmanx_show();
    }
    for (int i = 0; i < num_content; i++) if (list[i].worker) {
        core_message(list[i].worker, QUIT_CORE);
    }
    input_handler_disconnect_bt();
    dispmanx_close();
    return 0;
}
