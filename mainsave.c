#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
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

int get_num_saves() {
    return save_list_size;
}
int new_save_entry() {
    if (save_list_size == MAX_SAVES) return -1;
    int lowest_free = 0;
    for (int i = 0; i < save_list_size; i++) {
        if (save_list[i].id == lowest_free) {
            lowest_free++;
            i = -1;
        }
    }
    save_list[save_list_size].id = lowest_free;
    save_list[save_list_size].mtime = time(NULL);
    save_list_size++;
    return lowest_free;
}

int save_pos_to_id(int pos) {
    if (pos < 0 || pos >= save_list_size) return -1;
    return save_list[save_list_size - 1 - pos].id;
}
int save_pos_to_timestamp(int pos) {
    if (pos < 0 || pos >= save_list_size) return -1;
    return save_list[save_list_size - 1 - pos].mtime;
}

void delete_save_entry(int pos) {
    if (pos < 0 || pos >= save_list_size) return;
    unlink(get_save_state_name(save_pos_to_id(pos)));
    for (int i = save_list_size - 1 - pos; i < save_list_size - 1; i++) {
        save_list[i] = save_list[i + 1];
    }
    save_list_size--;
}

static int compare_save_entries(const void *a, const void *b) {
    const struct save_entry *left = a;
    const struct save_entry *right = b;
    if (left->mtime < right->mtime) return -1;
    if (left->mtime > right->mtime) return 1;
    return (left->id > right->id) - (left->id < right->id);
}

int enumerate_saves() {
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
    if (!dir) return 0;
    size_t prefix_len = strlen(prefix);
    struct dirent *entry;
    while (save_list_size < MAX_SAVES && (entry = readdir(dir)) != NULL) {
        const char *suffix = entry->d_name;
        if (strncmp(suffix, prefix, prefix_len) != 0 || suffix[prefix_len] != '.') continue;
        suffix += prefix_len + 1;
        size_t suffix_len = strlen(suffix);
        if (suffix_len != 10 || strcmp(suffix + 4, ".rtube") != 0) continue;
        char *end = 0;
        int value = strtol(suffix, &end, 16);
        if (end != suffix + 4) continue;
        char path[PATH_MAX];
        snprintf(path, PATH_MAX, "%s/%s", directory, entry->d_name);
        struct stat st;
        if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
        save_list[save_list_size].id = value;
        save_list[save_list_size].mtime = st.st_mtime;
        save_list_size++;
    }
    closedir(dir);
    qsort(save_list, save_list_size, sizeof(save_list[0]), compare_save_entries);
    rt_log("Save list:\n");
    for (int i = 0; i < save_list_size; i++) {
        rt_log("  %d: %04x (mtime = %ld)\n", i, save_list[i].id, save_list[i].mtime);
    }
    return save_list_size;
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
    // rt_log("compressed state size %d => %d\n", header.screen_data_size, csize);
    header.screen_data_size = csize;
    ensure_buffer(&state_tmp, &state_tmp_capacity, header.decompressed_data_size);
    core->retro_serialize(state_tmp, header.decompressed_data_size);
    // rt_log("state serialized (size = %d)\n", header.decompressed_data_size);
    ensure_buffer(&state, &state_capacity, LZ4_compressBound(header.decompressed_data_size));
    header.state_data_size = LZ4_compress_default(state_tmp, state, header.decompressed_data_size, state_capacity);
    // rt_log("compressed state to %d\n", header.state_data_size);
    int fd = open(get_save_state_name(id), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    write(fd, header_magic, sizeof(header_magic));
    write(fd, &header, sizeof(struct state_header));
    write(fd, screen, header.screen_data_size);
    write(fd, state, header.state_data_size);
    close(fd);
    rt_log("state %d saved %d bytes\n", id, header.screen_data_size + header.state_data_size + sizeof(struct state_header) + sizeof(header_magic));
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
int load_state_1(int pos, struct slot_state *slot, int metadata_only) {
    int id = save_pos_to_id(pos);
    int fd = open(get_save_state_name(id), O_RDONLY);
    if (fd < 0) return 0;
    // rt_log("state loading start 1 %d %d\n", pos, id);
    load_state_header(fd, &header);
    if (slot) {
        struct video_frame *last_frame = &slot->frame;
        ensure_buffer(&state_tmp, &state_tmp_capacity, header.screen_data_size);
        ensure_buffer(&screen, &screen_capacity, header.h * header.pitch);
        read(fd, state_tmp, header.screen_data_size);
        LZ4_decompress_safe(state_tmp, screen, header.screen_data_size, header.h * header.pitch);
        // rt_log("state loading start 2\n");
        acquire(&last_frame->mutex);
        last_frame->w = header.w;
        last_frame->h = header.h;
        last_frame->pitch = header.pitch;
        last_frame->aspect = header.aspect;
        last_frame->fmt = header.fmt;
        last_frame->id = 1;
        slot->playtime_s = header.playtime_s;
        slot->timestamp = save_pos_to_timestamp(pos);
        slot->slot_pos = pos;
        slot->slot_id = id;
        memcpy(slot->frame_data, screen, last_frame->h * last_frame->pitch);
        release(&last_frame->mutex);
    } else {
        lseek(fd, header.screen_data_size, SEEK_CUR);
    }
    // rt_log("state loading start 3\n");
    if (!metadata_only) {
        ensure_buffer(&state_tmp, &state_tmp_capacity, header.state_data_size);
        read(fd, state_tmp, header.state_data_size);
        ensure_buffer(&state, &state_capacity, header.decompressed_data_size);
        header.state_data_size = LZ4_decompress_safe(state_tmp, state, header.state_data_size, state_capacity);
        rt_log("state %d(id=%d) loaded (size = %d)\n", pos, id, header.state_data_size);
    } else {
        rt_log("state %d(id=%d) meta loaded\n", pos, id);
    }
    close(fd);
    return header.state_data_size > 0;
}
int load_state_2(struct retro_core *core) {
    if (!header.state_data_size) return 0;
    core->retro_unserialize(state, header.state_data_size);
    rt_log("state deserialized\n");
    return header.playtime_s;
}
