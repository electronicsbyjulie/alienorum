#include "../debris_disks.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>
#include <gtest/gtest.h>
#include "imgui_internal.h"
#include "universe_fixture.h"
#include "../classes/satellite.h"
#include "../dialogs.h"
#include "../fictionalstars_ui.h"
#include "../housekeeping.h"
#include "../inputs.h"
#include "../snapshot_frame.h"
#include "../visuals.h"

namespace
{
    namespace fs = std::filesystem;
    const fs::path source_root = fs::path(__FILE__).parent_path().parent_path();

    size_t literal_end(std::string_view code, size_t first)
    {
        for (size_t i = first + 1; i < code.size(); ++i)
        {
            if (code[i] == '\\') ++i;
            else if (code[i] == code[first]) return i + 1;
        }
        return code.size();
    }

    std::string read_code(const fs::path& path)
    {
        std::ifstream input(path);
        EXPECT_TRUE(input.is_open()) << path;
        const std::string code{std::istreambuf_iterator<char>(input), {}};
        std::string result;
        for (size_t i = 0; i < code.size();)
        {
            if (code.compare(i, 2, "//") == 0)
            {
                i = code.find('\n', i + 2);
            }
            else if (code.compare(i, 2, "/*") == 0)
            {
                const auto end = code.find("*/", i + 2);
                i = end == std::string::npos ? code.size() : end + 2;
            }
            else if (code[i] == '"' || code[i] == '\'')
            {
                const size_t end = literal_end(code, i);
                result.append(code, i, end - i);
                i = end;
            }
            else
            {
                if (!std::isspace(static_cast<unsigned char>(code[i]))) result += code[i];
                ++i;
            }
        }
        return result;
    }

    // Stop at the requested delimiter outside nested expressions and string literals.
    size_t delimiter(std::string_view code, size_t first, std::string_view stops)
    {
        int depth = 0;
        for (size_t i = first; i < code.size(); ++i)
        {
            const char c = code[i];
            if (c == '"' || c == '\'') i = literal_end(code, i) - 1;
            else if (depth == 0 && stops.find(c) != std::string_view::npos) return i;
            else if (c == '(' || c == '[' || c == '{') ++depth;
            else if (c == ')' || c == ']' || c == '}') --depth;
        }
        return std::string_view::npos;
    }

    std::string_view binding_block(std::string_view code, std::string_view begins, std::string_view ends)
    {
        const auto first = code.find(begins);
        EXPECT_NE(first, std::string_view::npos) << begins;
        if (first == std::string_view::npos) return {};
        auto content = first;
        if (ends == "}")
        {
            const auto open = delimiter(code, first, "{");
            EXPECT_NE(open, std::string_view::npos) << begins;
            if (open == std::string_view::npos) return {};
            content = open + 1;
        }
        const auto last = delimiter(code, content, ends);
        EXPECT_NE(last, std::string_view::npos) << begins;
        if (last == std::string_view::npos) return {};
        return code.substr(first, last - first + 1);
    }

    std::string menu_shortcuts(std::string_view menu)
    {
        std::vector<std::string_view> entries;
        constexpr std::string_view call = "ImGui::MenuItem(";
        for (auto start = menu.find(call); start != std::string_view::npos; start = menu.find(call, start + call.size()))
        {
            const auto label = start + call.size();
            const auto comma = delimiter(menu, label, ",");
            if (comma == std::string_view::npos) break;
            const auto end = delimiter(menu, comma + 1, ",)");
            if (end == std::string_view::npos) break;
            if (menu.substr(comma + 1, end - comma - 1) == "nullptr") continue;
            entries.push_back(menu.substr(label, end - label));
        }
        std::sort(entries.begin(), entries.end());
        std::string result;
        for (const auto entry : entries)
        {
            result.append(entry);
            result += '\n';
        }
        return result;
    }
}

TEST(KeyboardShortcutCompatibility, PreservesPublishedMenuLabelsAndKeys)
{
    const std::string inputs = read_code(source_root / "inputs.cpp");
    const auto standard_menu = menu_shortcuts(binding_block(inputs, "voidshow_menu(", "}"));
    constexpr std::string_view expected_menu = R"keys("Accelerate Backward","Home"
"Accelerate Forward","End"
"Add Asteroid...","."
"Add Comet...",";"
"Add Object...","Shift+A"
"Add Satellite...","^"
"Add to Favorite Stars","Ctrl+D"
"Advance One Century","Z"
"Advance One Day","D"
"Advance One Decade","Ctrl+Y"
"Advance One Hour","H"
"Advance One Millennium","Ctrl+Z"
"Advance One Minute","I"
"Advance One Month","M"
"Advance One Year","Y"
"Alert on Rise","["
"Alert on Set","]"
"Azimuth 180deg","8"
"Azimuth 270deg","4"
"Azimuth 90deg","6"
"Azimuth zero","5"
"Bayer Designations","Shift+F"
"Binary Systems","2"
"Brightest Stars","A"
"Clear Selection","Shift+S"
"Clear Tracking","Shift+T"
"Clouds","Ctrl+C"
"Constellations","C"
"Coordinate Axes","|"
"Decrease Brightness","Shift+B"
"Decrease Gamma","~"
"Default Annotations","1"
"Delete Object","Del"
"Dust and Debris Disks","Ctrl+J"
"Dynamically Update Surface Ice","Ctrl+Shift+I"
"Earth-Up (for satellites)","Shift+J"
"Ecliptic","Ctrl+E"
"Edit Object...","Shift+E"
"Favorite Star Labels","Ctrl+Shift+D"
"Favorite Stars","F7"
"Find Shore","Ctrl+F"
"Flamsteed Numbers","F"
"Full Stop","X"
"Fullscreen","F11"
"Galactic","Ctrl+G"
"Galaxy Band","Shift+K"
"Galaxy Labels","K"
"Go and Use Local Timesteps","Ctrl+O"
"Go to Object","O"
"Gould Uranometria Numbers","Shift+G"
"Hide Mouse Cursor",","
"ICRF","Ctrl+I"
"Import SSC Add-On...","F6"
"Increase Brightness","B"
"Increase Gamma","`"
"Info Panel","N"
"Intrinsically Brightest","V"
"Load Default Universe","F2"
"Load Universe...","F4"
"Local System Labels","P"
"Local System Objects","Shift+V"
"Local Timestep","F10"
"Local","Ctrl+L"
"Loosen Threshold","<"
"Nearest Stars","Shift+N"
"Next Theme","3"
"Objects in Loaded Universes…","Shift+F4"
"Open Scene…","Ctrl+Shift+O"
"Orbits","Shift+O"
"Populate Region...","Ctrl+P"
"Previous Theme","#"
"RA/Dec Grid","G"
"Realism Mode (no annotations)","!"
"Red Light Mode","Shift+R"
"Regenerate Clouds","Ctrl+Shift+C"
"Reload Constellations","F5"
"Reset Brightness and Zoom","%"
"Return Home","R"
"Return to Present","@"
"Rewind One Century","Shift+Z"
"Rewind One Day","Shift+D"
"Rewind One Decade","Ctrl+Shift+Y"
"Rewind One Hour","Shift+H"
"Rewind One Millennium","Ctrl+Shift+Z"
"Rewind One Minute","Shift+I"
"Rewind One Month","Shift+M"
"Rewind One Year","Shift+Y"
"Satellites","J"
"Save Scene…","Ctrl+Shift+S"
"Save Snapshot Without Interface","Shift+F12"
"Save Snapshot","F12"
"Save Universe As…","Ctrl+U"
"Save Vantage Constellations","Shift+F5"
"Save universe files","U"
"Search...","F3"
"Short Labels","Ctrl+S"
"Sky & Worlds","F9"
"Slow Down","-"
"Spaceflight/Speed Up","+"
"Star Labels","L"
"Stars with Known Poles","Shift+X"
"Stars with Planets in HZ","Shift+L"
"Stars with Planets","Shift+P"
"Status Panel","S"
"Steer Down","Down Arrow"
"Steer Left","Left Arrow"
"Steer Right","Right Arrow"
"Steer Up","Up Arrow"
"Stellar Neighborhood","0"
"Sunlike Stars","Shift+C"
"System Explorer","E"
"Terrain","Ctrl+T"
"Tighten Threshold",">"
"Track Selected","T"
"Unconfirmed and Controversial Planets","F8"
"Warp Speed","W"
"White Background Mode","Shift+W"
"Write User Settings","Shift+U"
"Zoom In","*"
"Zoom Out","/"
vmtext[0],"&"
vmtext[1],"_"
vmtext[3],"\\"
vmtext[4],"Ctrl+V"
vmtext[mode],next_surface_map_view(view_mode)==mode?"$":nullptr
vmtext[vm_model],":"
)keys";
    EXPECT_EQ(std::string_view(standard_menu), expected_menu) << "F1 menu labels and keys";
}

class KeyboardShortcutEvents : public UniverseFixture
{
protected:
    void SetUp() override
    {
        UniverseFixture::SetUp();
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(800, 600);
        unsigned char* pixels;
        int width, height;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }

    void TearDown() override
    {
        selected = trackidx = -1;
        delete_the_universe();
        ImGui::DestroyContext();
        UniverseFixture::TearDown();
    }

    static void frame(bool dispatch)
    {
        ImGui::NewFrame();
        if (dispatch) process_keyboard_commands(ImGui::GetIO());
        ImGui::EndFrame();
    }

    static void type(char key)
    {
        ImGui::GetIO().AddInputCharacter(key);
        frame(true);
    }

