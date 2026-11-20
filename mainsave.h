#ifndef MAINSAVE_H
#define MAINSAVE_H
#include <stdint.h>
void set_sate_state_name_prefix(const char *prefix);
const char *get_save_state_name(int id);
void save_state(struct retro_core *core, int id, int playtime_s, struct video_frame *last_frame, uint8_t *frame_data);
int load_state_1(int id, struct video_frame *last_frame, uint8_t *frame_data);
int load_state_2(struct retro_core *core);
int enumerate_saves(void);
int get_num_saves(void);
int new_save_entry(void);
int save_pos_to_id(int pos);
void delete_save_entry(int pos);
#endif
