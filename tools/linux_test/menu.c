#define _GNU_SOURCE
// Drives the Linux menu through its real event and keyboard paths with a fake SDL, on a disposable pack.
// With a second argument, also writes PNG previews there (over background.png when that folder has one).
#undef NDEBUG
#include <assert.h>
#include <EGL/egl.h>
#include "../../hook/hook.c"

static bool keyboard[512], relative = true, grabbed = true;
static LinuxMenuEvent queue[8];
static int queued;
static void *window = (void *)1;
static int screenW = 1920, screenH = 1080;

static const bool *fake_keys(int *count) { if (count) *count = 512; return keyboard; }
static void *fake_focus(void) { return window; }
static bool fake_poll(LinuxMenuEvent *event) { if (!queued) return false; *event = queue[0]; memmove(queue, queue + 1, sizeof queue[0] * --queued); return true; }
static int fake_peep(LinuxMenuEvent *a, int b, int c, uint32_t d, uint32_t e) { return 0; }
static uint32_t fake_mouse(float *x, float *y) { if (x) *x = 5; if (y) *y = 5; return 0; }
static bool fake_set_relative(void *w, bool on) { relative = on; return true; }
static bool fake_set_grab(void *w, bool on) { grabbed = on; return true; }
static bool fake_get_relative(void *w) { return relative; }
static bool fake_get_grab(void *w) { return grabbed; }
static bool fake_true(void) { return true; }
static bool fake_size(void *w, int *x, int *y) { *x = screenW; *y = screenH; return true; }
static uint32_t fake_id(void *w) { return 1; }
static void fake_warp(void *w, float x, float y) {}
static uint32_t fake_keycode(int scan, uint16_t mod, bool event) { return scan == 20 ? 'a' : scan == 4 ? 'q' : scan >= 4 && scan <= 29 ? 'a' + scan - 4 : 0; } // AZERTY

static void frame(void) { linux_menu_sync(); linux_input(window); linux_menu_sync(); menu_render(screenW, screenH); }
static void press(int scan) { keyboard[scan] = true; frame(); keyboard[scan] = false; frame(); }
static bool mouse(uint32_t type, double x, double y)       // menu units; true when the game sees the event
{
    LinuxMenuEvent event = {.type = type};
    uint32_t id = 1;
    float px = g_menuLayout.x + x * g_uiScale, py = g_menuLayout.y + y * g_uiScale;
    memcpy(event.bytes + 16, &id, 4);
    event.bytes[24] = type == 0x400 ? 0 : 1;
    memcpy(event.bytes + 28, &px, 4); memcpy(event.bytes + 32, &py, 4);
    queue[queued++] = event;
    return SDL_PollEvent(&event);
}
static void click(double x, double y) { mouse(0x401, x, y); mouse(0x402, x, y); menu_render(screenW, screenH); }
static MenuOpt *find(const char *name) { for (int i = 0; i < g_nMo; i++) if (!strcmp(g_mo[i].define, name)) return &g_mo[i]; assert(!"option"); return NULL; }
static UiItem *item(const char *name) { ui_layout(); for (int i = 0; i < ui_itemCount; i++) if (ui_items[i].option == find(name) - g_mo) return &ui_items[i]; assert(!"item"); return NULL; }
static void tab(const wchar_t *name) { for (int i = 0; i < g_menuTabCount; i++) if (!wcscmp(g_menuTabs[i].label, name)) { menu_activate_tab(i); g_moTop = 0; frame(); return; } assert(!"tab"); }
static double stored(const char *name) { char *text = read_file(MENU_SETTINGS, NULL); double value = settings_num(text, name, -999); free(text); return value; }
static double center(UiItem *i) { return UI_VIEW_Y + i->y - g_moTop + i->h / 2; }
static double control(void) { return UI_VIEW_X + UI_VIEW_W - 16 - UI_CONTROL_W; }

static void shot(const char *folder, const char *name, int hud)
{
    if (!folder) return;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s/background.png", folder);
    cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, screenW, screenH), *back = cairo_image_surface_create_from_png(path);
    cairo_t *dc = cairo_create(image);
    cairo_set_source_rgb(dc, 0.35, 0.45, 0.4);
    cairo_paint(dc);
    if (cairo_surface_status(back) == CAIRO_STATUS_SUCCESS) {
        cairo_save(dc);
        cairo_scale(dc, (double)screenW / cairo_image_surface_get_width(back), (double)screenH / cairo_image_surface_get_height(back));
        cairo_set_source_surface(dc, back, 0, 0);
        cairo_paint(dc);
        cairo_restore(dc);
    }
    if (hud) hud_render(screenW, screenH); else menu_render(screenW, screenH);
    cairo_set_source_surface(dc, g_ovBmp, g_menuLayout.x, g_menuLayout.y);
    cairo_paint(dc);
    snprintf(path, sizeof path, "%s/%s.png", folder, name);
    assert(cairo_surface_write_to_png(image, path) == CAIRO_STATUS_SUCCESS);
    cairo_destroy(dc); cairo_surface_destroy(image); cairo_surface_destroy(back);
}