    static void press(ImGuiKey key, bool control = false, bool shift = false)
    {
        auto& io = ImGui::GetIO();
        if (control) io.AddKeyEvent(ImGuiMod_Ctrl, true);
        if (shift) io.AddKeyEvent(ImGuiMod_Shift, true);
        io.AddKeyEvent(key, true);
        frame(true);
        io.AddKeyEvent(key, false);
        if (shift) io.AddKeyEvent(ImGuiMod_Shift, false);
        if (control) io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame(false);
    }
};

class AppInteractionEvents : public KeyboardShortcutEvents
{
    std::vector<std::function<void()>> restore;

protected:
    template<class T, class U>
    void set(T& value, const U& next)
    {
        restore.push_back([&value, previous = value]() { value = previous; });
        value = next;
    }

    void TearDown() override
    {
        for (auto step = restore.rbegin(); step != restore.rend(); ++step) (*step)();
        KeyboardShortcutEvents::TearDown();
    }

    void click_object_menu_item(int row, const std::function<void()>& draw_panels = {})
    {
        const auto draw = [&]()
        {
            ImGui::NewFrame();
            show_menu();
            if (draw_panels) draw_panels();
            ImGui::EndFrame();
        };
        ImGui::NewFrame();
        if (ImGui::BeginMainMenuBar())
        {
            ImGui::OpenPopup("Object");
            ImGui::EndMainMenuBar();
        }
        show_menu();
        ImGui::EndFrame();
        draw();
        const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
        const auto* popup = popups.empty() ? nullptr : popups.back().Window;
        ASSERT_NE(popup, nullptr);
        const auto& style = ImGui::GetStyle();
        const float y = row < 0 ? popup->Pos.y + popup->Size.y - style.WindowPadding.y
            - ImGui::GetTextLineHeight() / 2 : popup->Pos.y + style.WindowPadding.y
            + row * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetTextLineHeight() / 2;
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(popup->Pos.x + 28, y);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        draw();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        draw();
        if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, false);
    }
};

TEST_F(AppInteractionEvents, InFlightControlShortcutsApplyGalacticAndIcrfPlanes)
{
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(vplane_mode, vplane_local);
    set(inside_galaxy_idx, -1);
    set(here, CelestialLocation{});
    set(save_viewer_latlon, false);
    set(viewchanged, false);
    here.local_position = Point(12, 34, 56);
    here.system_center = Point(2 * light_year, 0, 0);
    const auto position = here;
    press(ImGuiKey_G, true);
    set_viewer_location_and_plane();
    const auto north = to_viewer_plane(galactic_north);
    EXPECT_EQ(vplane_mode, vplane_galactic);
    EXPECT_NEAR(north.y / north.magnitude(), 1, 1e-12);
    EXPECT_DOUBLE_EQ(here.distance_to(position), 0);
    press(ImGuiKey_I, true);
    set_viewer_location_and_plane();
    EXPECT_EQ(vplane_mode, vplane_ICRF);
    EXPECT_DOUBLE_EQ(here.equatorial_plane.a, 0);
    EXPECT_DOUBLE_EQ(here.distance_to(position), 0);
}

TEST_F(AppInteractionEvents, TrackedObjectUpdatesTheInfoPanelWithoutMouseMovement)
{
    auto* previous = make_star("Previous hovered object");
    auto* tracked = make_star("Current tracked object");
    double magnitudes[] = {3, 4};
    set(vmag_cache, magnitudes + 0);
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(trackidx, tracked->seqno);
    set(is_an_obj_under_cursor, previous->seqno);
    set(is_mouse_over_window, true);
    set(objinfwnd, true);
    ImGui::NewFrame();
    ImGui::LogToBuffer();
    draw_objinf_window(ImGui::GetIO());
    const std::string contents = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::EndFrame();
    EXPECT_NE(contents.find("TRACKING"), std::string::npos) << contents;
    EXPECT_NE(contents.find(tracked->name), std::string::npos) << contents;
    EXPECT_EQ(contents.find(previous->name), std::string::npos) << contents;
}

TEST_F(AppInteractionEvents, SystemViewVisitsAnObjectAfterTwoStationarySceneClicks)
{
    auto* host = make_star("System view host");
    auto* target = make_planet(host, "Double click target");
    double magnitudes[] = {1, 3};
    set(vmag_cache, magnitudes + 0);
    set(whereami, host->seqno);
    set(mycenobj, static_cast<CelestialObject*>(host));
    set(view_mode, vm_system);
    set(trackidx, -1);
    set(selected, -1);
    set(is_click, false);
    set(dragged, false);
    set(is_an_obj_under_cursor, -1);
    set(is_a_locale_under_cursor, static_cast<Locale*>(nullptr));
    set(here, CelestialLocation{});
    set(velocity, Point{});
    set(zoom, 1.0);
    set(global_brightness, default_brightness);
    host->cenobj = target->cenobj = host;
    invalidate_frame_objects();
    frame_pick_candidates();
    target->drawnx = target->drawny = 300;
    target->drawnxmin = target->drawnymin = 292;
    target->drawnxmax = target->drawnymax = 308;
    SystemViewClicks clicks;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(300, 300);
    const auto release = [&](bool over_scene)
    {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(false);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        ImGui::NewFrame();
        is_click = io.MouseReleased[ImGuiMouseButton_Left];
        EXPECT_TRUE(is_click);
        clicks.release(over_scene ? identify_object_under_cursor(io) : -1, io);
        ImGui::EndFrame();
    };
    // The first release belongs to the UI at the same screen coordinates.
    release(false);
    release(true);
    EXPECT_EQ(whereami, host->seqno);
    EXPECT_EQ(selected, target->seqno);
    release(true);
    EXPECT_EQ(whereami, target->seqno);
    EXPECT_EQ(view_mode, vm_horizon);
}

TEST_F(AppInteractionEvents, SystemViewDoubleClickWorksDuringScrollSettling)
{
    auto* host = make_star("System view host");
    auto* target = make_planet(host, "Click target below the menu");
    host->cenobj = target->cenobj = host;
    constexpr float offset = 20;
    target->drawnx = 300;
    target->drawny = 200;
    target->drawnxmin = 292;
    target->drawnxmax = 308;
    target->drawnymin = 192;
    target->drawnymax = 208;
    double magnitudes[] = {1, 3};
    set(vmag_cache, static_cast<double*>(magnitudes));
    set(whereami, host->seqno);
    set(mycenobj, static_cast<CelestialObject*>(host));
    set(view_mode, vm_system);
    set(trackidx, -1);
    set(selected, -1);
    set(dragging, true);
    set(dragged, true);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    set(is_mouse_over_window, false);
    set(is_click, false);
    set(here, CelestialLocation{});
    set(velocity, Point{});
    set(zoom, 1.0);
    set(global_brightness, default_brightness);
    invalidate_frame_objects();

    SystemViewClicks clicks;
    auto& io = ImGui::GetIO();
    const auto click = [&](bool move_while_pressed)
    {
        io.AddMousePosEvent(300, 200 + offset);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame(false);
        if (move_while_pressed)
        {
            io.AddMousePosEvent(304, 200 + offset);
            frame(false);
            io.AddMousePosEvent(300, 200 + offset);
            frame(false);
        }
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        ImGui::NewFrame();
        EXPECT_TRUE(io.MouseReleased[ImGuiMouseButton_Left]);
        clicks.update(io, offset);
        ImGui::EndFrame();
    };

    click(false);
    EXPECT_EQ(selected, target->seqno);
    click(true);
    EXPECT_EQ(whereami, host->seqno);
    click(false);
    EXPECT_EQ(whereami, host->seqno);
    click(false);
    EXPECT_EQ(whereami, target->seqno);
    EXPECT_EQ(view_mode, vm_horizon);
}

TEST_F(AppInteractionEvents, ObjectSearchMenuFocusesTheStatusTextbox)
{
    make_star();
    make_star("Another primary");
    set(themes, std::vector<std::string>{default_theme});
    set(themes_selected_idx, 0);
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(statuswnd, false);
    set(focus_findbox, false);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    auto& io = ImGui::GetIO();
    const auto draw = [&]() { if (statuswnd) draw_status_window(io); };
    click_object_menu_item(0, draw);
    ASSERT_TRUE(statuswnd);
    for (int tick = 0; tick < 2; ++tick)
    {
        ImGui::NewFrame();
        draw();
        ImGui::EndFrame();
    }
    auto* status = ImGui::FindWindowByName("Status (S)");
    ASSERT_NE(status, nullptr);
    EXPECT_EQ(ImGui::GetActiveID(), status->GetID("##find"));
}

TEST_F(AppInteractionEvents, OrdinaryMenuClickKeepsTheSceneAndShieldsItsObjects)
{
    auto* host = make_star();
    set(selected, host->seqno);
    set(splash, false);
    set(take_snapshot, false);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    set(is_mouse_over_window, false);
    set(statuswnd, false);
    set(focus_findbox, false);
    click_object_menu_item(0);
    ASSERT_TRUE(menu_clicked);
    EXPECT_TRUE(focus_findbox);
    EXPECT_EQ(selected, host->seqno);
    EXPECT_TRUE(alienorum::draw_snapshot_scene(menu_clicked, take_snapshot, splash));
    mouse_over_menu = false;
    ImGui::GetIO().WantCaptureMouse = false;
    EXPECT_FALSE(scene_accepts_mouse(ImGui::GetIO()));
}

