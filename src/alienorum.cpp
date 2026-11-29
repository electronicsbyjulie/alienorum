#include "catalog_lock_trace.h"
#include "snapshot_io.h"
#include "snapshot_frame.h"
#include "windowidle.h"
#include "fictionalstars_ui.h"

#define _CRT_SECURE_NO_WARNINGS
#define STB_IMAGE_IMPLEMENTATION
#include <queue>
#include <vector>
#include <chrono>
#include <thread>
#include <algorithm>
#include <filesystem>
#include <limits>
#include <fstream>
#include <unistd.h>
#include "png.h"
#include "include/stb/stb_image.h"
#include "globals.h"
#include "loaders.h"
#include "housekeeping.h"
#include "inputs.h"
#include "dialogs.h"
#include "visuals.h"
#include "sphere_impostor.h"
#include "gputex.h"
#include "horizon_ground_gpu.h"
#include "scenery_gpu.h"
#include "horizon_terrain_gpu.h"
#include "horizon_mesh_gpu.h"
#include "classes/sscimport.h"
#include "classes/exocons.h"
#include "classes/sound.h"
#include "classes/surfacephase.h"
// Learn more about ImGui here: https://github.com/ocornut/imgui/blob/master/docs/FAQ.md

using namespace alienorum;

// Replayable command-line tokens, in one ordered queue drained a token per frame by the main
// loop. Replay order must match command-line order, so that e.g. an F12 snapshot sees the state
// of everything typed before it.
struct CliCmd
{
    enum Kind { k_go, k_conswait, k_mode, k_track, k_find, k_zoom, k_alt, k_az, k_fkey, k_char, k_ctrl_char, k_import,
        k_viewprobe } kind;
    std::string s;
    int fkey = 0;
    char c = 0;
};

// Simple helper function to load an image into a OpenGL texture with common settings
bool LoadTextureFromMemory(const void* data, size_t data_size, GLuint* out_texture, int* out_width, int* out_height)
{
    // Load from file
    int image_width = 0;
    int image_height = 0;
    unsigned char* image_data = stbi_load_from_memory((const unsigned char*)data, (int)data_size, &image_width, &image_height, NULL, 4);
    if (image_data == NULL)
        return false;

    // Create a OpenGL texture identifier
    GLuint image_texture;
    glGenTextures(1, &image_texture);
    glBindTexture(GL_TEXTURE_2D, image_texture);

    // Setup filtering parameters for display
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    // Upload pixels into texture
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image_width, image_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image_data);
    stbi_image_free(image_data);

    *out_texture = image_texture;
    *out_width = image_width;
    *out_height = image_height;

    return true;
}

// Open and read a file, then forward to LoadTextureFromMemory()
bool LoadTextureFromFile(const char* file_name, GLuint* out_texture, int* out_width, int* out_height)
{
    FILE* f = fopen(file_name, "rb");
    if (f == NULL)
        return false;
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return false;
    }
    long file_size = ftell(f);
    if (file_size <= 0 || file_size > std::numeric_limits<int>::max() || fseek(f, 0, SEEK_SET) != 0)
    {
        fclose(f);
        return false;
    }
    void* file_data = IM_ALLOC(file_size);
    if (!file_data)
    {
        fclose(f);
        return false;
    }
    const size_t bytes_read = fread(file_data, 1, file_size, f);
    const bool read_ok = bytes_read == static_cast<size_t>(file_size) && !ferror(f);
    fclose(f);
    if (!read_ok)
    {
        IM_FREE(file_data);
        return false;
    }
    bool ret = LoadTextureFromMemory(file_data, file_size, out_texture, out_width, out_height);
    IM_FREE(file_data);
    return ret;
}
// End ImGui Example Code

// Capture stays on the GL thread; the worker owns only RGB pixels and its path.
bool save_snapshot_png(const std::string& filename, int width, int height)
{
    if (width <= 0 || height <= 0) return false;
    establish_project_root();
    std::vector<unsigned char> pixels(size_t(width) * height * 3);
    GLint pack_alignment;
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment);
    return alienorum::save_snapshot_pixels(filename, width, height, std::move(pixels));
}