// Presents the menu through OpenGL and checks the pixels: panels opaque enough to read, the gaps untouched.
static void gl_test(const char *folder)
{
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint config[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint size[] = {EGL_WIDTH, screenW, EGL_HEIGHT, screenH, EGL_NONE}, count = 0;
    EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLConfig chosen;
    if (!eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(display, config, &chosen, 1, &count) || !count) { puts("OpenGL: skipped"); return; }
    EGLSurface surface = eglCreatePbufferSurface(display, chosen, size);
    EGLContext context = eglCreateContext(display, chosen, EGL_NO_CONTEXT, version);
    if (!surface || !context || !eglMakeCurrent(display, surface, surface, context)) { puts("OpenGL: skipped"); return; }
    linux_sdl_getproc = (SDL_GetProc)eglGetProcAddress;
    real_wglGetProcAddress = linux_gl_proc;
    r_glBindTexture = (PFN_glBindTexture)linux_gl_proc("glBindTexture");
    r_glDrawArrays = (PFN_glDrawArrays)linux_gl_proc("glDrawArrays");
    void (*clearColor)(float, float, float, float) = (void *)linux_gl_proc("glClearColor");
    void (*clear)(unsigned) = (void *)linux_gl_proc("glClear");
    void (*read)(int, int, int, int, unsigned, unsigned, void *) = (void *)linux_gl_proc("glReadPixels");
    unsigned (*error)(void) = (void *)linux_gl_proc("glGetError");
    assert(ov_init());
    unsigned char inside[4], outside[4];
    g_menuOpen = 1; g_menuPeek = 0; g_setPerfOverlay = 0; g_menuDirty = 1;
#define PRESENT(frames) for (int n = 0; n < frames; n++) { usleep(16000); clearColor(0, 0, 0.5f, 1); clear(0x4000); overlay_frame(screenW, screenH); } \
    read((int)(g_menuLayout.x + (UI_MAIN_X + 10) * g_uiScale), screenH - (int)(g_menuLayout.y + 300 * g_uiScale), 1, 1, 0x1908, 0x1401, inside); \
    read((int)(g_menuLayout.x + 336 * g_uiScale), screenH - (int)(g_menuLayout.y + 740 * g_uiScale), 1, 1, 0x1908, 0x1401, outside)
    PRESENT(60);
    assert(inside[0] > 225 && inside[1] > 225 && inside[2] > 225);
    assert(outside[0] < 3 && outside[1] < 3 && abs(outside[2] - 128) < 3);
    if (folder) {
        cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, screenW, screenH);
        unsigned char *pixels = malloc(screenW * screenH * 4), *out = cairo_image_surface_get_data(image);
        read(0, 0, screenW, screenH, 0x80E1, 0x1401, pixels);
        for (int y = 0; y < screenH; y++) memcpy(out + y * screenW * 4, pixels + (screenH - 1 - y) * screenW * 4, screenW * 4);
        cairo_surface_mark_dirty(image);
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s/opengl.png", folder);
        cairo_surface_write_to_png(image, path);
        cairo_surface_destroy(image); free(pixels);
    }
    g_menuPeek = 1; PRESENT(60);
    assert(inside[0] > 40 && inside[0] < 100);      // faint while Ctrl is held
    g_menuPeek = 0; g_menuOpen = 0; PRESENT(60);
    assert(inside[0] < 3 && g_ovContent == 0);      // gone after the closing fade
    g_setPerfOverlay = 1; PRESENT(1);
    assert(g_ovContent == 2 && g_ovAlpha == 1.0f && !error());
    puts("OpenGL: OK");
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    const char *shots = argc > 2 ? argv[2] : NULL;
    au_to_wide(g_packDir, MAX_PATH, argv[1]);
    QueryPerformanceFrequency(&g_freq);
    InitializeCriticalSection(&g_lock); InitializeCriticalSection(&g_menuLock);
    lm_poll = fake_poll; lm_peep = fake_peep; lm_keys = linux_sdl_keys = fake_keys; lm_focus = linux_sdl_focus = fake_focus;
    lm_mouse = lm_global = lm_relative = fake_mouse; lm_set_relative = fake_set_relative; lm_set_grab = fake_set_grab;
    lm_get_relative = fake_get_relative; lm_get_grab = fake_get_grab; lm_cursor = lm_show = lm_hide = fake_true;
    lm_size = lm_pixels = linux_sdl_size = fake_size; lm_id = fake_id; lm_warp = fake_warp; lm_keycode = fake_keycode;
    lm_window = window; lm_ready = true;
    settings_load();
    char *before = read_file(MENU_SETTINGS, NULL);

    // Opening frees the mouse at once; Ctrl lends the controls back to the game without showing it Ctrl.
    press(74);
    assert(g_menuOpen && lm_captured_window && !relative && !grabbed);
    char *after = read_file(MENU_SETTINGS, NULL);
    assert(!strcmp(before, after));     // opening the menu never rewrites settings
    free(after);
    int count;
    keyboard[26] = true; assert(!SDL_GetKeyboardState(&count)[26]);
    keyboard[224] = true; frame();
    assert(!lm_captured_window && relative && grabbed && g_menuPeek && g_menuOpen);
    assert(!SDL_GetKeyboardState(&count)[224] && SDL_GetKeyboardState(&count)[26]);
    keyboard[224] = keyboard[26] = false; frame();
    assert(lm_captured_window && !g_menuPeek);

    // Every category is reachable from both the keyboard and the panels.
    int tabs[MENU_TAB_MAX], total = ui_tabs(-1, tabs);
    int used = 0;
    for (int i = 0; i < g_menuTabCount; i++) used += ui_tab_used(i);
    assert(total == used && total >= 14);
    int start = g_menuTab;
    for (int i = 0; i < total; i++) {
        press(78);
        if (shots) { char name[32]; snprintf(name, sizeof name, "tab-%02d", i); shot(shots, name, 0); }
        // Walking down reaches every selectable row and keeps it in view.
        int seen = 1, wanted = 0;
        for (int n = 0; n < ui_itemCount; n++) wanted += MENU_SELECTABLE(&g_mo[ui_items[n].option]);
        g_moSel = -1;
        ui_move(0, 1);
        while (ui_move(1, 0) || ui_move(0, 1)) {
            // In the profile grid a new row is entered at the nearest card; go back to its start.
            while (ui_move(-1, 0) && 0) {}
            UiItem *now = ui_selected();
            assert(now->y >= g_moTop && now->y + now->h <= g_moTop + UI_VIEW_H + 1);
            if (++seen > 400) break;
            if (g_mo[g_moSel].kind == MO_PROFILE) { seen = wanted; break; }
        }
        assert(!wanted || seen == wanted);
    }
    assert(g_menuTab == start);
    click(UI_RAIL_X, ui_rail_y(3));
    assert(ui_group_of(g_menuTab) == 3);

    // Switch, slider, choice and reset, each through the mouse and saved after the short delay.
    tab(L"Clouds");
    MenuOpt *clouds = find("AU_CLOUDS"), *amount = find("AU_CLOUD_AMOUNT"), *light = find("AU_CLOUD_LIGHTING");
    double value = clouds->value;
    click(control() + 230, center(item("AU_CLOUDS"))); assert(clouds->value == !value);
    double row = center(item("AU_CLOUD_AMOUNT"));
    mouse(0x401, control() + 10, row); mouse(0x400, control() + UI_TRACK_W + 90, row); mouse(0x402, control() + UI_TRACK_W + 90, row);
    assert(fabs(amount->value - amount->max) < 1e-6 && g_menuDragging == -1);
    row = center(item("AU_CLOUD_LIGHTING"));
    light->value = 0; click(control() + 220, row); assert(light->value == 1);
    click(control() + 10, row); assert(light->value == 0);
    usleep(400000); frame();
    assert(stored("AU_CLOUDS") == clouds->value && stored("AU_CLOUD_AMOUNT") == amount->value && stored("AU_CLOUD_LIGHTING") == 0);
    shot(shots, "modified", 0);
    row = center(item("AU_CLOUD_AMOUNT"));
    click(control() - 20, row); assert(amount->value == amount->def);
    g_moSel = (int)(light - g_mo); press(76); assert(light->value == light->def);

    // The wheel scrolls without moving the selection.
    tab(L"Lighting");
    int selection = g_moSel;
    LinuxMenuEvent wheel = {.type = 0x403}; uint32_t id = 1; float notch = -1;
    memcpy(wheel.bytes + 16, &id, 4); memcpy(wheel.bytes + 28, &notch, 4);
    queue[queued++] = wheel; assert(!SDL_PollEvent(&wheel));
    assert(g_moTop > 0 && g_moSel == selection);

    // Search follows the keyboard layout, spans categories, and Escape leaves it without closing the menu.
    click(UI_SEARCH_X + 40, UI_TOP + 38); assert(g_menuSearchFocus);
    press(20); press(24); press(21); press(18); press(21); press(20); // a u r o r a on AZERTY
    assert(!wcscmp(g_menuSearch, L"aurora") && g_menuVisibleCount > 0);
    shot(shots, "search", 0);
    press(41); assert(g_menuOpen && !*g_menuSearch && !g_menuSearchFocus);

    // Dependencies are named when unmet.
    find("AU_MIST")->value = 0; assert(ui_unmet(find("AU_MIST_DENSITY")) == find("AU_MIST"));
    find("AU_MIST")->value = 1; assert(!ui_unmet(find("AU_MIST_DENSITY")));
    find("AU_MIST")->value = 0;
    if (shots) { tab(L"Sky & atmosphere"); g_moSel = (int)(find("AU_MIST_DENSITY") - g_mo); ui_reveal(); shot(shots, "unmet", 0); }

    // A profile saved from the keyboard, then deleted with a confirmation.
    tab(L"Profiles");
    g_moSel = (int)(find("!PROFILE_SAVE") - g_mo); press(40); assert(g_menuPresetNaming);
    press(20); press(5); shot(shots, "naming", 0); press(40);
    assert(!g_menuPresetNaming && g_menuProfileChoice >= AU_BUILTIN_PROFILES && !wcscmp(menu_profile_custom()->label, L"ab"));
    ui_reveal(); shot(shots, "profile-saved", 0);
    g_moSel = (int)(find("!PROFILE_DELETE") - g_mo); press(40); assert(menu_profile_custom());
    usleep(550000); press(40); assert(!menu_profile_custom());

    // A click beside the panels does nothing in the game; the closing Escape stays hidden from it until released.
    assert(!mouse(0x401, UI_W + 300, 400) && !mouse(0x402, UI_W + 300, 400) && g_menuOpen);
    keyboard[41] = true; frame();
    assert(!g_menuOpen && !lm_captured_window && relative && grabbed && !SDL_GetKeyboardState(&count)[41]);
    keyboard[41] = false; frame(); SDL_GetKeyboardState(&count);
    keyboard[41] = true; assert(SDL_GetKeyboardState(&count)[41]); keyboard[41] = false; frame();

    // The panel fits every window size.
    const int sizes[][2] = {{800, 600}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {1080, 1920}};
    for (int i = 0; i < 7; i++) {
        screenW = sizes[i][0]; screenH = sizes[i][1];
        menu_render(screenW, screenH);
        assert(g_menuLayout.x >= 0 && g_menuLayout.y >= 0 && g_menuLayout.x + g_menuLayout.width <= screenW && g_menuLayout.y + g_menuLayout.height <= screenH);
        if (i < 2) shot(shots, i ? "size-720" : "size-600", 0);
        if (i == 3) {
            double t = now_sec();
            for (int n = 0; n < 20; n++) menu_render(screenW, screenH);
            printf("menu redraw at 1440p: %.1f ms\n", (now_sec() - t) * 50);
        }
    }
    screenW = 1920; screenH = 1080;
    g_perf = (PerfStats){.fps = 58, .fpsAvg = 57, .low1 = 46, .low01 = 39, .frameMs = 17.2, .frameWorst = 28, .frames = 500, .gpuUse = 98, .gpuMemUsed = 6.4,
        .gpuMemTotal = 12, .gpuTemp = 67, .gpuClock = 2600, .gpuPower = 212, .gpuSource = 1, .cpuSystem = 38, .cpuGame = 24, .cpuRender = 52, .cpuOk = 1,
        .ramGame = 7.1, .ramUsed = 19.8, .ramTotal = 32, .ramOk = 1};
    g_setPerfOverlay = 1; shot(shots, "hud-simple", 1);
    g_setPerfOverlay = 2; shot(shots, "hud-detailed", 1);
    g_perf.frames = 0;
    gl_test(shots);
    free(before);
    puts("Linux menu: OK");
    return 0;
}