TEST_F(AppInteractionEvents, OpeningDialogsPlacesThemAboveAnExistingWindow)
{
    auto* host = make_star();
    make_planet(host, "Dialog target");
    set(selected, host->seqno);
    set(addcenidx, -1);
    set(addcelwnd, false);
    set(astwnd, false);
    set(fdlg_shown, false);
    const bool previous_loaded = astorb_loaded.exchange(true);
    const auto draw = [&]()
    {
        ImGui::NewFrame();
        ImGui::Begin("Covering Window");
        ImGui::End();
        if (addcelwnd) draw_addcel_window(ImGui::GetIO());
        if (astwnd) draw_ast_window(ImGui::GetIO());
        draw_fictional_region();
        draw_view_file_dialogs();
        ImGui::EndFrame();
    };
    draw();
    const auto check_front = [&](const char* title)
    {
        draw();
        auto* dialog = ImGui::FindWindowByName(title);
        auto* cover = ImGui::FindWindowByName("Covering Window");
        ASSERT_NE(dialog, nullptr);
        ASSERT_NE(cover, nullptr);
        EXPECT_GT(ImGui::FindWindowDisplayIndex(dialog), ImGui::FindWindowDisplayIndex(cover));
        EXPECT_EQ(ImGui::GetCurrentContext()->NavWindow, dialog);
        ImGui::SetWindowFocus("Covering Window");
    };
    process_key_cmd_char('A');
    check_front("Add Object");
    process_key_cmd_char('A');
    check_front("Add Object");
    process_key_cmd_char('.');
    check_front("Add Asteroids");
    process_key_cmd_ctrl_char('p');
    check_front("Populate Region");
    process_key_cmd_ctrl_char('p');
    check_front("Populate Region");
    close_fictional_region();
    process_key_F4();
    check_front("Load Universe##ChooseFileDlgKey");
    ImGuiFileDialog::Instance()->Close();
    astorb_loaded = previous_loaded;
}

TEST_F(AppInteractionEvents, DeleteMenuOnlyActivatesForALiveUserAddedTarget)
{
    auto* host = make_star();
    auto* catalog = make_planet(host, "Catalog world");
    auto* authored = make_planet(host, "User world");
    authored->user_added = true;
    set(whereami, host->seqno);
    set(selected, -1);
    set(trackidx, -1);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    click_object_menu_item(-1);
    EXPECT_FALSE(menu_clicked);
    selected = catalog->seqno;
    trackidx = authored->seqno;
    click_object_menu_item(-1);
    EXPECT_FALSE(menu_clicked);
    EXPECT_FALSE(catalog->deleted);
    EXPECT_FALSE(authored->deleted);
    selected = -1;
    click_object_menu_item(-1);
    EXPECT_TRUE(menu_clicked);
    EXPECT_TRUE(authored->deleted);
}

TEST_F(AppInteractionEvents, ViewTitlesMoveByTheHeightOfTheMenuBar)
{
    auto* star = make_star("Title target");
    set(whereami, star->seqno);
    set(mycenobj, static_cast<CelestialObject*>(star));
    set(view_mode, vm_skymap);
    set(menu, false);
    set(menu_ht, 0);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    for (const auto mode : {vm_skymap, vm_system, vm_sunclock, vm_bumpmap, vm_thermal})
    {
        SCOPED_TRACE(mode);
        view_mode = mode;
        menu = false;
        ImGui::NewFrame();
        draw_view_title();
        const auto& original = ImGui::GetBackgroundDrawList()->VtxBuffer;
        ASSERT_GT(original.Size, 4);
        std::vector<ImDrawVert> baseline(original.begin(), original.end());
        ImGui::EndFrame();

        menu = true;
        ImGui::NewFrame();
        show_menu();
        ASSERT_GT(menu_ht, 0);
        draw_view_title();
        const auto& moved = ImGui::GetBackgroundDrawList()->VtxBuffer;
        ASSERT_EQ(static_cast<size_t>(moved.Size), baseline.size());
        for (int i = 0; i < moved.Size; ++i)
        {
            EXPECT_FLOAT_EQ(moved[i].pos.x, baseline[i].pos.x);
            EXPECT_FLOAT_EQ(moved[i].pos.y, baseline[i].pos.y + menu_ht);
        }
        ImGui::EndFrame();
    }
}

TEST_F(AppInteractionEvents, OpenMenuMovesTheObjectHitTargetWithTheScene)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->drawnx = 200;
    world->drawny = 100;
    world->drawnxmin = 196;
    world->drawnxmax = 204;
    world->drawnymin = 96;
    world->drawnymax = 104;
    double magnitudes[] = {2, 5};
    set(vmag_cache, static_cast<double*>(magnitudes));
    set(mycenobj, static_cast<CelestialObject*>(host));
    set(whereami, host->seqno);
    set(selected, -1);
    set(trackidx, -1);
    set(is_click, true);
    set(dragged, false);
    set(circle_size, 4);
    set(menu, true);
    set(menu_ht, 0);
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    auto& io = ImGui::GetIO();

    for (const ViewMode mode : {vm_skymap, vm_system})
    {
        set(view_mode, mode);
        ImGui::NewFrame();
        show_menu();
        ASSERT_GT(menu_ht, 8);
        EXPECT_FLOAT_EQ(view_scene_offset(), menu_ht);
        io.MousePos = ImVec2(200, 100);
        EXPECT_EQ(identify_object_under_cursor(io, view_scene_offset()), -1);
        io.MousePos.y += menu_ht;
        EXPECT_EQ(identify_object_under_cursor(io, view_scene_offset()), world->seqno);
        ImGui::EndFrame();
    }
}

TEST_F(AppInteractionEvents, PlanetfallRequiresAPlanetOrMoon)
{
    auto* star = make_star();
    auto* planet = make_planet(star);
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(show_localsys, false);
    set(viewchanged, false);
    set(altitude, 0.0);
    for (int observer : {-1, star->seqno, planet->seqno})
    {
        whereami = observer;
        view_mode = vm_spaceship;
        EXPECT_EQ(observer_supports_view(vm_horizon), observer == planet->seqno);
        type('_');
        EXPECT_EQ(view_mode, observer == planet->seqno ? vm_horizon : vm_spaceship);
    }
}

TEST_F(AppInteractionEvents, MapViewsRequireACompatibleObserver)
{
    auto* star = make_star();
    auto* planet = make_planet(star);
    auto* satellite = new Satellite;
    ASSERT_TRUE(append_cel(satellite));
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(viewchanged, false);
    set(altitude, 0.0);
    set(azimuth, 0.0);
    set(zoom, 1.0);
    for (int observer : {-1, satellite->seqno, star->seqno, planet->seqno})
    {
        whereami = observer;
        const bool compatible = observer == star->seqno || observer == planet->seqno;
        view_mode = vm_spaceship;
        for (const auto mode : {vm_sunclock, vm_bumpmap, vm_thermal})
        {
            EXPECT_EQ(observer_supports_view(mode), compatible);
            type('$');
            EXPECT_EQ(view_mode, compatible ? mode : vm_spaceship);
        }
    }
}

TEST_F(AppInteractionEvents, CelestialAtlasAndSolarSystemRequireAnAnchoredObserver)
{
    auto* star = make_star();
    make_planet(star);
    set(whereami, -1);
    set(mycenobj, static_cast<CelestialObject*>(star));
    set(view_mode, vm_spaceship);
    set(statuswnd, true);
    set(lbl_localsys, false);
    set(system_view_yaw, 0.0);
    set(system_view_pitch, 0.0);
    set(zoom, 1.0);
    set(altitude, 0.0);
    set(azimuth, 0.0);
    for (int observer : {-1, star->seqno})
    {
        whereami = observer;
        view_mode = vm_spaceship;
        const bool anchored = observer >= 0;
        EXPECT_EQ(observer_supports_view(vm_skymap), anchored);
        process_key_cmd_char('\\');
        EXPECT_EQ(view_mode, anchored ? vm_skymap : vm_spaceship);
        EXPECT_EQ(observer_supports_view(vm_system), anchored);
        process_key_cmd_ctrl_char('v');
        EXPECT_EQ(view_mode, anchored ? vm_system : vm_spaceship);
    }
}

TEST_F(AppInteractionEvents, EarthUpOnlyAppliesWhenObservingASatellite)
{
    auto* star = make_star();
    auto* satellite = new Satellite;
    ASSERT_TRUE(append_cel(satellite));
    set(whereami, -1);
    set(satview_upsidedown, false);
    for (int observer : {-1, star->seqno, satellite->seqno})
    {
        whereami = observer;
        EXPECT_EQ(observer_supports_earth_up(), observer == satellite->seqno);
        type('J');
        EXPECT_EQ(satview_upsidedown, observer == satellite->seqno);
    }
}

