#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>
#include "main.h"
#include "lz4.h"
#include "mainlog.h"
#define SAVE_MAGIC 0x42545452

struct state_header {
    int32_t w, h, pitch, fmt;
    float aspect;
    int32_t state_data_size;
    int32_t screen_data_size;
    int32_t decompressed_data_size;
    int32_t playtime_s;
} header;
uint32_t header_magic[2] = { SAVE_MAGIC, sizeof (struct state_header) };
char *screen, *state, *state_tmp;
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
#define MAX_SAVES 0x10000
struct save_entry {
    int id;
    time_t mtime;
} save_list[MAX_SAVES];
int save_list_size = 0;

static int compare_save_entries(const void *a, const void *b) {
    const struct save_entry *left = a;
    const struct save_entry *right = b;
    if (left->mtime < right->mtime) return -1;
    if (left->mtime > right->mtime) return 1;
    return (left->id > right->id) - (left->id < right->id);
}

void enumerate_saves() {
    save_list_size = 0;

    const char *slash = strrchr(state_name_prefix, '/');
    const char *prefix = slash ? slash + 1 : state_name_prefix;
    char directory[FILENAME_MAX + 1];
    if (!slash) {
        strcpy(directory, ".");
    } else if (slash == state_name_prefix) {
        strcpy(directory, "/");
    } else {
        size_t directory_len = slash - state_name_prefix;
        memcpy(directory, state_name_prefix, directory_len);
        directory[directory_len] = '\0';
    }

    DIR *dir = opendir(directory);
    if (!dir) return;

    int count = 0;
    size_t prefix_len = strlen(prefix);
    struct dirent *entry;
    while (count < MAX_SAVES && (entry = readdir(dir)) != NULL) {
        const char *suffix = entry->d_name;
        if (strncmp(suffix, prefix, prefix_len) != 0 || suffix[prefix_len] != '.')
            continue;
        suffix += prefix_len + 1;

        size_t suffix_len = strlen(suffix);
        if (suffix_len < 10 || suffix_len > 14 ||
            strcmp(suffix + suffix_len - 6, ".rtube") != 0)
            continue;
        size_t id_len = suffix_len - 6;
        if (id_len < 4 || id_len > 8) continue;
        char id_text[9];
        memcpy(id_text, suffix, id_len);
        id_text[id_len] = '\0';
        for (size_t i = 0; i < id_len; i++) {
            if (!((id_text[i] >= '0' && id_text[i] <= '9') ||
                  (id_text[i] >= 'a' && id_text[i] <= 'f')))
                break;
            if (i + 1 == id_len) {
                errno = 0;
                char *end;
                unsigned long value = strtoul(id_text, &end, 16);
                if (errno || *end || value > INT_MAX) break;

                char expected[16];
                snprintf(expected, sizeof(expected), "%04lx.rtube", value);
                if (strcmp(suffix, expected) != 0) break;

                size_t path_len = strlen(directory) + strlen(entry->d_name) + 2;
                char *path = malloc(path_len);
                if (!path) {
                    closedir(dir);
                    return;
                }
                snprintf(path, path_len, "%s/%s", directory, entry->d_name);
                struct stat st;
                int regular_file = stat(path, &st) == 0 && S_ISREG(st.st_mode);
                free(path);
                if (regular_file) {
                    save_list[count].id = (int)value;
                    save_list[count].mtime = st.st_mtime;
                    count++;
                }
            }
        }
    }
    closedir(dir);

    qsort(save_list, count, sizeof(save_list[0]), compare_save_entries);
    save_list_size = count;
}
void save_state(struct retro_core *core, int id, int playtime_s, struct video_frame *last_frame, uint8_t *frame_data) {
    header.aspect = last_frame->aspect;
    header.w = last_frame->w;
    header.h = last_frame->h;
    header.pitch = last_frame->pitch;
    header.fmt = last_frame->fmt;
    header.screen_data_size = last_frame->h * last_frame->pitch;
    header.decompressed_data_size = core->retro_serialize_size();
    header.playtime_s = playtime_s;
    ensure_buffer(&screen, &screen_capacity, LZ4_compressBound(header.screen_data_size));
    int csize = LZ4_compress_default((void *)frame_data, screen, header.screen_data_size, screen_capacity);
    rt_log("compressed state size %d => %d\n", header.screen_data_size, csize);
    header.screen_data_size = csize;
    ensure_buffer(&state_tmp, &state_tmp_capacity, header.decompressed_data_size);
    core->retro_serialize(state_tmp, header.decompressed_data_size);
    rt_log("state serialized (size = %d)\n", header.decompressed_data_size);
    ensure_buffer(&state, &state_capacity, LZ4_compressBound(header.decompressed_data_size));
    header.state_data_size = LZ4_compress_default(state_tmp, state, header.decompressed_data_size, state_capacity);
    rt_log("compressed state to %d\n", header.state_data_size);
    int fd = open(get_save_state_name(id), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    write(fd, header_magic, sizeof(header_magic));
    write(fd, &header, sizeof(struct state_header));
    write(fd, screen, header.screen_data_size);
    write(fd, state, header.state_data_size);
}
static int load_state_header(int fd, struct state_header *header) {
    uint32_t magic[2];
    int header_size;
    read(fd, magic, sizeof(magic));
    if (magic[0] != SAVE_MAGIC) {
        rt_log("invalid save state header\n");
        lseek(fd, 0, SEEK_SET);
        header_size = 28;
        header->decompressed_data_size = 1024*1024*20;
        header->playtime_s = 0;
    } else {
        header_size = magic[1];
    }
    read(fd, header, header_size);
    return 1;
}
int load_state_1(int id, struct video_frame *last_frame, uint8_t *frame_data) {
    int fd = open(get_save_state_name(id), O_RDONLY);
    if (fd < 0) return 0;
    rt_log("state loading start 1\n");
    load_state_header(fd, &header);
    if (last_frame) {
        ensure_buffer(&state_tmp, &state_tmp_capacity, header.screen_data_size);
        ensure_buffer(&screen, &screen_capacity, header.h * header.pitch);
        read(fd, state_tmp, header.screen_data_size);
        LZ4_decompress_safe(state_tmp, screen, header.screen_data_size, header.h * header.pitch);

        rt_log("state loading start 2\n");
        acquire(&last_frame->mutex);
        last_frame->w = header.w;
        last_frame->h = header.h;
        last_frame->pitch = header.pitch;
        last_frame->aspect = header.aspect;
        last_frame->fmt = header.fmt;
        last_frame->id = 1;
        memcpy(frame_data, screen, last_frame->h * last_frame->pitch);
        release(&last_frame->mutex);
    } else {
        lseek(fd, header.screen_data_size, SEEK_CUR);
    }
    rt_log("state loading start 3\n");
    ensure_buffer(&state_tmp, &state_tmp_capacity, header.state_data_size);
    read(fd, state_tmp, header.state_data_size);
    ensure_buffer(&state, &state_capacity, header.decompressed_data_size);
    header.state_data_size = LZ4_decompress_safe(state_tmp, state, header.state_data_size, state_capacity);
    rt_log("state loaded (size = %d)\n", header.state_data_size);
    return header.state_data_size > 0;
}
int load_state_2(struct retro_core *core) {
    if (!header.state_data_size) return 0;
    core->retro_unserialize(state, header.state_data_size);
    rt_log("state loaded 2 (size = %d)\n", header.state_data_size);
    return header.playtime_s;
}
