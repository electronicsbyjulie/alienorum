
#ifndef _Dialogs
#define _Dialogs

#include "globals.h"
#include "classes/objectsearch.h"

void open_app_dialog(bool& visible);
void toggle_app_dialog(bool& visible);
bool begin_app_dialog(const char* title, bool& visible, ImGuiWindowFlags flags = 0);
void open_app_file_dialog(const char* key, const char* title, const char* filter, const IGFD::FileDialogConfig& config);
bool display_app_file_dialog(const char* key);

void open_object_search_results(alienorum::ObjectSearchResponse results);
void close_object_search_results();
bool object_search_results_open();
bool object_search_list_focused();
void draw_object_search_results(ImGuiIO& io);
void toggle_loaded_universe_objects_dialog();
bool loaded_universe_objects_dialog_open();
void draw_loaded_universe_objects_dialog();

// Optional snapshot of the displayed fields, independent of localized captions.
struct PanelField
{
    std::string id, value;
    float label_end, value_x;
    bool control;
};
using PanelFields = std::vector<PanelField>;
void draw_status_window(ImGuiIO &io, PanelFields* fields = nullptr);
void draw_objinf_window(ImGuiIO &io, PanelFields* fields = nullptr);
void draw_addcel_window(ImGuiIO &io);
void draw_objedit_window(ImGuiIO &io);
void reset_closed_object_editor();
void update_surface_edit_targets();
void draw_system_explorer(ImGuiIO &io);
const std::vector<int>& stellar_neighborhood_stars();
double stellar_neighborhood_scale();
void draw_stellar_neighborhood(ImGuiIO &io);
void draw_loc_window(ImGuiIO &io);
void draw_ast_window(ImGuiIO &io);
void draw_favestars_window(ImGuiIO &io);
void draw_comet_window(ImGuiIO &io);
void draw_sat_window(ImGuiIO &io);
void draw_universe_save_progress(ImGuiIO &io);
void draw_loading_backdrop(ImTextureID backdrop);
void draw_universe_load_progress(int percentage, ImTextureID backdrop = ImTextureID_Invalid);
void draw_app_window_template(ImGuiIO &io);
void draw_sky_worlds_dialog();

enum class ViewFileDialog
{
    save_scene,
    open_scene,
    save_universe_as,
    load_universe
};

void open_view_file_dialog(ViewFileDialog command);
void draw_view_file_dialogs();

#endif