TEST_F(AppInteractionEvents, TakeoffStartsAtEyeHeightAboveTheMappedSurface)
{
    class ElevationMap : public Map
    {
    public:
        explicit ElevationMap(double elevation)
        {
            image_width = image_height = 4;
            allocated = 16;
            lon_scale = image_width / (2 * _pi);
            lat_scale = image_height / _pi;
            bump_data = new double[allocated];
            std::fill_n(bump_data, allocated, elevation);
            touch_gen();
        }
    };
    auto* star = make_star();
    auto* planet = make_planet(star);
    auto* moon = new Moon;
    ASSERT_TRUE(append_cel(moon));
    moon->type = rocky;
    moon->width = 8000;
    moon->height = 2000;
    moon->depth = 4000;
    planet->volumetric_mean_radius = 10000;
    planet->oblateness = .25;
    planet->orbit->period = 50 * oneday;
    set(whereami, -1);
    set(view_mode, vm_spaceship);
    set(viewchanged, false);
    set(viewer_lat, half_pi);
    set(viewer_lon, 0.0);
    set(viewer_eye_height, 2.0);
    set(altitude, half_pi);
    set(azimuth, 0.0);
    set(azimuth_correction, 0.0);
    set(npaz, 0.0);
    set(npdummy.location, CelestialLocation{});
    set(here, CelestialLocation{});
    set(velocity, Point{});
    set(took_off_from, -1);
    set(tookoff_countdown, 0);
    set(viewer_locale, std::string());
    for (auto* body : {static_cast<Planet*>(moon), planet})
    {
        body->location.local_position = Point(100, 200, 300);
        body->surf_map = new ElevationMap(body == moon ? -30 : 75);
        const double polar_radius = body == moon ? moon->height / 2
            : planet->volumetric_mean_radius * std::pow(1 - planet->oblateness, 2.0 / 3.0);
        const double elevation = body == moon ? -30 : 75;
        whereami = body->seqno;
        view_mode = vm_horizon;
        here = body->location;
        velocity = Point();
        type('+');
        EXPECT_EQ(whereami, -1);
        EXPECT_EQ(took_off_from, body->seqno);
        EXPECT_EQ(view_mode, vm_spaceship);
        EXPECT_NEAR(here.local_position.x, 100, 1e-8);
        EXPECT_NEAR(here.local_position.y, 200 + polar_radius + elevation + viewer_eye_height, 1e-8);
        EXPECT_NEAR(here.local_position.z, 300, 1e-8);
        EXPECT_GT(velocity.y, 0);
    }
}

TEST_F(AppInteractionEvents, SpacetimeMenuTakeoffCarriesOrbitalMotionIntoFreeFlight)
{
    auto* sun = make_star("Sun");
    sun->distance = 0;
    sun->cenobj = sun;
    auto* world = make_planet(sun);
    world->volumetric_mean_radius = 10000;
    world->sidereal_rotational_period = oneday;
    world->orbit->epoch = J2000;
    world->orbit->mean_anomaly = 0;
    double magnitudes[2]{}, radii[2]{};
    set(vmag_cache, static_cast<double*>(magnitudes));
    set(angular_radius, static_cast<double*>(radii));
    set(whereami, world->seqno);
    set(mycenobj, static_cast<CelestialObject*>(sun));
    set(trackidx, -1);
    set(selected, -1);
    set(vplane_mode, vplane_local);
    set(view_mode, vm_horizon);
    set(viewer_lat, half_pi);
    set(viewer_lon, 0.0);
    set(viewer_eye_height, 2.0);
    set(altitude, half_pi);
    set(azimuth, 0.0);
    set(azimuth_correction, 0.0);
    set(npaz, 0.0);
    set(npdummy.location, CelestialLocation{});
    set(here, CelestialLocation{});
    set(velocity, Point{});
    set(took_off_from, -1);
    set(tookoff_countdown, 0);
    set(viewer_locale, std::string{});
    set(menu_clicked, false);
    set(mouse_over_menu, false);
    set(viewchanged, false);
    set(simnow, double(J2000_TIME_T));
    compute_object_draw_coordinates();

    auto show = []()
    {
        ImGui::NewFrame();
        show_menu();
        ImGui::EndFrame();
    };
    ImGui::NewFrame();
    ASSERT_TRUE(ImGui::BeginMainMenuBar());
    ImGui::OpenPopup("Spacetime");
    ImGui::EndMainMenuBar();
    show_menu();
    ImGui::EndFrame();
    show();
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    ASSERT_FALSE(popups.empty());
    const auto* popup = popups.back().Window;
    ASSERT_NE(popup, nullptr);
    const auto& style = ImGui::GetStyle();
    const float row = ImGui::GetTextLineHeightWithSpacing();
    const float y = popup->Pos.y + style.WindowPadding.y + 4 * row
        + style.ItemSpacing.y + 1 + ImGui::GetTextLineHeight() / 2;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(popup->Pos.x + 28, y);
    show();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    show();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    show();

    ASSERT_TRUE(menu_clicked);
    ASSERT_EQ(view_mode, vm_spaceship);
    ASSERT_EQ(whereami, -1);
    EXPECT_NEAR(here.distance_to(world->location), 10002, .001);
    const Point thrust = velocity;
    const double elapsed = 1.1 / target_frame_rate;
    here.local_position += viewer_displacement(thrust, elapsed);
    simnow += elapsed;
    compute_object_draw_coordinates();
    EXPECT_NEAR(here.distance_to(world->location), 11102, .01);
    const Point orbital_motion = velocity - thrust;
    EXPECT_NEAR(orbital_motion.magnitude(), 2 * _pi * AU / world->orbit->period / target_frame_rate, 3);
    const Point free_flight = velocity;
    here.local_position += viewer_displacement(free_flight, elapsed);
    simnow += elapsed;
    compute_object_draw_coordinates();
    EXPECT_NEAR(here.distance_to(world->location), 12202, .1);
    EXPECT_DOUBLE_EQ((velocity - free_flight).magnitude(), 0);
}

TEST(ViewModeLabels, InterfaceCopyKeepsViewNamesLowercase)
{
    const std::regex mode_name(
        R"(\b(spaceship|planetfall|sun[ -]?clock|celestial atlas|sky[ -]map|sky atlas|system[ -]view|solar system|bump map|thermal map|3d model|model view|horizon view)\b)",
        std::regex::icase);
    for (const auto* file : {"alienorum.cpp", "dialogs.cpp", "inputs.cpp", "visuals.cpp", "sunclock_gpu.cpp", "classes/misc.cpp"})
    {
        const auto code = read_code(source_root / file);
        for (auto match = std::sregex_iterator(code.begin(), code.end(), mode_name);
             match != std::sregex_iterator(); ++match)
        {
            EXPECT_EQ(match->str().find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ"), std::string::npos) << file;
        }
    }
}

TEST(ViewModeLabels, DocumentationKeepsPlanetfallLowercase)
{
    const std::regex mode_name(R"(\bplanetfall\b)", std::regex::icase);
    const auto check_document = [&](const fs::directory_entry& entry)
    {
        const auto extension = entry.path().extension();
        if (!entry.is_regular_file() || (extension != ".md" && extension != ".txt"
            && extension != ".rst" && extension != ".adoc" && extension != ".html" && extension != ".org")) return;
        std::ifstream input(entry.path());
        ASSERT_TRUE(input.is_open()) << entry.path();
        const std::string text{std::istreambuf_iterator<char>(input), {}};
        for (auto match = std::sregex_iterator(text.begin(), text.end(), mode_name);
             match != std::sregex_iterator(); ++match)
        {
            EXPECT_TRUE(match->str() == "planetfall") << entry.path();
        }
    };
    const auto root = fs::absolute(source_root).parent_path();
    for (const auto& file : fs::directory_iterator(root)) check_document(file);
    for (const auto& file : fs::recursive_directory_iterator(root / "docs")) check_document(file);
}

TEST_F(KeyboardShortcutEvents, ViewMenuAndStatusPickerDisplayAllModeNamesInLowercase)
{
    constexpr const char* labels[] =
    {
        "spaceship", "planetfall", "sun clock", "celestial atlas",
        "solar system", "bump map", "thermal", "3d model"
    };
    static_assert(std::size(labels) == NUM_VIEWMODES);
    const auto menu_flags = std::make_tuple(mouse_over_menu, menu_clicked);
    ImGui::NewFrame();
    if (ImGui::BeginMainMenuBar())
    {
        ImGui::OpenPopup("View");
        ImGui::EndMainMenuBar();
    }
    show_menu();
    ImGui::EndFrame();

    ImGui::NewFrame();
    ImGui::LogToBuffer();
    show_menu();
    const std::string parent_menu_text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ASSERT_TRUE(ImGui::BeginMainMenuBar());
    ASSERT_TRUE(ImGui::BeginMenu("View"));
    ImGui::OpenPopup("View Mode");
    ImGui::EndMenu();
    ImGui::EndMainMenuBar();
    ImGui::EndFrame();

    // Lay out the newly opened submenu before capturing all of its rows.
    ImGui::NewFrame();
    show_menu();
    ImGui::EndFrame();

    ImGui::NewFrame();
    ImGui::LogToBuffer();
    show_menu();
    const std::string menu_text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ASSERT_EQ(ImGui::GetCurrentContext()->OpenPopupStack.Size, 2);
    ImGui::EndFrame();
    ImGui::ClosePopupToLevel(0, false);
    std::tie(mouse_over_menu, menu_clicked) = menu_flags;

    const auto status_state = std::make_tuple(whereami, view_mode, statuswnd, themes_selected_idx);
    const auto saved_themes = themes;
    whereami = make_planet(make_star())->seqno;
    view_mode = vm_spaceship;
    statuswnd = true;
    themes = {default_theme};
    themes_selected_idx = 0;
    auto& io = ImGui::GetIO();
    ImGui::NewFrame();
    draw_status_window(io);
    ImGui::EndFrame();

    ImGui::NewFrame();
    ImGui::Begin("Status (S)");
    ImGui::OpenPopupEx(ImHashStr("##ComboPopup", 0, ImGui::GetID("##cbovm")));
    ImGui::End();
    ImGui::LogToBuffer();
    draw_status_window(io);
    const std::string status_text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::EndFrame();
    themes = saved_themes;
    std::tie(whereami, view_mode, statuswnd, themes_selected_idx) = status_state;

    std::string picker_text = "spaceship ";
    for (size_t i = 0; i < std::size(labels); ++i)
    {
        const auto* label = labels[i];
        if (i == vm_spaceship || i == vm_horizon)
            EXPECT_NE(parent_menu_text.find(label), std::string::npos) << label;
        else
            EXPECT_EQ(parent_menu_text.find(label), std::string::npos) << label;
        EXPECT_NE(menu_text.find(label), std::string::npos) << label << '\n' << menu_text;
        picker_text += label;
        picker_text += '\n';
    }
    const auto words = [](const std::string& text)
    {
        std::istringstream input(text);
        std::string result, word;
        while (input >> word)
        {
            if (word != "{" && word != "}") result += word + " ";
        }
        return result;
    };
    EXPECT_NE(words(status_text).find(words(picker_text)), std::string::npos) << status_text;
}

TEST_F(KeyboardShortcutEvents, ImperialUnitsShortcutRequiresAllThreeModifiers)
{
    const bool saved = use_imperial_units;
    use_imperial_units = false;
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiMod_Shift, true);
    press(ImGuiKey_M);
    EXPECT_FALSE(use_imperial_units);

    io.AddKeyEvent(ImGuiMod_Alt, true);
    io.AddKeyEvent(ImGuiKey_M, true);
    frame(true);
    EXPECT_TRUE(use_imperial_units);
    for (int i = 0; i < 30; ++i) frame(true);
    EXPECT_TRUE(use_imperial_units);
    io.AddKeyEvent(ImGuiKey_M, false);
    frame(true);
    press(ImGuiKey_M);
    EXPECT_FALSE(use_imperial_units);
    use_imperial_units = saved;
}