int main (int argc, char** argv)
{
    int i, l, n;
    cels = new CelestialObject*[MAX_CELOBJS];
    vmag_cache = new double[MAX_CELOBJS];
    bloomrad_cache = new double[MAX_CELOBJS];
    angular_radius = new double[MAX_CELOBJS];
    discinstead = new bool[MAX_CELOBJS];
    memset(cels, 0, MAX_CELOBJS*sizeof(CelestialObject*));

    #ifndef _WIN32
    int _nice = nice(-5);                   // For better performance.
    std::cout << "nice: " << _nice << std::endl;
    #endif

    if (!look_for_catalogs()) return -1;
    firstrun = !file_exists(".startup-complete");

    std::time_t now = std::time(nullptr);
    struct tm *loc_time = std::localtime(&now);
    wkday = loc_time->tm_wday;

    std::vector<CliCmd> cli_cmds;
    size_t cli_cmd_pos = 0;
    bool replaying_views = false;
    auto push_str = [&](CliCmd::Kind k, const std::string& s) { CliCmd cmd; cmd.kind = k; cmd.s = s; cli_cmds.push_back(cmd); };
    auto push_fkey = [&](int n) { CliCmd cmd; cmd.kind = CliCmd::k_fkey; cmd.fkey = n; cli_cmds.push_back(cmd); };
    auto push_char = [&](char c) { CliCmd cmd; cmd.kind = CliCmd::k_char; cmd.c = c; cli_cmds.push_back(cmd); };
    auto push_ctrl_char = [&](char c) { CliCmd cmd; cmd.kind = CliCmd::k_ctrl_char; cmd.c = c; cli_cmds.push_back(cmd); };

    auto next_arg = [&](const char* opt) -> const char*
    {
        if (l+1 >= argc)
        {
            std::cerr << "Option '" << opt << "' takes a value, and none was given." << std::endl;
            return nullptr;
        }
        return argv[++l];
    };

    bool argsfs = false;
    bool nlo = (loc_time->tm_mon == 3 && loc_time->tm_mday == 1);

    memset(lookfor, 0, name_max_len);
    memset(edit_name, 0, name_max_len);
    memset(looksat, 0, name_max_len);
    memset(lookast, 0, name_max_len);
    memset(lookcomet, 0, name_max_len);
    memset(lookloc, 0, name_max_len);

    for (l=1; l<argc; l++)
    {
        n = strlen(argv[l]);
        if (n == 1)
        {
            push_char(argv[l][0]);
            continue;
        }

        else if (n == 2 && argv[l][0] == '^')
        {
            push_ctrl_char(argv[l][1]);
        }

        else if (!strcmp(argv[l], "load"))
        {
            if (const char* a = next_arg("load")) load_univ = a;
        }
        else if (!strcmp(argv[l], "find"))
        {
            if (const char* a = next_arg("find")) push_str(CliCmd::k_find, a);
        }
        else if (!strcmp(argv[l], "import"))
        {
            if (const char* a = next_arg("import")) push_str(CliCmd::k_import, a);
        }
        else if (!strcmp(argv[l], "track"))
        {
            if (const char* a = next_arg("track")) push_str(CliCmd::k_track, a);
        }
        else if (!strcmp(argv[l], "go"))
        {
            if (const char* a = next_arg(argv[l])) push_str(CliCmd::k_go, a);
        }
        else if (!strcmp(argv[l], "viewprobe"))
        {
            if (const char* a = next_arg(argv[l]))
            {
                push_str(CliCmd::k_viewprobe, a);
                replaying_views = true;
            }
        }
        else if (!strcmp(argv[l], "cwait"))
        {
            push_str(CliCmd::k_conswait, "");
        }
        else if (!strcmp(argv[l], "alt"))
        {
            if (const char* a = next_arg(argv[l])) push_str(CliCmd::k_alt, a);
        }
        else if (!strcmp(argv[l], "az"))
        {
            if (const char* a = next_arg(argv[l])) push_str(CliCmd::k_az, a);
        }
        else if (!strcmp(argv[l], "zoom"))
        {
            if (const char* a = next_arg(argv[l])) push_str(CliCmd::k_zoom, a);
        }
        else if (!strcmp(argv[l], "devdial") || !strcmp(argv[l], "dd"))
        {
            show_dev_dial = true;
        }
        else if (!strcmp(argv[l], "nlo") || !strcmp(argv[l], "\x75\x66\x6f"))
        {
            nlo = true;
        }
        else if (!strcmp(argv[l], "dds"))
        {
            if (const char* a = next_arg(argv[l])) dev_dial_step = atof(a);
        }
        else if (!strcmp(argv[l], "fs") || !strcmp(argv[l], "fullscreen"))
        {
            argsfs = true;
        }
        else if (!strcmp(argv[l], "jd") || !strcmp(argv[l], "JD"))
        {
            if (const char* a = next_arg(argv[l])) setjd = a;
        }
        else if (argv[l][0] == 'J' && argv[l][1] == 'D' && argv[l][2] >= '0' && argv[l][2] <= '9')
        {
            setjd = &argv[l][2];
        }
        else if (!strcmp(argv[l], "hz") || !strcmp(argv[l], "horizon") || !strcmp(argv[l], "planetfall"))
        {
            push_str(CliCmd::k_mode, "hz");
        }
        else if (!strcmp(argv[l], "sun") || !strcmp(argv[l], "sunclock"))
        {
            push_str(CliCmd::k_mode, "sun");
        }
        else if (!strcmp(argv[l], "lblmag"))
        {
            if (const char* a = next_arg(argv[l])) appmagn_lblcut = atof(a);
        }
        else if (!strcmp(argv[l], "theme"))
        {
            if (const char* a = next_arg(argv[l])) global_style.load(std::string(a));
        }
        else if (!strcmp(argv[l], "noexo"))
        {
            noexo = true;
        }
        else if (!strcmp(argv[l], "nosats") || !strcmp(argv[l], "nosat"))
        {
            nosats = true;
        }
        else if (!strcmp(argv[l], "orbfails"))
        {
            showfails = true;
        }
        else if (!strcmp(argv[l], "F1")) push_fkey(1);
        else if (!strcmp(argv[l], "F2")) push_fkey(2);
        else if (!strcmp(argv[l], "F3")) push_fkey(3);
        else if (!strcmp(argv[l], "F4")) push_fkey(4);
        else if (!strcmp(argv[l], "F5")) push_fkey(5);
        else if (!strcmp(argv[l], "F6")) push_fkey(6);
        else if (!strcmp(argv[l], "F7")) push_fkey(7);
        else if (!strcmp(argv[l], "F8")) push_fkey(8);
        else if (!strcmp(argv[l], "F9")) push_fkey(9);
        else if (!strcmp(argv[l], "F10")) push_fkey(10);
        else if (!strcmp(argv[l], "F11")) push_fkey(11);
        else if (!strcmp(argv[l], "F12")) push_fkey(12);
        else if (!strcmp(argv[l], "keyprobe"))
        {
            keyprobe = true;
        }
        else if (!strcmp(argv[l], "\x44\x61\x6c\x69")) dittrsa = true;
        else if (!strcmp(argv[l], "magtest")) magnitude_test = true;
        else if (!strcmp(argv[l], "sizeof"))
        {
            std::cout << "Size of CelestialObject: " << sizeof(CelestialObject) << std::endl;
            std::cout << "Size of Galaxy: " << sizeof(Galaxy) << std::endl;
            std::cout << "Size of Star: " << sizeof(Star) << std::endl;
            std::cout << "Size of Planet: " << sizeof(Planet) << std::endl;
            std::cout << "Size of Moon: " << sizeof(Moon) << std::endl;
            std::cout << "Size of Orbit: " << sizeof(Orbit) << std::endl;
            std::cout << "Size of Point: " << sizeof(Point) << std::endl;
            std::cout << "Size of CelestialLocation: " << sizeof(CelestialLocation) << std::endl;
        }
    }

    //////////////////////////////////////////////////
    // Begin ImGui-specific setup code              //
    // This section is subject to the same license  //
    // as the contents of the imgui folder.         //
    //////////////////////////////////////////////////

    // Setup SDL
#ifdef _WIN32
    ::SetProcessDPIAware();
#endif
    // SoundManager opens audio on first playback. An unavailable audio server
    // must not block window creation and catalog loading.
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER) != 0)
    {
        printf("Error: %s\n", SDL_GetError());
        return 1;
    }

    // Decide GL+GLSL versions
#if defined(IMGUI_IMPL_OPENGL_ES2)
    // GL ES 2.0 + GLSL 100 (WebGL 1.0)
    const char* glsl_version = "#version 100";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#elif defined(IMGUI_IMPL_OPENGL_ES3)
    // GL ES 3.0 + GLSL 300 es (WebGL 2.0)
    const char* glsl_version = "#version 300 es";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#elif defined(__APPLE__)
    // GL 3.2 Core + GLSL 150
    const char* glsl_version = "#version 150";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG); // Always required on Mac
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
#else
    // GL 3.0 + GLSL 130
    const char* glsl_version = "#version 130";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif

    // From 2.0.18: Enable native IME.
