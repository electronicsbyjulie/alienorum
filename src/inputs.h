
#ifndef _Inputs
#define _Inputs

#include "classes/objectsearch.h"

void center_selected();
void center_tracked();
void enter_model_view();
bool observer_supports_view(ViewMode mode);
bool observer_supports_earth_up();
// Return the object selected by this click, or -1.
int identify_object_under_cursor(ImGuiIO &io, float scene_offset = 0);
bool scene_accepts_mouse(const ImGuiIO& io);
struct SystemViewClicks
{
    int previous = -1;
    ImVec2 position;
    double released_at = 0;
    void update(ImGuiIO& io, float scene_offset);
    void release(int target, const ImGuiIO& io);
};
void pan_with_crosshairs(ImGuiIO &io);
void steer(Point axis, double rate);
void show_menu();
bool can_find_shore();
bool process_find_shore();
void find_time_steps();
void step_simulation_time(double days, bool preserve_solar_time = true);
void process_key_cmd_char(char c);
void process_key_cmd_ctrl_char(char c);
void process_key_cmd_ctrl_alt_char(char c);
bool keyboard_edit_field_active();
ImGuiKeyChord function_key_modifiers(const ImGuiIO& io);
void process_keyboard_commands(ImGuiIO &io);
void process_key_arrowup();
void process_key_arrowdn();
void process_key_arrowleft();
void process_key_arrowright();
void process_key_delete();
void process_key_home();
void process_key_end();
void process_key_F1();
void process_key_shift_F1();
void process_key_F2();
void process_key_shift_F2();
bool default_universe_load_pending();
void process_pending_universe_load();
void process_key_F3();
void process_key_shift_F3();
void process_key_F4();
void process_key_shift_F4();
void process_key_shift_F5();
void process_pending_constellation_reload();
void process_key_F5();
void process_key_F6();
void process_key_shift_F6();
void process_key_F7();
void process_key_shift_F7();
void process_key_F8();
void process_key_shift_F8();
void process_key_F9();
void process_key_shift_F9();
void process_key_F10();
void process_key_shift_F10();
void process_key_F11();
void process_key_shift_F11();
void process_key_F12();
void process_key_shift_F12();
void do_find();
bool apply_object_search_action(const alienorum::ObjectSearchMatch& match, alienorum::ObjectSearchAction action);
int lookfor_cb(ImGuiInputTextCallbackData* data);
void process_select_rise_sound();
void process_select_set_sound();

#endif