TEST_F(KeyboardShortcutEvents, SnapshotShortcutsRequireTheirExactModifiers)
{
    const auto saved = std::make_tuple(take_snapshot, snapshot_without_interface);
    take_snapshot = false;
    snapshot_without_interface = false;

    press(ImGuiKey_F12, true);
    EXPECT_FALSE(take_snapshot);
    press(ImGuiKey_F12, true, true);
    EXPECT_FALSE(take_snapshot);

    press(ImGuiKey_F12, false, true);
    EXPECT_TRUE(take_snapshot);
    EXPECT_TRUE(snapshot_without_interface);

    take_snapshot = false;
    press(ImGuiKey_F12);
    EXPECT_TRUE(take_snapshot);
    EXPECT_FALSE(snapshot_without_interface);

    std::tie(take_snapshot, snapshot_without_interface) = saved;
}

TEST_F(KeyboardShortcutEvents, SceneShortcutsOpenTheirFileDialogs)
{
    make_star();
    make_star("Second star");
    const auto prior_flags = std::make_tuple(fdlg_shown, shortnames, local_tmstep, viewchanged);
    auto* picker = ImGuiFileDialog::Instance();
    fdlg_shown = false;

    press(ImGuiKey_S, true);
    press(ImGuiKey_O, true);
    EXPECT_FALSE(picker->IsOpened());

    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Alt, true);
    press(ImGuiKey_S, true, true);
    press(ImGuiKey_O, true, true);
    io.AddKeyEvent(ImGuiMod_Alt, false);
    EXPECT_FALSE(picker->IsOpened());

    press(ImGuiKey_S, true, true);
    EXPECT_TRUE(fdlg_shown);
    EXPECT_TRUE(picker->IsOpened("SaveScene"));
    press(ImGuiKey_O, true, true);
    EXPECT_TRUE(picker->IsOpened("SaveScene"));
    picker->Close();
    fdlg_shown = false;

    press(ImGuiKey_O, true, true);
    EXPECT_TRUE(fdlg_shown);
    EXPECT_TRUE(picker->IsOpened("OpenScene"));
    picker->Close();
    std::tie(fdlg_shown, shortnames, local_tmstep, viewchanged) = prior_flags;
}

TEST_F(KeyboardShortcutEvents, SceneActionsUseTheControlCommandHandler)
{
    const bool prior_dialog = fdlg_shown;
    auto* picker = ImGuiFileDialog::Instance();
    fdlg_shown = false;

    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Super, true);
    press(ImGuiKey_O, true, true);
    io.AddKeyEvent(ImGuiMod_Super, false);
    EXPECT_FALSE(picker->IsOpened());

    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(ImGuiKey_S, true);
    frame(true);
    EXPECT_TRUE(picker->IsOpened("SaveScene"));
    picker->Close();
    fdlg_shown = false;
    for (int i = 0; i < 60; ++i) frame(true);
    EXPECT_FALSE(picker->IsOpened());
    io.AddKeyEvent(ImGuiKey_S, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame(false);

    process_key_cmd_ctrl_char('S');
    EXPECT_TRUE(picker->IsOpened("SaveScene"));
    picker->Close();
    fdlg_shown = false;

    process_key_cmd_ctrl_char('O');
    EXPECT_TRUE(picker->IsOpened("OpenScene"));
    picker->Close();
    fdlg_shown = prior_dialog;
}

TEST_F(KeyboardShortcutEvents, ModifiedFunctionKeysLeaveUnmodifiedCommandsIdle)
{
    const auto saved = std::make_tuple(show_tentative_exoplanets, local_tmstep);
    press(ImGuiKey_F8, true);
    press(ImGuiKey_F8, false, true);
    press(ImGuiKey_F10, true);
    press(ImGuiKey_F10, false, true);
    EXPECT_EQ(std::tie(show_tentative_exoplanets, local_tmstep), saved);

    press(ImGuiKey_F10);
    EXPECT_NE(local_tmstep, std::get<1>(saved));
    std::tie(show_tentative_exoplanets, local_tmstep) = saved;
}

class LoadedUniverseDialogEvents : public KeyboardShortcutEvents
{
    static constexpr auto state = []()
    {
        return std::tie(mouse_over_menu, menu_clicked, is_mouse_over_window, whereami, editidx, view_mode,
            here, objedtwnd, viewchanged, zoom, global_brightness, viewer_locale, mycenobj, vplane_mode,
            azimuth, altitude, azimuth_correction, npaz, randomize_txgen, show_taucalc);
    };
    const std::tuple<bool, bool, bool, int, int, ViewMode, CelestialLocation, bool, bool, double, double,
        std::string, CelestialObject*, ViewerPlaneMode, double, double, double, double, bool, bool> prior = state();

protected:
    void TearDown() override
    {
        if (loaded_universe_objects_dialog_open()) toggle_loaded_universe_objects_dialog();
        state() = prior;
        KeyboardShortcutEvents::TearDown();
    }
};

