#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include "main.h"
#include "lz4.h"
#include "mainlog.h"

struct game_state {
    struct state_header {
        int32_t w, h, pitch, fmt;
        float aspect;
        int32_t state_data_size;
        int32_t screen_data_size;
        // int32_t decompressed_data_size;
        // int64_t save_timestamp_ms // no, use fstat mtime
        // int32_t playtime_s (increase in main loop if playtate not paused)
    } header;
    char *screen;
    char *state;
} game_state;
char *state_tmp;
static int screen_capacity, state_capacity, state_tmp_capacity;
char state_name_prefix[FILENAME_MAX], state_name[FILENAME_MAX + 12];

static void ensure_buffer(char **buffer, int *capacity, int needed) {
    if (needed <= *capacity) return;
    if (!*capacity) *capacity = 1024 * 1024;
    while (*capacity < needed) *capacity *= 2;
    *buffer = realloc(*buffer, *capacity);
    if (*buffer) return;
    rt_log("unable to allocate buffer of %d bytes\n", *capacity);
    exit(EXIT_FAILURE);
}

void set_sate_state_name_prefix(const char *prefix) {
    strcpy(state_name_prefix, prefix);
}
const char *get_save_state_name(int id) {
    if (id == SAVE_STATE_ID_AUTO)
        snprintf(state_name, sizeof(state_name) - 1, "%s.save.rtube", state_name_prefix);
    else if (id == SAVE_STATE_ID_TITLE)
        snprintf(state_name, sizeof(state_name) - 1, "%s.init.rtube", state_name_prefix);
    else
        snprintf(state_name, sizeof(state_name) - 1, "%s.%04x.rtube", state_name_prefix, id);
    return state_name;
}
void save_state(struct retro_core *core, int id, struct video_frame *last_frame, uint8_t *frame_data) {
    game_state.header.aspect = last_frame->aspect;
    game_state.header.w = last_frame->w;
    game_state.header.h = last_frame->h;
    game_state.header.pitch = last_frame->pitch;
    game_state.header.fmt = last_frame->fmt;
    game_state.header.screen_data_size = last_frame->h * last_frame->pitch;
    game_state.header.state_data_size = core->retro_serialize_size();
    ensure_buffer(&game_state.screen, &screen_capacity, LZ4_compressBound(game_state.header.screen_data_size));
    int csize = LZ4_compress_default((void *)frame_data, game_state.screen, game_state.header.screen_data_size, screen_capacity);
    rt_log("compressed state size %d => %d\n", game_state.header.screen_data_size, csize);
    game_state.header.screen_data_size = csize;
    ensure_buffer(&state_tmp, &state_tmp_capacity, game_state.header.state_data_size);
    core->retro_serialize(state_tmp, game_state.header.state_data_size);
    rt_log("state serialized (size = %d)\n", game_state.header.state_data_size);
    ensure_buffer(&game_state.state, &state_capacity, LZ4_compressBound(game_state.header.state_data_size));
    int csize2 = LZ4_compress_default(state_tmp, game_state.state, game_state.header.state_data_size, state_capacity);
    rt_log("compressed state to %d\n", csize2);
    game_state.header.state_data_size = csize2;
    int fd = open(get_save_state_name(id), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    write(fd, &game_state.header, sizeof(struct state_header));
    write(fd, game_state.screen, game_state.header.screen_data_size);
    write(fd, game_state.state, game_state.header.state_data_size);
}
int load_state_1(int id, struct video_frame *last_frame, uint8_t *frame_data) {
    int fd = open(get_save_state_name(id), O_RDONLY);
    if (fd < 0) return 0;
    rt_log("state loading start 1\n");
    read(fd, &game_state.header, sizeof(struct state_header));
    if (last_frame) {
        ensure_buffer(&state_tmp, &state_tmp_capacity, game_state.header.screen_data_size);
        ensure_buffer(&game_state.screen, &screen_capacity, game_state.header.h * game_state.header.pitch);
        read(fd, state_tmp, game_state.header.screen_data_size);
        LZ4_decompress_safe(state_tmp, game_state.screen, game_state.header.screen_data_size, game_state.header.h * game_state.header.pitch);

        rt_log("state loading start 2\n");
        acquire(&last_frame->mutex);
        last_frame->w = game_state.header.w;
        last_frame->h = game_state.header.h;
        last_frame->pitch = game_state.header.pitch;
        last_frame->aspect = game_state.header.aspect;
        last_frame->fmt = game_state.header.fmt;
        last_frame->id = 1;
        memcpy(frame_data, game_state.screen, last_frame->h * last_frame->pitch);
        release(&last_frame->mutex);
    } else {
        lseek(fd, game_state.header.screen_data_size, SEEK_CUR);
    }
    rt_log("state loading start 3\n");
    ensure_buffer(&state_tmp, &state_tmp_capacity, game_state.header.state_data_size);
    read(fd, state_tmp, game_state.header.state_data_size);
    ensure_buffer(&game_state.state, &state_capacity, game_state.header.state_data_size);
    int dsize2 = 0;
    if (game_state.header.state_data_size) for (;;) {
        dsize2 = LZ4_decompress_safe(state_tmp, game_state.state, game_state.header.state_data_size, state_capacity);
        if (dsize2 >= 0) break;
        rt_log("REALLOC!!!!!!!!!!!!!!!! %d\n", state_capacity);
        ensure_buffer(&game_state.state, &state_capacity, state_capacity * 2);
    }
    game_state.header.state_data_size = dsize2;
    rt_log("state loaded (size = %d)\n", game_state.header.state_data_size);
    return game_state.header.state_data_size > 0;
}
void load_state_2(struct retro_core *core) {
    if (!game_state.header.state_data_size) return;
    core->retro_unserialize(game_state.state, game_state.header.state_data_size);
    rt_log("state loaded 2 (size = %d)\n", game_state.header.state_data_size);
}