#ifdef SDL_HINT_IME_SHOW_UI
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
#endif

    // Create window with graphics context
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    double main_scale = 1; // ImGui_ImplSDL2_GetContentScaleForDisplay(0);
    SDL_WindowFlags window_flags = (SDL_WindowFlags)(SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (replaying_views) window_flags = (SDL_WindowFlags)(window_flags | SDL_WINDOW_HIDDEN);

    std::string wtitle = "Alienorum";
    wtitle += " | F1 menu";
    if (file_exists(default_universe_path().c_str()))
    {
        wtitle += " | F2 resume previous universe";
    }

    window = SDL_CreateWindow(wtitle.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, (int)(1280 * main_scale), (int)(800 * main_scale), window_flags);
    if (window == nullptr)
    {
        printf("Error: SDL_CreateWindow(): %s\n", SDL_GetError());
        return 1;
    }

    SDL_Surface* icon = IMG_Load("assets" _FILESLASH "icon48.png");
    if (icon)
    {
        SDL_SetWindowIcon(window, icon);
        SDL_FreeSurface(icon);
    }

    SDL_GLContext gl_context = SDL_GL_CreateContext(window);
    if (gl_context == nullptr)
    {
        printf("Error: SDL_GL_CreateContext(): %s\n", SDL_GetError());
        return 1;
    }

    SDL_GL_MakeCurrent(window, gl_context);
    SDL_GL_SetSwapInterval(1); // Enable vsync

    // Setup ImGui context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    std::filesystem::path layout_path;
    if (PERF_P095 && io.IniFilename)
    {
        layout_path = std::filesystem::absolute(std::filesystem::u8path(io.IniFilename));
        ImGui::LoadIniSettingsFromDisk(io.IniFilename);
        io.IniFilename = nullptr;
    }
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;     // Enable Keyboard Controls
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      // Enable Gamepad Controls

    // Setup ImGui style
    ImGui::StyleColorsDark();

    // Setup scaling
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(main_scale);        // Bake a fixed style scale. (until we have a solution for dynamic style scaling, changing this requires resetting Style + calling this again)
    style.FontScaleDpi = main_scale;        // Set initial font scale. (in docking branch: using io.ConfigDpiScaleFonts=true automatically overrides this for every window depending on the current monitor)

    // Setup Platform/Renderer backends
    ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL3_Init(glsl_version);

    // Load Fonts. AddFont* returns nullptr on failure; see imgui's docs/FONTS.md.
    global_font = io.Fonts->AddFontFromFileTTF("assets" _FILESLASH "LiberationMono" _FILESLASH "LiberationMono-Regular.ttf");
    Greek_font = io.Fonts->AddFontFromFileTTF("assets" _FILESLASH "LiberationSerif" _FILESLASH "LiberationSerif-GreekSymbol.ttf");                    // really craving a gyro right now

    IM_ASSERT(global_font != nullptr);
    IM_ASSERT(Greek_font != nullptr);
    ImGui::GetStyle().FontSizeBase = global_font_size;

    // Our state
    ImVec4 background = ImVec4(0.0f, 0.0f, 0.0f, 1.00f);
    set_gamma(global_gamma);

    std::thread t1(load_stuff);

    int splash_image_width = 0;
    int splash_image_height = 0;
    GLuint splash_image_texture = 0;
    bool ret = LoadTextureFromFile("assets" _FILESLASH "icon_full_seethru.png", &splash_image_texture, &splash_image_width, &splash_image_height);
    if(!ret)
    {
        printf("Failed to load icon texture\n");
    }

    ImVec2 splash_star_positions[MAX_SPLASH_STARS];
    double splash_star_brghtness[MAX_SPLASH_STARS];
    int screen_x = 1920, screen_y = 1080;               // The most common values.

    SDL_DisplayMode dm;
    if (SDL_GetCurrentDisplayMode(0, &dm) == 0)
    {
        screen_x = dm.w;
        screen_y = dm.h;
    }

    // std::srand(std::time(nullptr));
    for (i=0; i<MAX_SPLASH_STARS; i++)
    {
        splash_star_positions[i] = ImVec2(frand(0, screen_x), frand(0, screen_y));
        splash_star_brghtness[i] = frand(0.1, 2.9) * pow(frand(0,1), 2);
    }

    global_style.load(viewer_theme);
    apply_default_style();

    ImU32 alien_color = global_style.ecliptic_color | IM_COL32(0,0,0,192);
    #define aliend 0.0003
    #define gravity 0.00000001
    #define repulsion 0.0000000003
    float alienb = 0.003921569 * ((alien_color & 0xff0000) >> 16), alieng = 0.003921569 * ((alien_color & 0xff00) >> 8),
        alienr = 0.003921569 * ((alien_color & 0xff)),
        aliendr = frand(-aliend, aliend), aliendg = frand(-aliend, aliend), aliendb = frand(-aliend, aliend);

    ImVec2 ovni(2061, 123), nlorad(54, 29);
    double dxovni = -5.03, dyovni = -0.029;
    std::deque<ImVec2> trail;

    SDL_Surface* surface = IMG_Load("assets/blank.png");
    SDL_Cursor* empty_cursor = nullptr;
    if (surface)
    {
        // 0, 0 is the top-left of the cursor (the click point)
        empty_cursor = SDL_CreateColorCursor(surface, 0, 0);
        SDL_FreeSurface(surface);
    }
    SDL_Cursor* default_cursor = SDL_GetDefaultCursor();

    // Main loop
    viewchanged = true;
    ImVec2 PrevDispSize;
    view_mode = vm_spaceship;
    bool is_mouse_down = false, was_mouse_down = false;
    double last_click = 0;
    ImVec2 last_click_pos;
    int last_system_click_target = -1;
    bool resumed_from_minimize = false;
    const auto advance_clock = [](double elapsed)
    {
        vmfr = velocity.magnitude() * target_frame_rate;
        const double dilation = vmfr >= speed_of_light ? 1.0 : compute_time_dilation(vmfr);
        JDnow += elapsed / oneday / dilation;
        simnow = (double)(JDnow - J2000) * oneday + J2000_TIME_T;
    };
    while (!done)
    {
        if (update_universe_load())
        {
            SDL_SetCursor(default_cursor);
            SDL_Event event;
            while (SDL_PollEvent(&event))
            {
                ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT || (event.type == SDL_WINDOWEVENT
                    && event.window.event == SDL_WINDOWEVENT_CLOSE && event.window.windowID == SDL_GetWindowID(window)))
                {
                    abort_load = true;
                    done = true;
                }
            }
            if (done) break;
            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplSDL2_NewFrame();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (ImGui::Begin("Loading Universe", nullptr, ImGuiWindowFlags_AlwaysAutoResize
                | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
            {
                ImGui::TextUnformatted(universe_load_status());
                ImGui::ProgressBar(-static_cast<float>(ImGui::GetTime()), ImVec2(320, 0));
            }
            ImGui::End();
            ImGui::Render();
            glClearColor(0.03f, 0.04f, 0.08f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            SDL_GL_SwapWindow(window);
            SDL_Delay(16);
            continue;
        }
        alienorum::CatalogLock catalog_lock(catalog_mutex, alienorum::CatalogLockSite::frame);
        const bool loading_frame = !load_completed.load() || is_reloading.load() || splash;
        bool scene_drawn = false;
        auto frame_began = std::chrono::steady_clock::now();
        if (hide_mouse && (!is_mouse_over_window || dragging) && !splash
            && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
        {
            // SDL_ShowCursor(SDL_DISABLE);
            if (empty_cursor) SDL_SetCursor(empty_cursor);
        }
        else SDL_SetCursor(default_cursor);

        SDL_Event event;
        while (SDL_PollEvent(&event))
        {
            // Live input can change a replayed shortcut or move it to a different object.
            if (!replaying_views) ImGui_ImplSDL2_ProcessEvent(&event);
            if (!replaying_views && loading_frame && event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F2
                && !event.key.repeat && !(event.key.keysym.mod & (KMOD_SHIFT | KMOD_CTRL | KMOD_ALT | KMOD_GUI)))
            {
                process_key_F2();
            }
            if (event.type == SDL_QUIT ||
                (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE && event.window.windowID == SDL_GetWindowID(window)))
            {
                abort_load = true;
                done = true;
                SDL_HideWindow(window);
            }
        }
        if (done) break;
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)
        {
            catalog_lock.unlock();
            const auto suspended_at = std::chrono::steady_clock::now();
            SoundManager::get_instance().close_audio();
            // Controller auto-updates can turn SDL's event wait into a polling
            // loop. Suspend them without closing the backend's device handles.
            const char* joystick_update = SDL_GetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS);
            const std::string previous_joystick_update = joystick_update ? joystick_update : "1";
            SDL_SetHintWithPriority(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0", SDL_HINT_OVERRIDE);
            // Block on window events without holding the catalog lock. No frames,
            // orbital updates, or surface work are scheduled while minimized.
            do
            {
                if (!wait_for_window_event(window, &event))
                {
                    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Window event wait failed: %s", SDL_GetError());
                    abort_load = true;
                    done = true;
                    break;
                }
                ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT || (event.type == SDL_WINDOWEVENT
                    && event.window.event == SDL_WINDOWEVENT_CLOSE
                    && event.window.windowID == SDL_GetWindowID(window)))
                {
                    abort_load = true;
                    done = true;
                }
            }
            while (!done && (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED));
            SDL_SetHintWithPriority(SDL_HINT_AUTO_UPDATE_JOYSTICKS,
                previous_joystick_update.c_str(), SDL_HINT_OVERRIDE);
            catalog_lock.lock();
            if (!done && !loading_frame)
                advance_clock(std::chrono::duration<double>(std::chrono::steady_clock::now() - suspended_at).count());
            resumed_from_minimize = true;
            update_horizon_quality(0);
            continue;
        }
        if (!loading_frame) process_pending_universe_load();

        // Start the ImGui frame
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        // Keep the idle interval out of camera/input integration on the first
        // restored frame; the simulation clock already accounts for that time.
        if (resumed_from_minimize)
        {
            io.DeltaTime = 1.0f / target_frame_rate;
            resumed_from_minimize = false;
        }
        ImGui::NewFrame();
        impostor_begin_frame();

        //////////////////////////////////////////////////
        // End ImGui-specific setup code                //
        //////////////////////////////////////////////////

        if (loading_frame)
        {
            double splash_width = io.DisplaySize.x - 5, splash_height = io.DisplaySize.y/1.61803398875;
            double splash_top = io.DisplaySize.y/2 - splash_height/2;
            double aspect_width = splash_height * splash_image_width / splash_image_height;
            double left = fmax(0, (splash_width - aspect_width) / 2);

            // Sky gradient.
            int y;
            double r = 0.0003, g = 0.002, b = 0.02;
            for (y=0; y<io.DisplaySize.y; y++)
            {
                ImGui::GetBackgroundDrawList()->AddLine(ImVec2(0, y), ImVec2(io.DisplaySize.x, y),
                    IM_COL32( (int)(fmin(.44,r)*255), (int)(fmin(.53,g)*255), (int)(fmin(.81,b)*255), 255 ) );

                r *= 1.0067;
                g *= 1.0053;
                b *= 1.0037;
            }

            double jay;
            for (i=0; i<MAX_SPLASH_STARS; i++)
            {
                Color col(192, 225, 255);
                for (jay=splash_star_brghtness[i]; jay>=0; jay-=0.5)
                {
                    RGB3 rgb = Color::rgb_from_color(col, 1);
                    if (rgb.r >= 16 || rgb.b >= 16)
                    {
                        ImGui::GetBackgroundDrawList()->AddCircleFilled(splash_star_positions[i],
                            jay, Color::black_to_transparent(IM_COL32(rgb.r, rgb.g, rgb.b, 64)), 0);
                    }
                    if (rgb.r == 255 && rgb.b == 255) break;

                    col.red *= bloom_exponent; col.green *= bloom_exponent; col.blue *= bloom_exponent;
                }
            }

            mtx.lock();
            std::string wash_copilots_mouth_out_with_soap = loading_msg;
            mtx.unlock();
            const char* lloadmsg = wash_copilots_mouth_out_with_soap.c_str();

            aliendr += gravity; aliendr += repulsion * sgn(alienr - alieng) + repulsion * sgn(alienr - alienb);
            aliendg += gravity; aliendg += repulsion * sgn(alieng - alienr) + repulsion * sgn(alieng - alienb);
            aliendb += gravity; aliendb += repulsion * sgn(alienb - alienr) + repulsion * sgn(alienb - alieng);

            alienr += aliendr; if (alienr < 0) aliendr = fabs(aliendr); else if (alienr > 1) aliendr = -fabs(aliendr);
            alieng += aliendg; if (alieng < 0) aliendg = fabs(aliendg); else if (alieng > 1) aliendg = -fabs(aliendg);
            alienb += aliendb; if (alienb < 0) aliendb = fabs(aliendb); else if (alienb > 1) aliendb = -fabs(aliendb);

            alien_color = IM_COL32(255*fmax(0, fmin(1, alienr)), 255*fmax(0, fmin(1, alieng)), 255*fmax(0, fmin(1, alienb)), 255);

            if (!lloadmsg || !strlen(lloadmsg) || *lloadmsg < ' ' || *lloadmsg > 'Z') lloadmsg = "Loading...";

            if (ImGui::Begin("Loading...", &splash, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar
                | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings))
            {
                ImGui::SetWindowPos(ImVec2(left,splash_top));
                ImGui::SetWindowSize(ImVec2(aspect_width+16, splash_height+35 + (1 + firstrun) * ImGui::GetTextLineHeightWithSpacing()));
                if (firstrun)
                {
                    ImGui::TextUnformatted("First launch. Catalog downloads may take a while.");
                }
                ImGui::Text("%s", lloadmsg);
                if (default_universe_load_pending()) ImGui::TextUnformatted("Default universe queued for loading...");
                ImDrawList* draw_list = ImGui::GetWindowDrawList();
                ImVec2 canvas_p0 = ImGui::GetCursorScreenPos(), canvas_p1(canvas_p0.x+aspect_width, canvas_p0.y+splash_height);
                draw_list->AddRectFilled(canvas_p0, canvas_p1, alien_color);
                ImGui::Image((ImTextureID)(intptr_t)splash_image_texture, ImVec2(aspect_width, splash_height));
            }
            else std::cout << "ImGui::Begin() failed." << std::endl;
            ImGui::End();

            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                abort_load = true;
                done = true;
                SDL_HideWindow(window);
            }
        }
        else
        {
            mouse_over_menu = menu && (io.MousePos.y < menu_ht);
            if (menu)
            {
                show_menu();
            }
            static bool just_clicked_menu = false;
            if (menu_clicked)
            {
                just_clicked_menu = true;
            }
            if (!draw_snapshot_scene(menu_clicked, take_snapshot, splash))
            {
                goto _render;                       // Prevent click-selecting object behind menu and prevent crash if user reloads constellations.
            }
            scene_drawn = true;

            dispcx = (int)io.DisplaySize.x / 2;
            dispcy = (int)io.DisplaySize.y / 2;

            if (!cels[1]) ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((int)io.DisplaySize.x, (int)io.DisplaySize.y), IM_COL32(78, 137, 225, 255));

            if (whtbkgd) ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0,0), ImVec2(dispcx*2,dispcy*2), rgba_apply_redlight(IM_COL32(255,255,255,255)));
            if (view_mode == vm_skymap && whereami >= 0)
            {
                std::string toplbl = std::string("sky map for ") + std::string(cels[whereami]->name);
                ImGui::GetBackgroundDrawList()->AddText(ImVec2(5,5),
                        rgba_apply_redlight(whtbkgd
                            ? IM_COL32(0,0,0,255)
                            : IM_COL32(255,255,255,255)),
                    toplbl.c_str());
            }
            else if (view_mode == vm_sunclock && whereami >= 0)
            {
                std::string toplbl = std::string("sun clock for ") + std::string(cels[whereami]->name);
                ImGui::GetBackgroundDrawList()->AddText(ImVec2(5,5),
                        rgba_apply_redlight(whtbkgd
                            ? IM_COL32(0,0,0,255)
                            : IM_COL32(255,255,255,255)),
                    toplbl.c_str());
            }

            set_viewer_location_and_plane();
            compute_object_draw_coordinates();
            ExoConsGenerator::update_frame();
            surface_phase_seek_budget_ms = io.DeltaTime >= .1f ? 40 : 20;
            Planet::update_surface_phases();
            if (view_mode == vm_horizon)
            {
                find_horizon();
                draw_sky_gradient();
                SoundManager::get_instance().check_rise_set_alerts();
            }
            else
            {
                sky_grad.clear();
                sky_mag_shift = 0;
                SoundManager::get_instance().leave_horizon();
            }

            bool earth_clouds_shown = false;
            if (is_surface_map_view(view_mode))
            {
                draw_sunclock();
                if (view_mode == vm_sunclock && show_clouds && whereami == iamhome && iamhome >= 0 && cels[iamhome]
                    && cels[iamhome]->has_eumetsat_clouds()) earth_clouds_shown = true;
            }
            else
            {
                is_a_locale_under_cursor = nullptr;
                selected_locale = nullptr;
                labels2draw.clear();
                draw_galaxy_band();                 // behind everything: it is the backdrop
                if (show_grid) draw_ra_dec_lines();
                if (show_consln) draw_cons_lines();
                draw_objects();
                draw_local_rings();
                const bool local_clouds_shown = draw_cloudy_sky();
                if (local_clouds_shown && whereami == iamhome && iamhome >= 0 && cels[iamhome]
                    && cels[iamhome]->has_eumetsat_clouds()) earth_clouds_shown = true;
                draw_horizon();

                if (show_clouds && (view_mode == vm_system || !dragging) && iamhome >= 0
                    && (whereami != iamhome || view_mode == vm_system))
                {
                    CelestialObject *c = cels[iamhome];
                    if (c)
                    {
                        if (c->onscreen && fabs(c->drawnxmax - c->drawnxmin) > 3
                            && c->has_eumetsat_clouds())
                        {
                            earth_clouds_shown = true;
                        }
                    }
                }
                draw_cached_labels();
                if (view_mode == vm_system && mycenobj)
                {
                    const std::string title = std::string("system view for ") + mycenobj->name;
                    ImDrawList* draw = ImGui::GetBackgroundDrawList();
                    const ImU32 background = whtbkgd ? IM_COL32_WHITE : IM_COL32_BLACK;
                    const ImU32 foreground = whtbkgd ? IM_COL32_BLACK : IM_COL32_WHITE;
                    draw->AddRectFilled(ImVec2(0, 0), ImVec2(dispcx * 2, ImGui::GetFontSize() + 10),
                        rgba_apply_redlight(background));
                    draw->AddText(ImVec2(5, 5), rgba_apply_redlight(foreground), title.c_str());
                }
            }

            publish_regenerated_clouds();
            if (earth_clouds_shown) refresh_earth_clouds();

            txtyscale = ImGui::GetTextLineHeightWithSpacing() * 1.116;
            txtycompact = ImGui::GetTextLineHeight();

            // Because the windows are dynamically sized, we can never know if the mouse is over a window in the *current* frame until
            // after the windows are drawn, which is too late for the info that populates the N panel. So we depend on the *previous*
            // frame's answer to "is the mouse over a window" and so far this has been good enough.
            is_mouse_over_window = false;

            // Status window
            if (statuswnd) draw_status_window(io);

            // Object under cursor info
            if (objinfwnd) draw_objinf_window(io);

            viewchanged = searched || (trackidx>=0) || spin || velocity.magnitude() || (PrevDispSize.x != io.DisplaySize.x) || (PrevDispSize.y != io.DisplaySize.y);

            // Dialogs
            editing = false;
            update_surface_edit_targets();
            if (objedtwnd) draw_objedit_window(io);
            if (explorer) draw_system_explorer(io);
            draw_object_search_results(io);
            draw_loaded_universe_objects_dialog();
            if (addcelwnd) draw_addcel_window(io);
            draw_fictional_region();
            if (astwnd) draw_ast_window(io);
            if (cometwnd) draw_comet_window(io);
            if (satwnd) draw_sat_window(io);
            if (neighborhood) draw_stellar_neighborhood(io);
            draw_sky_worlds_dialog();
            if (locwnd) draw_loc_window(io);
            if (show_favestars) draw_favestars_window(io);
            draw_ssc_import_window(io);
            draw_universe_save_progress(io);

            int system_click_target = -1;
            if (just_clicked_menu)
            {
                is_click = false;
                just_clicked_menu = false;
            }
            else if (!is_mouse_over_window && !mouse_over_menu && !io.WantCaptureMouse && !dragging)
            {
                is_click = io.MouseReleased[0];
                // if (is_click) std::cout << "CLICK! Last click = " << (simnow - last_click) << " seconds ago." << std::endl;
                if (is_click && (simnow - last_click) < (frame_dur*2 + 0.2) && distance(last_click_pos, io.MousePos) < 3)
                {
                    is_dbl_click = true;
                }
                if (is_click)
                {
                    last_click = simnow;
                    last_click_pos = io.MousePos;
                }
                if (!ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsMouseDown(2))
                {
                    draw_mouse_cursor(io);
                }
                const int clicked_object = identify_object_under_cursor(io);
                if (view_mode == vm_system) system_click_target = clicked_object;
            }

            if (io.MouseReleased[ImGuiMouseButton_Left])
            {
                if (system_click_target >= 0 && system_click_target == last_system_click_target
                    && io.MouseClickedLastCount[ImGuiMouseButton_Left] == 2)
                {
                    process_key_cmd_char('o');
                }
                last_system_click_target = system_click_target;
            }
            else if (view_mode != vm_system) last_system_click_target = -1;

            if (is_dbl_click && is_surface_map_view(view_mode) && whereami >= 0)
            {
                viewer_lat = (double)(dispcy - io.MousePos.y) * sclk_scale + altitude;
                viewer_lon = (double)(io.MousePos.x - dispcx) * sclk_scale + azimuth;
                azimuth = (viewer_lat > 0) ? _pi : 0;
                altitude = _pi / 10;
                viewer_tz  = 0;
                viewer_dst = dst_none;
                view_mode = vm_horizon;
                show_localsys = true;
                zoom = 1;
                global_brightness = default_brightness;
            }

            if (earth_clouds_shown)
            {
                const char *attr_text = "Contains modified EUMETSAT data. See: https://github.com/matteason/live-cloud-maps";
                ImVec2 txt_sz = ImGui::CalcTextSize(attr_text);
                float ax = io.DisplaySize.x - txt_sz.x - 12.0f;
                float ay = io.DisplaySize.y - txt_sz.y - 10.0f;
                if (ax > 0 && ay > 0)
                {
                    ImU32 shadow_col = rgba_apply_redlight(IM_COL32(0, 0, 0, 71));
                    ImU32 txt_col = rgba_apply_redlight(IM_COL32(200, 200, 200, 81));
                    ImGui::GetBackgroundDrawList()->AddText(ImVec2(ax + 1, ay + 1), shadow_col, attr_text);
                    ImGui::GetBackgroundDrawList()->AddText(ImVec2(ax, ay), txt_col, attr_text);
                }
            }

            // Positioning updates
            vm = velocity.magnitude();
            vmfr = vm * target_frame_rate;
            here.local_position += viewer_displacement(velocity, frame_dur);
            azimuth += spin;

            // Slow down to avoid zipping past tracked object
            if (trackidx >= 0)
            {
                double r = here.distance_to(cels[trackidx]->location);
                if (vm > 0.01*r)
                {
                    double rgoing = ((Point)here + (Point)velocity).distance_to(cels[trackidx]->location);
                    if (rgoing <= r) velocity.scale(0.9*vm);
                }
            }

            // Clicking and dragging
            is_mouse_down = ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1) || ImGui::IsMouseDown(2);
            if (trackidx >= 0) dragging = false;
            // io.WantCaptureMouse is ImGui's own answer to "is the mouse over or interacting with
            // any ImGui window right now," which -- unlike is_mouse_over_window -- already covers
            // a native file dialog without having to track its bounds ourselves, and stays true
            // for the length of an ImGui-internal drag (its own edge-resize included) even if the
            // cursor momentarily strays outside the window's rectangle mid-drag. Checked only here,
            // at the moment a drag would start: an in-progress sky pan is meant to survive the
            // cursor later crossing over a window, same as it always has for our own windows.
            else if (is_mouse_down && !is_mouse_over_window && !io.WantCaptureMouse && !was_mouse_down) draggable = true;
            else if (!is_mouse_down) dragging = draggable = false;

            if (draggable && (fabs(io.MousePos.x - lmx) >= mouse_drag_threshold || fabs(io.MousePos.y - lmy) >= mouse_drag_threshold)) dragging = true;
            if (!draggable) dragging = false;
            if (dragging) pan_with_crosshairs(io);

            if (!dragging && scrollhold)
            {
                scrollhold -= frame_dur;
                if (scrollhold <= 0) scrollhold = 0;
                else dragging = true;
            }

            // Scroll wheel to zoom
            if (!is_mouse_over_window && !mouse_over_menu && !io.WantCaptureMouse)
            {
                if (io.MouseWheel > 0)
                {
                    zoom *= 1.1;
                    global_brightness *= 1.07;
                    dragging = true;
                    scrollhold = 1;
                    viewchanged = true;
                }
                else if (io.MouseWheel < 0 && zoom > 1)
                {
                    zoom = fmax(1, zoom * 0.9);
                    global_brightness *= 0.93;
                    dragging = true;
                    scrollhold = 1;
                    viewchanged = true;
                }
            }

            // Command line args
            if (setjd.size())
            {
                JDnow = atof(setjd.c_str());
                setjd = "";
            }
            if (cli_cmd_pos < cli_cmds.size())
            {
                CliCmd &cmd = cli_cmds[cli_cmd_pos++];
                switch (cmd.kind)
                {
                    case CliCmd::k_go:
                    {
                        int goidx = find_object(cmd.s.c_str());
                        if (goidx >= 0) go_to_celestial_object(goidx);
                        else std::cerr << "Not found " << cmd.s << std::endl;
                        viewchanged = true;
                        break;
                    }
                    case CliCmd::k_conswait:
                        // Retry on the next frame so generation and line installation can progress.
                        if (ExoConsGenerator::current_vantage_pending()) --cli_cmd_pos;
                        break;
                    case CliCmd::k_viewprobe:
                    {
                        // Replay commands run after drawing. Report the frame reached by the preceding input.
                        const auto* object = whereami >= 0 && whereami < ncelobjs ? cels[whereami] : nullptr;
                        json frame = {{"tag", cmd.s}, {"mode", view_mode}, {"index", whereami}};
                        const Uint32 flags = SDL_GetWindowFlags(window);
                        frame["viewport_hidden"] = (flags & SDL_WINDOW_HIDDEN) != 0 && (flags & SDL_WINDOW_SHOWN) == 0;
                        if (view_mode == vm_system) frame["system_members"] = lsyscache.size();
                        if (object)
                        {
                            frame["name"] = object->name;
                            frame["class"] = object->typeclass();
                            if (object->orbit && object->orbit->center) frame["parent"] = object->orbit->center->name;
                            if (object->typeclass() == class_planet)
                            {
                                const auto* planet = static_cast<const Planet*>(object);
                                frame["designation"] = planet->catalog_designation;
                                frame["candidate"] = planet->catalog_candidate;
                            }
                            if (object->typeclass() == class_star)
                            {
                                const auto* star = static_cast<const Star*>(object);
                                frame["confirmed_planets"] = star->has_planets;
                                frame["uncertain_planets"] = star->has_uncertain_planets;
                            }
                        }
                        const auto record = "\nVIEW_PROBE " + frame.dump(-1, ' ', false, json::error_handler_t::replace) + '\n';
                        std::cout << record << std::flush;
                        break;
                    }
                    case CliCmd::k_mode:
                        if (cmd.s == "hz") view_mode = vm_horizon;
                        else if (cmd.s == "sun") view_mode = vm_sunclock;
                        viewchanged = true;
                        break;
                    case CliCmd::k_track:
                    {
                        int findidx = find_object(cmd.s.c_str());
                        if (findidx >= 0)
                        {
                            trackidx = findidx;
                            center_selected();
                        }
                        else std::cerr << "Not found " << cmd.s << std::endl;
                        viewchanged = true;
                        break;
                    }
                    case CliCmd::k_find:
                    {
                        int findidx = find_object(cmd.s.c_str());
                        if (findidx >= 0)
                        {
                            selected = findidx;
                            center_selected();
                        }
                        else std::cerr << "Not found " << cmd.s << std::endl;
                        viewchanged = true;
                        break;
                    }
                    case CliCmd::k_import:
                        // Queued like every other command-line token rather than run before the
                        // window opens, because the importer looks its parent stars up in cels[]
                        // and that is not filled until the catalogs have finished loading.
                        last_ssc_import.read(cmd.s);
                        set_center_objects();
                        refresh_star_visibilities();
                        for (const std::string &note : last_ssc_import.report.notes)
                            std::cout << note << std::endl;
                        std::cout << last_ssc_import.report.bodies_added << " objects imported from "
                            << cmd.s << ", " << last_ssc_import.report.bodies_skipped << " skipped." << std::endl;
                        // No report window on this path. The same commentary has just gone to the
                        // console, where a scripted run can read it, and a window sitting over the
                        // view is exactly what a scripted run does not want.
                        viewchanged = true;
                        break;
                    case CliCmd::k_alt:
                        altitude = atof(cmd.s.c_str()) * fiftyseventh;
                        viewchanged = true;
                        break;
                    case CliCmd::k_az:
                        azimuth = atof(cmd.s.c_str()) * fiftyseventh;
                        viewchanged = true;
                        break;
                    case CliCmd::k_zoom:
                        zoom = atof(cmd.s.c_str());
                        viewchanged = true;
                        break;
                    case CliCmd::k_fkey:
                        switch (cmd.fkey)
                        {
                            case 1: process_key_F1(); break;
                            case 2: process_key_F2(); break;
                            case 3: process_key_F3(); break;
                            case 4: process_key_F4(); break;
                            case 5: process_key_F5(); break;
                            case 6: process_key_F6(); break;
                            case 7: process_key_F7(); break;
                            case 8: process_key_F8(); break;
                            case 9: process_key_F9(); break;
                            case 10: process_key_F10(); break;
                            case 11: process_key_F11(); break;
                            case 12: process_key_F12(); break;
                        }
                        break;
                    case CliCmd::k_char:
                        process_key_cmd_char(cmd.c);
                        break;
                    case CliCmd::k_ctrl_char:
                        process_key_cmd_ctrl_char(cmd.c);
                        break;
                }
            }

            // Keyboard commands
            process_keyboard_commands(io);

            draw_view_file_dialogs();

            if (ImGuiFileDialog::Instance()->Display("ImportSscDlgKey", ImGuiWindowFlags_NoCollapse, ImVec2(720, 480)))
            {
                if (ImGuiFileDialog::Instance()->IsOk())
                {
                    std::string filePathName = ImGuiFileDialog::Instance()->GetFilePathName();
                    last_ssc_import.read(filePathName);
                    set_center_objects();
                    refresh_star_visibilities();
                    ssc_report_shown = true;
                }

                ImGuiFileDialog::Instance()->Close();
                fdlg_shown = false;
            }

            if (ImGuiFileDialog::Instance()->Display("ChooseRiseSoundDlgKey", ImGuiWindowFlags_NoCollapse, ImVec2(720, 480)))
            {
                if (ImGuiFileDialog::Instance()->IsOk())
                {
                    rise_sound_path = ImGuiFileDialog::Instance()->GetFilePathName();
                    save_user_json();
                }

                ImGuiFileDialog::Instance()->Close();
                fdlg_shown = false;
            }

            if (ImGuiFileDialog::Instance()->Display("ChooseSetSoundDlgKey", ImGuiWindowFlags_NoCollapse, ImVec2(720, 480)))
            {
                if (ImGuiFileDialog::Instance()->IsOk())
                {
                    set_sound_path = ImGuiFileDialog::Instance()->GetFilePathName();
                    save_user_json();
                }

                ImGuiFileDialog::Instance()->Close();
                fdlg_shown = false;
            }

            was_mouse_down = is_mouse_down;
        }
        if (argsfs || (ImGui::IsKeyPressed(ImGuiKey_F11, false) && function_key_modifiers(io) == 0))
        {
            process_key_F11();
            argsfs = false;
        }

        if (nlo && !splash)
        {
            n = trail.size();
            if (n > 54) trail.pop_front();
            for (i=0; i<n; i++)
            {
                if (trail[i].x && trail[i].y)
                    ImGui::GetBackgroundDrawList()->AddEllipseFilled(trail[i], nlorad, IM_COL32(0, 255, 0, i*0.2+1), 85);
            }

            ImGui::GetBackgroundDrawList()->AddEllipseFilled(ovni, nlorad, IM_COL32(0, 255, 0, 255), 85);
            ImVec2 vec2 = ovni;
            vec2.x += frand (-5, 5);
            vec2.y += frand (-5, 5);
            trail.push_back(vec2);
            ovni.x += dxovni;
            ovni.y += dyovni;

            dxovni += frand (-0.01, 0.01);
            dyovni += frand (-0.01, 0.01);

            if (ovni.x < -200) nlo = false;
        }

        // std::cout << ImGui::GetBackgroundDrawList()->_VtxCurrentIdx << " _VtxCurrentIdx." << std::endl << std::flush;

        // More code copied from the ImGui example:
        // Rendering
        _render:
        // The splash draw data contains no catalog objects. GPU presentation can
        // block, so allow the loader to publish rows while this frame is rendered.
        if (loading_frame) catalog_lock.unlock();
        const bool capture_snapshot = scene_drawn && take_snapshot;
        const bool capture_scene = capture_snapshot && snapshot_without_interface;
        ImDrawList* scene = capture_scene ? ImGui::GetBackgroundDrawList() : nullptr;
        ImGui::Render();
        ImDrawData* frame = ImGui::GetDrawData();
        const int framebuffer_width = (int)(frame->DisplaySize.x * frame->FramebufferScale.x);
        const int framebuffer_height = (int)(frame->DisplaySize.y * frame->FramebufferScale.y);
        glViewport(0, 0, framebuffer_width, framebuffer_height);
        glClearColor(background.x * background.w, background.y * background.w, background.z * background.w, background.w);
        glClear(GL_COLOR_BUFFER_BIT);
        render_snapshot_frame(*frame, scene, [&]()
        {
            if (!capture_snapshot || framebuffer_width <= 0 || framebuffer_height <= 0) return;
            auto time_t_now = (time_t)simnow;

            const char* snapdir = "snapshots";
            std::filesystem::path p = snapdir;
            if (!std::filesystem::exists(p))
            {
                // Create the dest folder.
                std::filesystem::create_directories(snapdir);
            }

            // Format the time into a stringstream
            std::stringstream shnapsot_fname;

            int nameidx = trackidx;
            if (nameidx < 0) nameidx = whereami;

            std::string snapname = (nameidx >= 0)
                ? ((view_mode == vm_system) ? (std::string(mycenobj->name) + std::string(".system")) : cels[nameidx]->name)
                : "snapshot"
                ;

            std::string subject
                = (trackidx >= 0)
                ? cels[trackidx]->name
                : ( (selected >= 0)
                    ? cels[selected]->name
                    : ((biggest_cel && biggest_cel->onscreen && (bigcel_sz >= 4) && (view_mode != vm_skymap && !is_surface_map_view(view_mode) && view_mode != vm_system))
                        ? std::string(biggest_cel->name) // + std::string(".")
                        : std::string("")
                        ));

            if (view_mode == vm_skymap) snapname += ".skymap";
            if (view_mode == vm_sunclock) snapname += ".sunclock";
            if (view_mode == vm_bumpmap) snapname += ".bumpmap";
            if (view_mode == vm_thermal) snapname += ".thermal";

            shnapsot_fname << snapdir << _FILESLASH
                << subject
                << ((subject.size() && snapname.size() && view_mode != vm_skymap && view_mode != vm_system) ? " from " : "")
                << snapname << "." 
                << std::put_time(std::localtime(&time_t_now), "%Y%m%d.%H%M%S") 
                << ".png";

            if (save_snapshot_png(shnapsot_fname.str(), framebuffer_width, framebuffer_height))
                std::cout << (PERF_P095 ? "Snapshot queued: " : "Saved ") << shnapsot_fname.str() << " (" << framebuffer_width << "x" << framebuffer_height << ")" << std::endl;
            else
                std::cerr << "Failed to save " << shnapsot_fname.str() << " to disk." << std::endl;
            take_snapshot = false;
            snapshot_without_interface = false;
        });
        gputex_finish_frame();
        if (PERF_P095 && !layout_path.empty() && io.WantSaveIniSettings)
        {
            size_t size = 0;
            const char* text = ImGui::SaveIniSettingsToMemory(&size);
            if (!alienorum::save_layout_text(layout_path, std::string(text, size)))
                std::cerr << "Failed to queue window layout." << std::endl;
            io.WantSaveIniSettings = false;
        }
        SDL_GL_SwapWindow(window);
        if (loading_frame) catalog_lock.lock();
        reap_released_objects();

        if (!splash)
        {
            if (io.MousePos.x != lmx || io.MousePos.y != lmy) frames_without_mousemove = 0;
            else frames_without_mousemove++;

            if ((view_mode == vm_horizon || io.MousePos.x != lmx || io.MousePos.y != lmy || viewchanged || velocity.magnitude() || is_mouse_over_window || nlo)
                && frame_dur > (1.0/target_frame_rate))
            {
                timeout_ms *= 0.333;
                if (timeout_ms < 5) timeout_ms = 5;
            }
            else
            {
                timeout_ms *= 1.5;
                if (timeout_ms > 67) timeout_ms = 67;
            }

            if (alienorum::performance_enabled(36) && view_mode == vm_horizon)
            {
                const auto idle_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                prefetch_surface_tiles(SURFACE_PREFETCH_BUDGET_MS);
                catalog_lock.unlock();
                std::this_thread::sleep_until(idle_end);
                catalog_lock.lock();
            }
            else
            {
                catalog_lock.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
                catalog_lock.lock();
            }

            hide_mouse = !splash && !fdlg_shown
                && !mouse_over_menu
                && (frame_dur < 0.2 || /* yes this is an or */                       // Bring back the standard mouse pointer if the frame rate is low enough
                    abs(lmx - io.MousePos.x) <= 4 || abs(lmy - io.MousePos.y) <= 4)  // so the user doesn't get impatient waiting for the annoying red blob to follow.
                && cels[1];

            lmx = io.MousePos.x;
            lmy = io.MousePos.y;
            dragged = dragging;
            searched = false;
            PrevDispSize = io.DisplaySize;

            const auto frame_deadline = frame_began + std::chrono::duration<double>(1.0/target_frame_rate);
            catalog_lock.unlock();
            std::this_thread::sleep_until(frame_deadline);
            catalog_lock.lock();
            frame_dur = std::chrono::duration<double>(std::chrono::steady_clock::now()-frame_began).count();
            if (frame_dur < best_frame_dur) best_frame_dur = frame_dur;
            io.DeltaTime = frame_dur;
            update_horizon_quality(!loading_frame && view_mode == vm_horizon && whereami >= 0 ? frame_dur : 0);
            is_click = is_dbl_click = false;

            advance_clock(frame_dur);
        }
    }

    abort_load = true;
    SDL_HideWindow(window);
    finish_universe_load();
    if (t1.joinable())
    {
        t1.join();
    }
    if (reload_thread.joinable())
    {
        reload_thread.join();
    }
    if (save_tex_thread.joinable())
    {
        save_tex_thread.join();
    }
    if (batch_sat_thread.joinable())
    {
        batch_sat_thread.join();
    }
    if (check_sats_thread.joinable())
    {
        check_sats_thread.join();
    }
    astorb_cancel.store(true);
    if (astorb_thread.joinable())
    {
        astorb_thread.join();
    }
    close_fictional_region();
    alienorum::ExoConsGenerator::reset();

    wait_for_texture_tasks();

    if (load_completed && cels[1])
    {
        save_universe();
    }

    Serialization::finish_file_saves();

    for (i=0; cels[i]; i++)
    {
        if (cels[i]->typeclass() == class_star && ((Star*)cels[i])->multisys)
        {
            StarMulti *sm = ((Star*)cels[i])->multisys;
            sm->unlink();
            delete sm;
        }
    }

    for (i=0; cels[i]; i++)
    {
        delete cels[i];
        cels[i] = nullptr;
    }

    delete[] cels;
    delete[] vmag_cache;
    delete[] bloomrad_cache;
    delete[] discinstead;
    if (hdcache) delete[] hdcache;
    if (hipcache) delete[] hipcache;

    alienorum::clear_scenery_gpu();
    alienorum::clear_horizon_ground_gpu();
    alienorum::clear_horizon_terrain_gpu();
    alienorum::clear_horizon_mesh_gpu();
    alienorum::snapshot_writer().finish();
    if (PERF_P095 && !layout_path.empty())
    {
        size_t size = 0;
        const char* text = ImGui::SaveIniSettingsToMemory(&size);
        alienorum::save_layout_text(layout_path, std::string(text, size));
    }
    alienorum::layout_writer().finish();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(window);
    // A stalled audio worker retains SDL ownership until process exit.
    if (SoundManager::get_instance().close_audio()) SDL_Quit();
    alienorum::print_catalog_lock_trace(std::cout);
    return 0;
}