TEST_F(LoadedUniverseDialogEvents, TogglesAndListsOnlyLiveAddedOrEditedObjects)
{
    constexpr const char* title = "Objects in Loaded Universes";
    auto* added = make_star("Custom star from first universe");
    added->user_added = true;
    added->source_universe = "first.univ";
    auto* edited = make_star("Edited catalog star");
    edited->user_edited = true;
    auto* added_and_edited = make_star("Custom star from second universe");
    added_and_edited->user_added = added_and_edited->user_edited = true;
    added_and_edited->source_universe = "second.univ";
    make_star("Untouched catalog star");
    auto* deleted = make_star("Deleted custom star");
    deleted->user_added = deleted->deleted = true;

    press(ImGuiKey_F4, true, true);
    EXPECT_FALSE(loaded_universe_objects_dialog_open());
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(ImGuiKey_F4, true);
    frame(true);
    ASSERT_TRUE(loaded_universe_objects_dialog_open());
    for (int i = 0; i < 60; ++i) frame(true);
    EXPECT_TRUE(loaded_universe_objects_dialog_open());
    io.AddKeyEvent(ImGuiKey_F4, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    frame(false);

    const auto draw_dialog = []()
    {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        draw_loaded_universe_objects_dialog();
        const std::string contents = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::EndFrame();
        return contents;
    };
    draw_dialog();
    const auto contents = draw_dialog();
    for (const auto* label : {"Custom star from first universe", "Edited catalog star", "Select", "Track", "Go", "Edit"})
        EXPECT_NE(contents.find(label), std::string::npos) << contents;
    const std::string second_name = "Custom star from second universe";
    const auto second = contents.find(second_name);
    ASSERT_NE(second, std::string::npos) << contents;
    EXPECT_EQ(contents.find(second_name, second + second_name.size()), std::string::npos);
    EXPECT_EQ(contents.find("Untouched catalog star"), std::string::npos);
    EXPECT_EQ(contents.find("Deleted custom star"), std::string::npos);

    added->deleted = true;
    edited->user_edited = false;
    added_and_edited->deleted = true;
    EXPECT_NE(draw_dialog().find("No added or edited objects."), std::string::npos);

    press(ImGuiKey_F4, false, true);
    EXPECT_FALSE(loaded_universe_objects_dialog_open());
    press(ImGuiKey_F4, false, true);
    ASSERT_TRUE(loaded_universe_objects_dialog_open());
    draw_dialog();
    const auto* dialog = ImGui::FindWindowByName(title);
    ASSERT_NE(dialog, nullptr);
    EXPECT_EQ(dialog->Flags & ImGuiWindowFlags_NoMove, 0);
    const auto start = dialog->Pos;
    io.AddMousePosEvent(start.x + 90, start.y + dialog->TitleBarHeight * 0.5f);
    draw_dialog();
    io.AddMouseButtonEvent(0, true);
    draw_dialog();
    io.AddMousePosEvent(start.x + 140, start.y + 40);
    draw_dialog();
    io.AddMouseButtonEvent(0, false);
    draw_dialog();
    EXPECT_GT(dialog->Pos.x, start.x);

    io.AddMousePosEvent(dialog->Pos.x + dialog->Size.x - ImGui::GetStyle().FramePadding.x - ImGui::GetFontSize() * 0.5f,
        dialog->Pos.y + dialog->TitleBarHeight * 0.5f);
    draw_dialog();
    io.AddMouseButtonEvent(0, true);
    draw_dialog();
    io.AddMouseButtonEvent(0, false);
    draw_dialog();
    EXPECT_FALSE(loaded_universe_objects_dialog_open());
}

TEST_F(LoadedUniverseDialogEvents, FileMenuOpensDialogAndButtonsActOnItsHighlightedObject)
{
    auto* host = make_star("Catalog host");
    host->location.local_position = Point(1e11, 1e11, 1e11);
    auto* planet = make_planet(host, "Custom world");
    planet->location.local_position = Point(1e10, 1e10, 1e10);
    planet->user_added = true;
    selected = host->seqno;
    whereami = editidx = -1;
    objedtwnd = false;
    view_mode = vm_spaceship;
    vplane_mode = vplane_ICRF;

    const auto draw = []()
    {
        ImGui::NewFrame();
        show_menu();
        draw_loaded_universe_objects_dialog();
        ImGui::EndFrame();
    };
    auto& io = ImGui::GetIO();
    const auto click = [&](ImVec2 position)
    {
        io.AddMousePosEvent(position.x, position.y);
        draw();
        io.AddMouseButtonEvent(0, true);
        draw();
        io.AddMouseButtonEvent(0, false);
        draw();
    };

    ImGui::NewFrame();
    if (ImGui::BeginMainMenuBar())
    {
        ImGui::OpenPopup("File");
        ImGui::EndMainMenuBar();
    }
    show_menu();
    ImGui::EndFrame();
    draw();
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    const auto* menu = popups.empty() ? nullptr : popups.back().Window;
    ASSERT_NE(menu, nullptr);
    const auto& style = ImGui::GetStyle();
    click(ImVec2(menu->Pos.x + 25, menu->Pos.y + style.WindowPadding.y
        + 8 * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetTextLineHeight() / 2));
    ASSERT_TRUE(loaded_universe_objects_dialog_open());
    draw();

    const auto* dialog = ImGui::FindWindowByName("Objects in Loaded Universes");
    ASSERT_NE(dialog, nullptr);
    ASSERT_EQ(dialog->DC.ChildWindows.Size, 1);
    auto* list = dialog->DC.ChildWindows.front();
    const auto* table = ImGui::TableFindByID(list->GetID("##loaded_universe_columns"));
    ASSERT_NE(table, nullptr);
    click(ImVec2(table->OuterRect.Min.x + 25,
        table->OuterRect.Min.y + table->InstanceDataFirst.LastTopHeadersRowHeight
            + style.CellPadding.y + ImGui::GetTextLineHeight() / 2));
    EXPECT_EQ(selected, host->seqno);

    float x = dialog->WorkRect.Min.x;
    const float y = dialog->DC.CursorPos.y - style.ItemSpacing.y - ImGui::GetFrameHeight() / 2;
    for (const char* label : {"Select", "Track", "Go", "Edit"})
    {
        const float width = ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x;
        click(ImVec2(x + width / 2, y));
        switch (label[0])
        {
            case 'S': EXPECT_EQ(selected, planet->seqno); break;
            case 'T': EXPECT_EQ(trackidx, planet->seqno); break;
            case 'G': EXPECT_EQ(whereami, planet->seqno); break;
            case 'E': EXPECT_TRUE(objedtwnd); EXPECT_EQ(editidx, planet->seqno); break;
        }
        x += width + style.ItemSpacing.x;
    }
}

TEST_F(LoadedUniverseDialogEvents, ScrollingKeepsTheHeadersVisibleAndShowsObjectTypes)
{
    auto* host = make_star("Custom primary");
    host->user_added = true;
    for (int row = 0; row < 90; ++row)
    {
        const auto name = "World " + std::to_string(100 + row);
        make_planet(host, name.c_str())->user_added = true;
    }
    toggle_loaded_universe_objects_dialog();
    const auto draw_dialog = []()
    {
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        draw_loaded_universe_objects_dialog();
        const std::string contents = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::EndFrame();
        return contents;
    };
    draw_dialog();
    const auto initial = draw_dialog();
    EXPECT_NE(initial.find("Custom primary"), std::string::npos);
    EXPECT_NE(initial.find("star"), std::string::npos);
    const auto* dialog = ImGui::FindWindowByName("Objects in Loaded Universes");
    ASSERT_NE(dialog, nullptr);
    ASSERT_EQ(dialog->DC.ChildWindows.Size, 1);
    auto* list = dialog->DC.ChildWindows.front();
    const auto* table = ImGui::TableFindByID(list->GetID("##loaded_universe_columns"));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(table->InnerWindow, list);
    ASSERT_GT(table->InnerWindow->ScrollMax.y, 0);
    ImGui::SetScrollY(table->InnerWindow, table->InnerWindow->ScrollMax.y);
    const auto scrolled = draw_dialog();
    EXPECT_GT(table->InnerWindow->Scroll.y, 0);
    EXPECT_EQ(table->FreezeRowsCount, 1);
    for (const auto* label : {"Object", "Type", "Orbits", "World 189", "planet"})
        EXPECT_NE(scrolled.find(label), std::string::npos) << scrolled;
}

TEST_F(KeyboardShortcutEvents, ViewMenuShowsImperialUnitsBelowTheThemeControls)
{
    const auto prior_flags = std::make_tuple(use_imperial_units, mouse_over_menu, menu_clicked);
    use_imperial_units = false;
    ImGui::NewFrame();
    if (ImGui::BeginMainMenuBar())
    {
        ImGui::OpenPopup("View");
        ImGui::EndMainMenuBar();
    }
    show_menu();
    ImGui::EndFrame();

    ImGui::NewFrame();
    ImGui::LogToBuffer();
    show_menu();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    const auto theme = text.find("Next Theme"), units = text.find("Imperial Units");
    EXPECT_NE(theme, std::string::npos) << text;
    EXPECT_NE(units, std::string::npos) << text;
    EXPECT_LT(theme, units);
    for (const char* part : {"Ctrl", "Alt", "Shift", "+M"})
        EXPECT_NE(text.find(part, units), std::string::npos) << text;
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    const ImGuiWindow* popup = popups.empty() ? nullptr : popups.back().Window;
    EXPECT_NE(popup, nullptr);
    ImGui::EndFrame();
    if (popup)
    {
        auto& io = ImGui::GetIO();
        const float item_y = popup->Pos.y + popup->Size.y - ImGui::GetStyle().WindowPadding.y - ImGui::GetFontSize() / 2;
        io.AddMousePosEvent(popup->Pos.x + 25, item_y);
        io.AddMouseButtonEvent(0, true);
        ImGui::NewFrame();
        show_menu();
        ImGui::EndFrame();
        io.AddMouseButtonEvent(0, false);
        ImGui::NewFrame();
        show_menu();
        EXPECT_TRUE(menu_clicked);
        EXPECT_TRUE(use_imperial_units);
        ImGui::EndFrame();
    }
    std::tie(use_imperial_units, mouse_over_menu, menu_clicked) = prior_flags;
}

TEST_F(KeyboardShortcutEvents, WalkingFollowsChangesInGradeWithGravityDefiningUp)
{
    class RampMap : public Map
    {
        public:
        static unsigned long columns() { return 3600; }

        RampMap()
        {
            image_width = columns();
            image_height = 2;
            allocated = image_width * image_height;
            lon_scale = image_width / (2 * _pi);
            lat_scale = image_height / _pi;
            red_data = new unsigned char[allocated]{};
            green_data = new unsigned char[allocated]{};
            blue_data = new unsigned char[allocated]{};
            bump_data = new double[allocated]{};
            for (unsigned long row = 0; row < image_height; ++row)
            {
                const double heights[]{0, 5, 10, 15, 15, 15, 10, 5, 0};
                std::copy(std::begin(heights), std::end(heights),
                    bump_data + row * image_width + image_width / 2);
            }
            touch_gen();
        }
    };

    auto state = std::tie(view_mode, whereami, trackidx, viewer_lat, viewer_lon, frame_dur, azimuth,
        altitude, here, azimuth_correction, npaz, save_viewer_latlon, viewchanged, editing);
    const auto saved = std::apply([](auto&... values) { return std::make_tuple(values...); }, state);
    auto* world = make_planet(make_star());
    const double cell = 2 * _pi / RampMap::columns();
    world->volumetric_mean_radius = 10 / cell;
    world->sidereal_rotational_period = 86400;
    auto* ramp = new RampMap();
    view_mode = vm_horizon;
    whereami = world->seqno;
    trackidx = -1;
    viewer_lat = 0;
    viewer_lon = -cell;
    frame_dur = .25;
    azimuth = half_pi;
    constexpr double initial_altitude = .1;
    altitude = initial_altitude;

    // An ordinary frame covers one metre, even with no surface map.
    press(ImGuiKey_End);
    EXPECT_NEAR(viewer_lon, -.9 * cell, 1e-12);
    EXPECT_DOUBLE_EQ(altitude, initial_altitude);
    viewer_lon = -cell;
    world->surf_map = ramp;

    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_LeftShift, true);
    io.AddKeyEvent(ImGuiKey_End, true);
    frame(true);
    EXPECT_NEAR(viewer_lon, 0, 1e-12);
    EXPECT_GT(altitude, initial_altitude);
    frame(true);
    EXPECT_NEAR(viewer_lon, cell, 1e-12);
    const double uphill_altitude = altitude;
    EXPECT_NEAR(uphill_altitude, initial_altitude + atan(.5), .002);
    set_viewer_location_and_plane();
    const Point radial = here.local_position - world->location.local_position;
    const Point up = to_viewer_plane(radial * (1 / radial.magnitude()));
    EXPECT_NEAR(up.x, 0, 1e-10);
    EXPECT_NEAR(up.y, 1, 1e-10);
    EXPECT_NEAR(up.z, 0, 1e-10);
    frame(true);
    EXPECT_NEAR(altitude, uphill_altitude, .002);
    frame(true);
    EXPECT_LT(altitude, uphill_altitude);
    io.AddKeyEvent(ImGuiKey_End, false);
    frame(true);
    const double crest_altitude = altitude;
    frame(true);
    EXPECT_DOUBLE_EQ(altitude, crest_altitude);

    press(ImGuiKey_Home);
    EXPECT_NEAR(viewer_lon, 2 * cell, 1e-12);
    EXPECT_GT(altitude, crest_altitude);
    io.AddKeyEvent(ImGuiKey_LeftShift, false);
    frame(true);

    azimuth = 0;
    altitude = initial_altitude;
    press(ImGuiKey_End);
    EXPECT_NEAR(viewer_lat, .1 * cell, 1e-12);
    EXPECT_NEAR(altitude, initial_altitude, 1e-10);

    viewer_lat = 0;
    viewer_lon = 4 * cell;
    azimuth = half_pi;
    io.AddKeyEvent(ImGuiKey_LeftShift, true);
    io.AddKeyEvent(ImGuiKey_End, true);
    for (int i = 0; i < 3; ++i) frame(true);
    EXPECT_NEAR(viewer_lon, 7 * cell, 1e-12);
    EXPECT_NEAR(altitude, initial_altitude - atan(.5), .002);
    for (int i = 0; i < 2; ++i) frame(true);
    EXPECT_NEAR(viewer_lon, 9 * cell, 1e-12);
    EXPECT_NEAR(altitude, initial_altitude, 1e-10);
    state = saved;
}

TEST_F(KeyboardShortcutEvents, WalkingOverSubmergedRidgePreservesPitch)
{
    class RidgeMap : public Map
    {
        public:
        RidgeMap()
        {
            image_width = 3600;
            image_height = 2;
            allocated = image_width * image_height;
            lon_scale = image_width / (2 * _pi);
            lat_scale = image_height / _pi;
            red_data = new unsigned char[allocated]{};
            green_data = new unsigned char[allocated]{};
            blue_data = new unsigned char[allocated]{};
            bump_data = new double[allocated];
            std::fill_n(bump_data, allocated, -20.0);
            for (unsigned long row = 0; row < image_height; ++row)
                bump_data[row * image_width + image_width / 2 + 1] = -10;
            touch_gen();
        }
    };

    auto state = std::tie(view_mode, whereami, trackidx, viewer_lat, viewer_lon, frame_dur, azimuth,
        altitude, save_viewer_latlon, viewchanged, editing);
    const auto saved = std::apply([](auto&... values) { return std::make_tuple(values...); }, state);
    auto* world = make_planet(make_star());
    const double cell = 2 * _pi / 3600;
    world->volumetric_mean_radius = 10 / cell;
    world->type = waterworld;
    world->has_water = 1;
    world->surf_map = new RidgeMap();
    view_mode = vm_horizon;
    whereami = world->seqno;
    trackidx = -1;
    viewer_lat = 0;
    viewer_lon = -cell;
    frame_dur = .25;
    azimuth = half_pi;
    altitude = .1;
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_LeftShift, true);
    for (int i = 0; i < 4; ++i)
    {
        press(ImGuiKey_End);
        EXPECT_NEAR(viewer_lon, i * cell, 1e-12);
        EXPECT_DOUBLE_EQ(altitude, .1);
    }
    io.AddKeyEvent(ImGuiKey_LeftShift, false);
    frame(true);
    state = saved;
}

TEST_F(KeyboardShortcutEvents, BracketsExclusivelyToggleRiseAndSetAlerts)
{
    auto* tracked = make_star("Tracked object");
    auto* target = make_star("Selected object");
    selected = target->seqno;
    trackidx = tracked->seqno;
    target->has_prev_horizon_alt = true;
    type('[');
    EXPECT_TRUE(target->alert_rise);
    EXPECT_FALSE(target->alert_set);
    EXPECT_FALSE(target->has_prev_horizon_alt);
    target->has_prev_horizon_alt = true;
    type(']');
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    EXPECT_FALSE(target->has_prev_horizon_alt);
    EXPECT_FALSE(tracked->alert_rise);
    EXPECT_FALSE(tracked->alert_set);

    const bool show_tentative = show_tentative_exoplanets;
    press(ImGuiKey_F8);
    EXPECT_NE(show_tentative_exoplanets, show_tentative);
    show_tentative_exoplanets = show_tentative;
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    press(ImGuiKey_F9);
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    press(ImGuiKey_F11, false, true);
    EXPECT_EQ(show_tentative_exoplanets, show_tentative);
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    press(ImGuiKey_R, true);
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    press(ImGuiKey_R, true, true);
    EXPECT_TRUE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);

    type('[');
    EXPECT_FALSE(target->alert_rise);
    EXPECT_TRUE(target->alert_set);
    type(']');
    EXPECT_FALSE(target->alert_set);
    selected = -1;
    type('[');
    type(']');
    EXPECT_TRUE(tracked->alert_rise);
    EXPECT_TRUE(tracked->alert_set);
    EXPECT_FALSE(target->alert_rise);
    EXPECT_FALSE(target->alert_set);
}

TEST_F(KeyboardShortcutEvents, PressingDeleteWhileEditingTextPreservesTheSelectedPlanet)
{
    auto* planet = make_planet(make_star(), "Editable target");
    planet->user_added = true;
    selected = planet->seqno;
    const bool prior_editing = editing;
    char buffer[32] = "0123";
    auto& io = ImGui::GetIO();
    for (int i = 0; i < 4; ++i)
    {
        if (i == 2) io.AddKeyEvent(ImGuiKey_Delete, true);
        if (i == 3) io.AddKeyEvent(ImGuiKey_Delete, false);
        ImGui::NewFrame();
        ImGui::Begin("Editor");
        if (i == 0) ImGui::SetKeyboardFocusHere();
        ImGui::InputText("Name", buffer, sizeof(buffer));
        ImGui::End();
        if (i == 2) EXPECT_TRUE(keyboard_edit_field_active());
        process_keyboard_commands(io);
        ImGui::EndFrame();
    }
    EXPECT_FALSE(planet->deleted);
    EXPECT_EQ(selected, planet->seqno);
    editing = prior_editing;
}

TEST_F(KeyboardShortcutEvents, CloudAndConstellationBindingsRespectCaseAndModifiers)
{
    make_star();
    make_star("Second star");
    const bool prior_constellations = show_consln;
    const bool prior_clouds = show_clouds;
    const bool prior_changed = viewchanged;
    const bool prior_labels = show_labels;
    const auto prior_label_type = cbolbls_selected_idx;
    show_consln = show_clouds = show_labels = false;

    type('c');
    EXPECT_TRUE(show_consln);
    EXPECT_FALSE(show_clouds);
    EXPECT_FALSE(show_labels);

    press(ImGuiKey_C, true);
    EXPECT_TRUE(show_clouds);
    EXPECT_TRUE(show_consln);
    EXPECT_FALSE(show_labels);

    type('C');
    EXPECT_TRUE(show_labels);
    EXPECT_EQ(cbolbls_selected_idx, lbltype_sunlike);
    EXPECT_TRUE(show_consln);
    EXPECT_TRUE(show_clouds);

    show_consln = prior_constellations;
    show_clouds = prior_clouds;
    show_labels = prior_labels;
    cbolbls_selected_idx = prior_label_type;
    viewchanged = prior_changed;
}

TEST_F(KeyboardShortcutEvents, FunctionKeysOpenTheMenuAndToggleTheirOwnSettings)
{
    const bool prior_menu = menu;
    const bool prior_favorites = show_favestars;
    const bool prior_timestep = local_tmstep;
    menu = show_favestars = local_tmstep = false;

    press(ImGuiKey_F1);
    EXPECT_TRUE(menu);
    EXPECT_FALSE(show_favestars);
    EXPECT_FALSE(local_tmstep);

    press(ImGuiKey_F7);
    EXPECT_TRUE(menu);
    EXPECT_TRUE(show_favestars);
    EXPECT_FALSE(local_tmstep);

    press(ImGuiKey_F10);
    EXPECT_TRUE(menu);
    EXPECT_TRUE(show_favestars);
    EXPECT_TRUE(local_tmstep);

    press(ImGuiKey_F1);
    EXPECT_FALSE(menu);
    EXPECT_TRUE(show_favestars);
    EXPECT_TRUE(local_tmstep);

    menu = prior_menu;
    show_favestars = prior_favorites;
    local_tmstep = prior_timestep;
}

class KeyboardWarpEvents : public KeyboardShortcutEvents
{
protected:
    const ViewMode prior_mode = view_mode;
    const ViewerPlaneMode prior_plane = vplane_mode;
    const CelestialLocation prior_location = here;
    const Point prior_velocity = velocity;
    const int prior_observer = whereami;
    const int prior_departure = took_off_from;
    const int prior_countdown = tookoff_countdown;
    const double prior_azimuth = azimuth;
    const double prior_altitude = altitude;
    const double prior_azimuth_correction = azimuth_correction;
    const double prior_north = npaz;
    const double prior_spin = spin;
    const std::string prior_locale = viewer_locale;
    const bool prior_inversion = satview_upsidedown;
    const bool prior_changed = viewchanged;

    void SetUp() override
    {
        KeyboardShortcutEvents::SetUp();
        vplane_mode = vplane_local;
        azimuth = altitude = azimuth_correction = 0;
        velocity = Point();
    }

    void TearDown() override
    {
        view_mode = prior_mode;
        vplane_mode = prior_plane;
        here = prior_location;
        velocity = prior_velocity;
        whereami = prior_observer;
        took_off_from = prior_departure;
        tookoff_countdown = prior_countdown;
        azimuth = prior_azimuth;
        altitude = prior_altitude;
        azimuth_correction = prior_azimuth_correction;
        npaz = prior_north;
        spin = prior_spin;
        viewer_locale = prior_locale;
        satview_upsidedown = prior_inversion;
        viewchanged = prior_changed;
        KeyboardShortcutEvents::TearDown();
    }
};

TEST_F(KeyboardWarpEvents, WarpEntersSpaceshipAndDetachesFromTheCurrentObject)
{
    auto* world = make_planet(make_star());
    for (const auto mode : {vm_spaceship, vm_horizon, vm_sunclock, vm_skymap,
                            vm_system, vm_bumpmap, vm_thermal, vm_model})
    {
        SCOPED_TRACE(mode);
        view_mode = mode;
        whereami = world->seqno;
        velocity = Point(0, 0, 10);

        type('w');

        EXPECT_EQ(view_mode, vm_spaceship);
        EXPECT_EQ(whereami, -1);
        EXPECT_EQ(took_off_from, world->seqno);
        EXPECT_GT(velocity.magnitude() * target_frame_rate, speed_of_light);
        EXPECT_DOUBLE_EQ(velocity.z, velocity.magnitude());
    }
}

TEST_F(KeyboardWarpEvents, WarpFromModelStartsAtTheFocus)
{
    make_star();
    auto* focus = make_star("Model focus");
    focus->location.system_center = Point(1000, 2000, 3000);
    focus->location.local_position = Point(100, 200, 300);
    whereami = focus->seqno;
    view_mode = vm_model;

    type('w');

    EXPECT_EQ(view_mode, vm_spaceship);
    EXPECT_EQ(whereami, -1);
    EXPECT_EQ(took_off_from, focus->seqno);
    EXPECT_DOUBLE_EQ((here.system_center - focus->location.system_center).magnitude(), 0);
    EXPECT_DOUBLE_EQ((here.local_position - focus->location.local_position).magnitude(), 0);
    EXPECT_GT(velocity.magnitude() * target_frame_rate, speed_of_light);
}

TEST_F(KeyboardWarpEvents, WarpFromSatelliteModelUsesItsFlightPositionAndPlane)
{
    auto* planet = make_planet(make_star());
    auto* satellite = new Satellite();
    ASSERT_TRUE(append_cel(satellite));
    Orbit orbit;
    orbit.center = planet;
    orbit.period = 7200;
    satellite->orbit = &orbit;
    const Point outward(3e6, 4e6, 5e6);
    satellite->location.local_position = planet->location.local_position + outward;
    whereami = satellite->seqno;
    view_mode = vm_model;
    satview_upsidedown = false;

    type('w');
    satellite->orbit = nullptr;

    EXPECT_EQ(view_mode, vm_spaceship);
    EXPECT_EQ(whereami, -1);
    EXPECT_EQ(took_off_from, satellite->seqno);
    EXPECT_DOUBLE_EQ((here.local_position - satellite->location.local_position).magnitude(), 0);
    const Point up = to_viewer_plane(outward * (1.0 / outward.magnitude()));
    EXPECT_NEAR(up.x, 0, 1e-9);
    EXPECT_NEAR(up.y, 1, 1e-9);
    EXPECT_NEAR(up.z, 0, 1e-9);
}

TEST_F(AppInteractionEvents, ShallowLaunchClearsTheSurfaceWithAndAgainstRotationAndOrbit)
{
    auto* sun = make_star("Sun");
    sun->distance = 0;
    sun->cenobj = sun;
    auto* world = make_planet(sun);
    world->sidereal_rotational_period = 86164;
    world->orbit->epoch = J2000;
    world->orbit->mean_anomaly = 0;
    double magnitudes[2]{}, radii[2]{};
    set(vmag_cache, static_cast<double*>(magnitudes));
    set(angular_radius, static_cast<double*>(radii));
    set(whereami, world->seqno);
    set(mycenobj, static_cast<CelestialObject*>(sun));
    set(trackidx, -1);
    set(selected, -1);
    set(vplane_mode, vplane_local);
    set(view_mode, vm_horizon);
    set(viewer_lat, 0.0);
    set(viewer_lon, 0.0);
    set(viewer_eye_height, 1.75);
    set(altitude, 0.0);
    set(azimuth, 0.0);
    set(azimuth_correction, 0.0);
    set(npaz, 0.0);
    set(npdummy.location, CelestialLocation{});
    set(here, CelestialLocation{});
    set(velocity, Point{});
    set(took_off_from, -1);
    set(tookoff_countdown, 0);
    set(viewer_locale, std::string{});
    set(viewchanged, false);
    set(simnow, double(J2000_TIME_T));
    invalidate_frame_objects();
    // Measure the two motions independently, before takeoff, in the same inertial frame.
    compute_object_draw_coordinates();
    const Point origin = world->location.local_position;
    const Point site = here.local_position - origin;
    simnow += 1;
    compute_object_draw_coordinates();
    const Point orbit = world->location.local_position - origin;
    const Point rotation = (here.local_position - world->location.local_position) - site;
    ASSERT_GT(orbit.magnitude(), 25000);
    ASSERT_GT(rotation.magnitude(), 400);

    for (bool orbital : {false, true})
    for (double sign : {-1.0, 1.0})
    for (double pitch : {0.0, .1 * fiftyseventh, 15 * fiftyseventh, 15.01 * fiftyseventh})
    {
        SCOPED_TRACE(::testing::Message() << (orbital ? "orbit" : "rotation") << " sign " << sign << " pitch " << pitch);
        whereami = world->seqno;
        view_mode = vm_horizon;
        velocity = center;
        simnow = J2000_TIME_T;
        compute_object_draw_coordinates();
        const Point motion = (orbital ? orbit : rotation) * sign;
        const Point local = to_viewer_plane(motion);
        if (hypot(local.x, local.z) < .9 * motion.magnitude())
        {
            viewer_lon += half_pi;
            compute_object_draw_coordinates();
        }
        const Point tangent = to_viewer_plane(motion);
        azimuth = atan2(tangent.x, tangent.z) - azimuth_correction;
        altitude = pitch;
        type('+');
        ASSERT_EQ(view_mode, vm_spaceship);
        const double along = velocity.x*motion.x + velocity.y*motion.y + velocity.z*motion.z;
        ASSERT_GT(along, .9 * velocity.magnitude() * motion.magnitude());
        double prior = viewer_eye_height;
        double elapsed = 0;
        const double speed = velocity.magnitude() * target_frame_rate;
        for (int frame = 0; frame < 370; ++frame)
        {
            const double step = frame < 10 ? 1.0 / target_frame_rate : .1;
            elapsed += step;
            advance_viewer(step);
            simnow += step;
            compute_object_draw_coordinates();
            ASSERT_EQ(view_mode, vm_spaceship) << frame;
            ASSERT_EQ(whereami, -1) << frame;
            const double clearance = here.distance_to(world->location) - world->get_equatorial_radius();
            if (pitch <= 15 * fiftyseventh && prior < 63000)
            {
                ASSERT_NEAR(clearance, viewer_eye_height + elapsed * speed * sin(pitch), .05) << frame;
                auto relative = here - world->location;
                Point down = to_viewer_plane(center - Point(relative));
                down.scale(1);
                ASSERT_LT(down.distance_to(Point(0, -1, 0)), 1e-7) << frame;
                const Point local_motion = to_viewer_plane(velocity);
                ASSERT_NEAR(local_motion.y / velocity.magnitude(), sin(pitch), 1e-7) << frame;
                const double heading = azimuth + azimuth_correction;
                ASSERT_NEAR(local_motion.x / velocity.magnitude(), sin(heading) * cos(pitch), 1e-7) << frame;
                ASSERT_NEAR(local_motion.z / velocity.magnitude(), cos(heading) * cos(pitch), 1e-7) << frame;
            }
            else
            {
                ASSERT_GT(clearance, prior) << frame;
                if (pitch > 15 * fiftyseventh && frame == 20)
                {
                    const double straight = hypot(world->get_equatorial_radius() + viewer_eye_height
                        + elapsed * speed * sin(pitch), elapsed * speed * cos(pitch));
                    EXPECT_NEAR(clearance, straight - world->get_equatorial_radius(), .05);
                }
            }
            prior = clearance;
        }
        if (pitch > fiftyseventh)
        {
            EXPECT_GT(prior, 65000);
            EXPECT_EQ(took_off_from, -1);
        }
        else EXPECT_EQ(took_off_from, world->seqno);
        viewer_lon = 0;
    }
}

TEST_F(KeyboardShortcutEvents, ControlJTogglesDustWithoutChangingSatellitesOrBrightness)
{
    auto* sun = make_star("Sun");
    make_planet(sun);
    const bool before = show_debris_disks, satellites = show_sats, changed = viewchanged;
    const double brightness = global_brightness;
    press(ImGuiKey_J, true);
    EXPECT_EQ(show_debris_disks, !before);
    EXPECT_EQ(show_sats, satellites);
    EXPECT_EQ(global_brightness, brightness);
    press(ImGuiKey_J, true);
    EXPECT_EQ(show_debris_disks, before);
    show_debris_disks = before;
    viewchanged = changed;
}
