// In-game menu and performance HUD for Linux and macOS, drawn with Cairo.
// Floating light panels: round group buttons, the group's categories, then the settings themselves.
// The option model, saving and profiles are shared with Windows, which keeps its own GDI panel.
// All geometry is in UI units (a 1080p-high screen); g_uiScale turns units into window pixels.

static cairo_t *g_ovDC;
static cairo_surface_t *g_ovBmp;
static unsigned char *g_ovBits;
static int g_ovW, g_ovH, g_ovTexW, g_ovTexH, g_ovScreenH, g_ovScreenW, g_ovUpload;
static double g_uiScale = 1.0;
static int g_menuPeek;                  // Ctrl held: the game has the mouse and keyboard, the menu is faint
static float g_ovAlpha = 1.0f, g_ovShift;

#define UI_W 1016
#define UI_H 768
#define UI_TOP 20
#define UI_PANEL_H 696
#define UI_RAIL_X 55                    // centre of the round buttons
#define UI_RAIL_R 29
#define UI_RAIL_STEP 98
#define UI_LIST_X 122
#define UI_LIST_W 206
#define UI_LIST_ROW 44
#define UI_LIST_HEAD 48
#define UI_MAIN_X 350
#define UI_MAIN_W 640
#define UI_VIEW_X (UI_MAIN_X + 16)
#define UI_VIEW_W (UI_MAIN_W - 32)
#define UI_VIEW_Y (UI_TOP + 74)
#define UI_VIEW_H 496
#define UI_FOOT_Y (UI_VIEW_Y + UI_VIEW_H + 8)
#define UI_SEARCH_X (UI_MAIN_X + UI_MAIN_W - 304)
#define UI_SEARCH_W 236
#define UI_CLOSE_X (UI_MAIN_X + UI_MAIN_W - 34)
#define UI_CONTROL_W 248
#define UI_TRACK_W 176
#define UI_CARD_GAP 8

#define UI_INK 0x343A42
#define UI_MUTED 0x666D78
#define UI_FAINT 0xA3A9B3
#define UI_LINE 0xDDE0E5
#define UI_AMBER 0xE8930C
#define UI_AMBER_INK 0x9A5700
#define UI_AMBER_TINT 0xFDF0D9
#define UI_RED 0xC93A3A

// ---- Drawing helpers ----

static void ui_font_register(void)
{
    static int done;
    if (done) return;
    done = 1;
#ifndef __APPLE__
    // Cairo already uses this library; adding the pack's font to it needs no extra build dependency.
    void *library = dlopen("libfontconfig.so.1", RTLD_LAZY | RTLD_LOCAL);
    int (*add)(void *, const unsigned char *) = library ? (int (*)(void *, const unsigned char *))dlsym(library, "FcConfigAppFontAddFile") : NULL;
    wchar_t wide[MAX_PATH];
    char path[MAX_PATH];
    pack_path(wide, "fonts/Cantarell-VF.otf");
    au_to_utf8(path, sizeof path, wide);
    if (!add || !add(NULL, (const unsigned char *)path)) logf_("menu: bundled font not loaded, using a system font");
#endif
}

static cairo_t *ui_surface(int width, int height)
{
#ifdef __APPLE__
    if (!&cairo_create) return NULL; // cairo is weak-linked from Homebrew: no cairo, no menu, game still runs
#endif
    ui_font_register();
    if (!g_ovBmp || !g_ovBits || g_ovW != width || g_ovH != height) {
        if (g_ovDC) cairo_destroy(g_ovDC);
        if (g_ovBmp) cairo_surface_destroy(g_ovBmp);
        g_ovBits = NULL;
        g_ovBmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        g_ovDC = cairo_create(g_ovBmp);
        if (cairo_status(g_ovDC) != CAIRO_STATUS_SUCCESS) return NULL;
        g_ovBits = cairo_image_surface_get_data(g_ovBmp);
        g_ovW = g_ovTexW = width;
        g_ovH = g_ovTexH = height;
    }
    cairo_identity_matrix(g_ovDC);
    cairo_reset_clip(g_ovDC);
    cairo_set_operator(g_ovDC, CAIRO_OPERATOR_CLEAR);
    cairo_paint(g_ovDC);
    cairo_set_operator(g_ovDC, CAIRO_OPERATOR_OVER);
    cairo_scale(g_ovDC, g_uiScale, g_uiScale);
    return g_ovDC;
}

static void ui_color(cairo_t *dc, unsigned color, double alpha)
{
    cairo_set_source_rgba(dc, ((color >> 16) & 255) / 255.0, ((color >> 8) & 255) / 255.0, (color & 255) / 255.0, alpha);
}

static void ui_path(cairo_t *dc, double x, double y, double w, double h, double radius)
{
    radius = fmin(radius, fmin(w, h) * 0.5);
    cairo_new_sub_path(dc);
    cairo_arc(dc, x + w - radius, y + radius, radius, -M_PI_2, 0);
    cairo_arc(dc, x + w - radius, y + h - radius, radius, 0, M_PI_2);
    cairo_arc(dc, x + radius, y + h - radius, radius, M_PI_2, M_PI);
    cairo_arc(dc, x + radius, y + radius, radius, M_PI, M_PI + M_PI_2);
    cairo_close_path(dc);
}

static void ui_box(cairo_t *dc, double x, double y, double w, double h, double radius, unsigned color, double alpha)
{
    if (w <= 0 || h <= 0) return;
    ui_color(dc, color, alpha);
    ui_path(dc, x, y, w, h, radius);
    cairo_fill(dc);
}

static void ui_frame(cairo_t *dc, double x, double y, double w, double h, double radius, unsigned color, double alpha, double line)
{
    ui_color(dc, color, alpha);
    cairo_set_line_width(dc, line);
    ui_path(dc, x + line / 2, y + line / 2, w - line, h - line, radius);
    cairo_stroke(dc);
}

static void ui_disc(cairo_t *dc, double x, double y, double radius, unsigned color, double alpha)
{
    ui_color(dc, color, alpha);
    cairo_new_path(dc);
    cairo_arc(dc, x, y, radius, 0, 2 * M_PI);
    cairo_fill(dc);
}

static void ui_line(cairo_t *dc, double x0, double y0, double x1, double y1, unsigned color, double alpha, double width)
{
    ui_color(dc, color, alpha);
    cairo_set_line_width(dc, width);
    cairo_set_line_cap(dc, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(dc, x0, y0);
    cairo_line_to(dc, x1, y1);
    cairo_stroke(dc);
}

// A light panel with a soft shadow.
static void ui_panel(cairo_t *dc, double x, double y, double w, double h, double radius)
{
    for (int step = 5; step > 0; step--)
        ui_box(dc, x - step * 1.6, y - step * 1.6 + 3, w + step * 3.2, h + step * 3.2, radius + step * 1.6, 0x0B1016, 0.045);
    ui_box(dc, x, y, w, h, radius, 0xF6F7F9, 0.955);
    ui_frame(dc, x, y, w, h, radius, 0xFFFFFF, 0.9, 1.2);
}

enum { UI_LEFT, UI_CENTER, UI_RIGHT };

static void ui_font(cairo_t *dc, double size, int weight)
{
    char variation[24];
    snprintf(variation, sizeof variation, "wght=%d", weight);
    cairo_font_options_t *options = cairo_font_options_create();
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_variations(options, variation);
    cairo_set_font_options(dc, options);
    cairo_font_options_destroy(options);
    cairo_select_font_face(dc, "Cantarell", CAIRO_FONT_SLANT_NORMAL, weight >= 600 ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(dc, size);
}

static double ui_width(cairo_t *dc, const char *text)
{
    cairo_text_extents_t extents;
    cairo_text_extents(dc, text, &extents);
    return extents.x_advance;
}

// One line centred on `y`, shortened with an ellipsis when wider than `w`. Returns the drawn width.
static double ui_text(cairo_t *dc, const wchar_t *source, double x, double y, double w, double size, int weight,
                      unsigned color, int align)
{
    char text[1024];
    au_to_utf8(text, sizeof text - 4, source);
    ui_font(dc, size, weight);
    double width = ui_width(dc, text);
    size_t length = strlen(text);
    while (width > w && length) {
        do length--; while (length && ((unsigned char)text[length] & 0xC0) == 0x80);
        while (length && text[length - 1] == ' ') length--;
        strcpy(text + length, "\xE2\x80\xA6");
        width = ui_width(dc, text);
    }
    ui_color(dc, color, 1.0);
    cairo_move_to(dc, align == UI_RIGHT ? x + w - width : align == UI_CENTER ? x + (w - width) / 2 : x, y + size * 0.345);
    cairo_show_text(dc, text);
    return width;
}

static void ui_wrap(cairo_t *dc, const wchar_t *source, double x, double y, double w, int lines, double size, unsigned color)
{
    char text[1024], line[1024] = "", next[1024];
    au_to_utf8(text, sizeof text, source);
    ui_font(dc, size, 400);
    ui_color(dc, color, 1.0);
    char *save = NULL;
    char *word = strtok_r(text, " ", &save);
    while (word && lines > 0) {
        int length = snprintf(next, sizeof next, "%s%s%s", line, *line ? " " : "", word);
        if (length >= (int)sizeof next) break;
        if (*line && ui_width(dc, next) > w) {
            if (lines == 1) {
                strncat(line, "\xE2\x80\xA6", sizeof line - strlen(line) - 1);
                break;
            }
            cairo_move_to(dc, x, y + size * 0.345);
            cairo_show_text(dc, line);
            y += size * 1.42;
            lines--;
            snprintf(line, sizeof line, "%s", word);
        } else strcpy(line, next);
        word = strtok_r(NULL, " ", &save);
    }
    if (*line && lines > 0) {
        cairo_move_to(dc, x, y + size * 0.345);
        cairo_show_text(dc, line);
    }
}

// ---- Categories: options.txt tabs gathered into five groups ----

#define UI_GROUPS 5
static const wchar_t *const ui_groupNames[UI_GROUPS] = {L"Setup", L"Performance", L"Light", L"World", L"Image"};

static int ui_group_of(int tab)
{
    static const struct { const wchar_t *tab; int group; } map[] = {
        {L"NVIDIA DLSS", 1}, {L"Performance Overlay", 1},
        {L"Lighting", 2}, {L"Shadows", 2}, {L"Light shafts", 2}, {L"Ray Tracing", 2}, {L"Reflections & SSGI", 2}, {L"GI denoising", 2},
        {L"Sky & atmosphere", 3}, {L"Clouds", 3}, {L"Water & glass", 3}, {L"Ores & materials", 3},
        {L"Post-processing", 4}, {L"Anti-Aliasing", 4},
    };
    for (int index = 0; index < (int)(sizeof map / sizeof map[0]); index++)
        if (!wcscmp(g_menuTabs[tab].label, map[index].tab)) return map[index].group;
    return 0;   // a tab added to options.txt later still has a home
}

static int ui_tab_used(int tab)
{
    for (int index = 0; index < g_nMo; index++)
        if (g_mo[index].tab == tab && g_mo[index].kind != MO_HEADER && g_mo[index].kind != MO_INTERNAL) return 1;
    return 0;
}

// Tabs of one group (or of every group, in display order, for -1).
static int ui_tabs(int group, int *tabs)
{
    int count = 0;
    for (int current = group < 0 ? 0 : group; current < (group < 0 ? UI_GROUPS : group + 1); current++)
        for (int tab = 0; tab < g_menuTabCount; tab++)
            if (ui_group_of(tab) == current && ui_tab_used(tab)) tabs[count++] = tab;
    return count;
}

static int ui_tab_is(const wchar_t *name)
{
    return !*g_menuSearch && g_menuTab < g_menuTabCount && !wcscmp(g_menuTabs[g_menuTab].label, name);
}

static double ui_rail_y(int group)
{
    return UI_TOP + (UI_PANEL_H - UI_GROUPS * UI_RAIL_STEP) / 2.0 + UI_RAIL_R + 6 + group * UI_RAIL_STEP;
}

static void ui_list_rect(int count, double *top, double *height)
{
    *height = UI_LIST_HEAD + count * UI_LIST_ROW + 12;
    *top = ui_rail_y(g_menuTabCount ? ui_group_of(g_menuTab) : 0) - *height / 2;
    if (*top < UI_TOP) *top = UI_TOP;
    if (*top + *height > UI_TOP + UI_PANEL_H) *top = UI_TOP + UI_PANEL_H - *height;
}

// ---- Settings list ----

typedef struct { int option, tab; double x, y, w, h; } UiItem;   // option -1: a category heading in search results
static UiItem ui_items[MENU_MAX + MENU_TAB_MAX];
static int ui_itemCount;
static double ui_contentH;

static void ui_layout(void)
{
    double y = 0;
    int column = 0, lastTab = -1;
    ui_itemCount = 0;
    for (int index = 0; index < g_menuVisibleCount && ui_itemCount < MENU_MAX + MENU_TAB_MAX - 2; index++) {
        MenuOpt *option = &g_mo[g_menuVisible[index]];
        int searching = *g_menuSearch && !g_menuPresetNaming;
        int card = option->kind == MO_PROFILE;
        if (searching && option->kind == MO_SECTION) continue;
        if (column && (!card || (searching && option->tab != lastTab))) { y += 48 + UI_CARD_GAP; column = 0; }
        if (searching && option->tab != lastTab)
            ui_items[ui_itemCount++] = (UiItem){-1, option->tab, 0, y, UI_VIEW_W, 34}, y += 34;
        if (card && !column && ui_itemCount && ui_items[ui_itemCount - 1].option >= 0 && g_mo[ui_items[ui_itemCount - 1].option].kind == MO_ACTION) y += 12;
        lastTab = option->tab;
        UiItem *item = &ui_items[ui_itemCount++];
        *item = (UiItem){g_menuVisible[index], option->tab, 0, y, UI_VIEW_W, 46};
        if (card) {
            item->w = (UI_VIEW_W - 12 - 2 * UI_CARD_GAP) / 3.0;
            item->x = column * (item->w + UI_CARD_GAP);
            item->h = 48;
            if (++column == 3) { column = 0; y += item->h + UI_CARD_GAP; }
            continue;
        }
        if (option->kind == MO_SECTION) item->h = 36;
        else if (option->kind == MO_INFO) item->h = 42;
        y += item->h;
    }
    if (column) y += 48;
    ui_contentH = y;
}

static int ui_scroll_max(void)
{
    double excess = ui_contentH - UI_VIEW_H;
    return excess > 0 ? (int)ceil(excess) : 0;
}

static void ui_scroll_to(int top)
{
    int maximum = ui_scroll_max();
    g_moTop = top < 0 ? 0 : top > maximum ? maximum : top;
}

static UiItem *ui_selected(void)
{
    for (int index = 0; index < ui_itemCount; index++)
        if (ui_items[index].option >= 0 && ui_items[index].option == g_moSel) return &ui_items[index];
    return NULL;
}

static void ui_reveal(void)
{
    ui_layout();
    UiItem *item = ui_selected();
    if (!item) return;
    if (item->y - 36 < g_moTop) ui_scroll_to((int)item->y - 36);
    else if (item->y + item->h > g_moTop + UI_VIEW_H) ui_scroll_to((int)ceil(item->y + item->h) - UI_VIEW_H);
}

// Keyboard: the nearest selectable item in the given direction.
static int ui_move(int horizontal, int vertical)
{
    ui_layout();
    UiItem *from = ui_selected(), *best = NULL;
    double bestCost = 1e9;
    for (int index = 0; index < ui_itemCount; index++) {
        UiItem *item = &ui_items[index];
        if (item == from || item->option < 0 || !MENU_SELECTABLE(&g_mo[item->option])) continue;
        double dx = from ? item->x - from->x : 0, dy = from ? item->y - from->y : item->y;
        if (from && (horizontal ? dy != 0 || dx * horizontal <= 0 : dy * vertical <= 0)) continue;
        double cost = horizontal ? fabs(dx) : fabs(dy) * 4 + fabs(dx) * 0.01;
        if (cost < bestCost) { bestCost = cost; best = item; }
    }
    if (!best) return 0;
    g_moSel = best->option;
    g_menuDirty = 1;
    ui_reveal();
    return 1;
}

static void menu_move(int dir) { ui_move(0, dir); }

static void menu_scroll(int direction)
{
    if (g_menuBinding) return;
    ui_layout();
    ui_scroll_to(g_moTop + direction * 24);
    g_menuDirty = 1;
}

static void menu_section(int dir)
{
    int tabs[MENU_TAB_MAX], count = ui_tabs(-1, tabs), current = 0;
    if (!count) return;
    for (int index = 0; index < count; index++) if (tabs[index] == g_menuTab) current = index;
    menu_activate_tab(tabs[(current + dir + count) % count]);
}

// Reads "Requires <label>" at the start of a help text: the switch this option needs, when it is off.
static const MenuOpt *ui_unmet(const MenuOpt *option)
{
    if (wcsncmp(option->help, L"Requires ", 9)) return NULL;
    const wchar_t *end = wcschr(option->help, L'.');
    for (int index = 0; index < g_nMo; index++) {
        const MenuOpt *other = &g_mo[index];
        if (other == option || other->kind != MO_BOOL || !other->present || other->value > 0.5) continue;
        const wchar_t *found = wcsstr(option->help + 9, other->label);
        if (found && (!end || found < end) && !iswalnum(found[wcslen(other->label)]) && found[-1] == L' ') return other;
    }
    return NULL;
}

static int ui_modified(const MenuOpt *option)
{
    return option->present && MENU_SELECTABLE(option) && option->kind != MO_ACTION && option->kind != MO_PROFILE
        && fabs(option->value - option->def) > 1e-9;
}

// ---- Pointer ----

enum { UI_NONE, UI_CLOSE, UI_SEARCH, UI_GROUP, UI_TAB, UI_SCROLL, UI_ITEM };
enum { UI_BODY, UI_LESS, UI_MORE, UI_TRACK, UI_RESET, UI_BUTTON };
typedef struct { int zone, index, part; } UiHit;
static UiHit g_uiHover = {UI_NONE, -1, UI_BODY};
#define UI_DRAG_SCROLL (MENU_MAX + 1)

static double ui_pointer_x(void) { return (g_menuPointerX - g_menuLayout.x) / g_uiScale; }
static double ui_pointer_y(void) { return (g_menuPointerY - g_menuLayout.y) / g_uiScale; }
static int ui_inside(double px, double py, double x, double y, double w, double h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

static UiHit ui_hit(void)
{
    double x = ui_pointer_x(), y = ui_pointer_y();
    UiHit hit = {UI_NONE, -1, UI_BODY};
    if (hypot(x - UI_CLOSE_X, y - (UI_TOP + 38)) <= 18) { hit.zone = UI_CLOSE; return hit; }
    if (ui_inside(x, y, UI_SEARCH_X, UI_TOP + 20, UI_SEARCH_W, 36)) { hit.zone = UI_SEARCH; return hit; }
    for (int group = 0; group < UI_GROUPS; group++) {
        double cy = ui_rail_y(group);
        if (hypot(x - UI_RAIL_X, y - cy) <= UI_RAIL_R + 4 || ui_inside(x, y, UI_RAIL_X - 44, cy + UI_RAIL_R, 88, 24)) {
            hit.zone = UI_GROUP;
            hit.index = group;
            return hit;
        }
    }
    int tabs[MENU_TAB_MAX], count = ui_tabs(ui_group_of(g_menuTab), tabs);
    double top, height;
    ui_list_rect(count, &top, &height);
    if (x >= UI_LIST_X && x < UI_LIST_X + UI_LIST_W && y >= top + UI_LIST_HEAD && y < top + UI_LIST_HEAD + count * UI_LIST_ROW) {
        hit.zone = UI_TAB;
        hit.index = tabs[(int)((y - top - UI_LIST_HEAD) / UI_LIST_ROW)];
        return hit;
    }
    if (y < UI_VIEW_Y || y >= UI_VIEW_Y + UI_VIEW_H) return hit;
    if (ui_scroll_max() && x >= UI_VIEW_X + UI_VIEW_W && x < UI_MAIN_X + UI_MAIN_W) { hit.zone = UI_SCROLL; return hit; }
    x -= UI_VIEW_X;
    y += g_moTop - UI_VIEW_Y;
    for (int index = 0; index < ui_itemCount; index++) {
        UiItem *item = &ui_items[index];
        if (item->option < 0 || !ui_inside(x, y, item->x, item->y, item->w, item->h)) continue;
        MenuOpt *option = &g_mo[item->option];
        hit.zone = UI_ITEM;
        hit.index = item->option;
        double left = item->w - 16 - UI_CONTROL_W;
        if (ui_modified(option) && fabs(x - (left - 20)) <= 14) hit.part = UI_RESET;
        else if (option->kind == MO_RANGE && x >= left - 6 && x <= left + UI_TRACK_W + 6) hit.part = UI_TRACK;
        else if (option->kind == MO_ENUM && x >= left && x < left + UI_CONTROL_W)
            hit.part = x < left + UI_CONTROL_W / 3.0 ? UI_LESS : UI_MORE;
        else if ((option->kind == MO_ACTION || option->kind == MO_KEY) && x >= item->w - 16 - 150) hit.part = UI_BUTTON;
        return hit;
    }
    return hit;
}

static void ui_drag(void)
{
    if (g_menuDragging == UI_DRAG_SCROLL) {
        double thumb = fmax(36, UI_VIEW_H * UI_VIEW_H / ui_contentH);
        double fraction = (ui_pointer_y() - UI_VIEW_Y - thumb / 2) / (UI_VIEW_H - thumb);
        ui_scroll_to((int)(fmin(1, fmax(0, fraction)) * ui_scroll_max()));
        g_menuDirty = 1;
        return;
    }
    if (g_menuDragging < 0 || g_menuDragging >= g_nMo) return;
    MenuOpt *option = &g_mo[g_menuDragging];
    if (option->kind != MO_RANGE || !option->present || option->max <= option->min) return;
    double left = UI_VIEW_X + UI_VIEW_W - 16 - UI_CONTROL_W;
    double fraction = fmin(1, fmax(0, (ui_pointer_x() - left) / UI_TRACK_W));
    double value = option->min + floor(fraction * (option->max - option->min) / option->step + 0.5) * option->step;
    if (value > option->max) value = option->max;
    if (fabs(value - option->value) < 1e-9) return;
    option->value = value;
    if (!menu_profile_personal(option->define)) g_menuProfileModified = 1;
    g_menuWriteAt = now_sec() + 0.35;
    _snwprintf(g_menuStatus, 96, L"Applying...");
    g_menuDirty = 1;
}

// Enter, or a click on the item's main control.
static void ui_activate(void)
{
    if (g_moSel < 0 || g_moSel >= g_nMo) return;
    MenuOpt *option = &g_mo[g_moSel];
    if (option->kind == MO_ACTION && strncmp(option->define, "!PROFILE_", 9)) menu_reset_all();
    else menu_change(1, 0);
    if (g_menuPresetNaming) ui_reveal();
}

static void menu_pointer(int clicked)
{
    if (g_menuLayout.width <= 0) return;
    ui_layout();
    if (g_menuDragging >= 0) ui_drag();
    UiHit hit = ui_hit();
    if (memcmp(&hit, &g_uiHover, sizeof hit)) { g_uiHover = hit; g_menuDirty = 1; }
    if (!clicked) return;
    g_menuDirty = 1;
    if (hit.zone == UI_CLOSE) {
        g_menuBinding = 0;
        menu_profile_cancel();
        g_menuSearchFocus = 0;
        g_menuOpen = 0;
        g_menuDragging = -1;
        return;
    }
    if (g_menuBinding) return;
    if (hit.zone != UI_SEARCH && !g_menuPresetNaming) g_menuSearchFocus = 0;
    if (hit.zone == UI_SEARCH) {
        menu_profile_cancel();
        // The right end of a filled field clears it.
        if (*g_menuSearch && ui_pointer_x() > UI_SEARCH_X + UI_SEARCH_W - 34) {
            g_menuSearch[0] = 0;
            g_moTop = 0;
            menu_rebuild_rows();
        }
        g_menuSearchFocus = 1;
    } else if (hit.zone == UI_GROUP) {
        int tabs[MENU_TAB_MAX];
        if ((*g_menuSearch || hit.index != ui_group_of(g_menuTab)) && ui_tabs(hit.index, tabs)) menu_activate_tab(tabs[0]);
    } else if (hit.zone == UI_TAB) {
        menu_activate_tab(hit.index);
    } else if (hit.zone == UI_SCROLL) {
        g_menuDragging = UI_DRAG_SCROLL;
        ui_drag();
    } else if (hit.zone == UI_ITEM && MENU_SELECTABLE(&g_mo[hit.index])) {
        MenuOpt *option = &g_mo[hit.index];
        g_moSel = hit.index;
        if (hit.part == UI_RESET) menu_change(0, 1);
        else if (hit.part == UI_LESS) menu_change(-1, 0);
        else if (hit.part == UI_MORE) menu_change(1, 0);
        else if (hit.part == UI_TRACK) { g_menuDragging = hit.index; ui_drag(); }
        else if (hit.part == UI_BUTTON || option->kind == MO_BOOL || option->kind == MO_PACK || option->kind == MO_PROFILE) ui_activate();
    }
}

// ---- Menu ----

static void ui_icon(cairo_t *dc, int group, double x, double y, unsigned color)
{
    ui_color(dc, color, 1.0);
    cairo_set_line_width(dc, 2.2);
    cairo_set_line_cap(dc, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(dc, CAIRO_LINE_JOIN_ROUND);
    cairo_new_path(dc);
    if (group == 0) {           // sliders
        static const double knob[] = {4, -5, 2};
        for (int row = 0; row < 3; row++) {
            double ly = y - 8 + row * 8;
            cairo_move_to(dc, x - 11, ly);
            cairo_line_to(dc, x + 11, ly);
            cairo_stroke(dc);
            cairo_arc(dc, x + knob[row], ly, 3.4, 0, 2 * M_PI);
            cairo_fill(dc);
        }
    } else if (group == 1) {    // gauge
        cairo_arc(dc, x, y + 3, 12, M_PI * 0.9, M_PI * 2.1);
        cairo_stroke(dc);
        cairo_move_to(dc, x, y + 3);
        cairo_line_to(dc, x + 6, y - 4);
        cairo_stroke(dc);
        cairo_arc(dc, x, y + 3, 2.8, 0, 2 * M_PI);
        cairo_fill(dc);
    } else if (group == 2) {    // sun
        cairo_arc(dc, x, y, 5.5, 0, 2 * M_PI);
        cairo_stroke(dc);
        for (int ray = 0; ray < 8; ray++) {
            double angle = ray * M_PI / 4;
            cairo_move_to(dc, x + cos(angle) * 9, y + sin(angle) * 9);
            cairo_line_to(dc, x + cos(angle) * 12.5, y + sin(angle) * 12.5);
        }
        cairo_stroke(dc);
    } else if (group == 3) {    // mountains
        cairo_move_to(dc, x - 13, y + 9);
        cairo_line_to(dc, x - 4, y - 7);
        cairo_line_to(dc, x + 2, y + 3);
        cairo_line_to(dc, x + 5, y - 2);
        cairo_line_to(dc, x + 13, y + 9);
        cairo_close_path(dc);
        cairo_stroke(dc);
        cairo_arc(dc, x + 7, y - 9, 2.6, 0, 2 * M_PI);
        cairo_fill(dc);
    } else {                    // contrast
        cairo_arc(dc, x, y, 11, 0, 2 * M_PI);
        cairo_stroke(dc);
        cairo_arc(dc, x, y, 11, -M_PI_2, M_PI_2);
        cairo_close_path(dc);
        cairo_fill(dc);
    }
}

static void ui_chevron(cairo_t *dc, double x, double y, int direction, unsigned color)
{
    ui_color(dc, color, 1.0);
    cairo_set_line_width(dc, 2);
    cairo_set_line_cap(dc, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(dc, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(dc, x - 2.5 * direction, y - 5);
    cairo_line_to(dc, x + 2.5 * direction, y);
    cairo_line_to(dc, x - 2.5 * direction, y + 5);
    cairo_stroke(dc);
}

static void ui_button(cairo_t *dc, const wchar_t *label, double x, double y, double w, double h, int hover, int danger, int enabled)
{
    unsigned color = danger ? UI_RED : UI_AMBER;
    if (enabled && (hover || danger)) ui_box(dc, x, y, w, h, h / 2, color, 1);
    else ui_frame(dc, x, y, w, h, h / 2, enabled ? UI_AMBER : UI_FAINT, 1, 1.4);
    ui_text(dc, label, x + 8, y + h / 2, w - 16, 14, 600,
            !enabled ? UI_FAINT : hover || danger ? 0xFFFFFF : UI_AMBER_INK, UI_CENTER);
}

static void ui_field(cairo_t *dc, double x, double y, double w, double h, const wchar_t *hint, int focus)
{
    ui_box(dc, x, y, w, h, h / 2, 0xFFFFFF, 1);
    ui_frame(dc, x, y, w, h, h / 2, focus ? UI_AMBER : UI_LINE, 1, focus ? 1.8 : 1.2);
    double left = x + 16, room = w - 48;
    if (*g_menuSearch) {
        // Keep the end of a long text, where the caret is, in view.
        const wchar_t *shown = g_menuSearch;
        char text[512];
        ui_font(dc, 14, 400);
        for (;; shown++) {
            au_to_utf8(text, sizeof text, shown);
            if (!*shown || ui_width(dc, text) <= room) break;
        }
        double width = ui_text(dc, shown, left, y + h / 2, room + 4, 14, 400, UI_INK, UI_LEFT);
        if (focus) ui_line(dc, left + width + 2, y + h / 2 - 8, left + width + 2, y + h / 2 + 8, UI_AMBER, 1, 1.6);
    } else {
        if (focus) ui_line(dc, left - 1, y + h / 2 - 8, left - 1, y + h / 2 + 8, UI_AMBER, 1, 1.6);
        ui_text(dc, hint, left + 4, y + h / 2, room, 14, 400, UI_MUTED, UI_LEFT);
    }
}

static void ui_draw_profile(cairo_t *dc, UiItem *item, MenuOpt *option, double x, double y, int selected, int hover)
{
    int chosen = (int)option->value == g_menuProfileChoice;
    double w = item->w, h = item->h;
    ui_box(dc, x, y, w, h, 7, chosen ? UI_AMBER : hover ? UI_AMBER_TINT : 0xFFFFFF, 1);
    if (!chosen) ui_frame(dc, x, y, w, h, 7, selected ? UI_AMBER : UI_LINE, 1, selected ? 1.8 : 1.1);
    else if (selected) ui_frame(dc, x + 3, y + 3, w - 6, h - 6, 5, 0xFFFFFF, 0.8, 1.2);
    wchar_t label[96];
    int family = *g_menuSearch && !g_menuPresetNaming && option->value >= 0 && option->value < 12;
    _snwprintf(label, 96, L"%ls%ls", !family ? L"" : option->value < 6 ? L"RTX " : L"Non-RTX ", option->label);
    label[95] = 0;
    int edited = chosen && g_menuProfileModified;
    ui_text(dc, label, x + 12, y + h / 2 - (edited ? 7 : 0), w - 24, 15, chosen ? 700 : 500, chosen ? 0xFFFFFF : UI_INK, UI_CENTER);
    if (edited) ui_text(dc, L"modified since", x + 12, y + h / 2 + 11, w - 24, 12, 500, 0xFFFFFF, UI_CENTER);
}

static void ui_draw_item(cairo_t *dc, UiItem *item)
{
    double x = UI_VIEW_X + item->x, y = UI_VIEW_Y + item->y - g_moTop, w = item->w, h = item->h, middle = y + h / 2;
    if (item->option < 0) {
        ui_text(dc, g_menuTabs[item->tab].label, x + 4, middle + 3, w, 13.5, 700, UI_AMBER_INK, UI_LEFT);
        return;
    }
    MenuOpt *option = &g_mo[item->option];
    int selected = item->option == g_moSel;
    int hover = g_uiHover.zone == UI_ITEM && g_uiHover.index == item->option;
    int part = hover ? g_uiHover.part : -1;
    if (option->kind == MO_SECTION) {
        ui_text(dc, option->label, x + 4, middle + 4, w, 13.5, 700, UI_AMBER_INK, UI_LEFT);
        return;
    }
    if (option->kind == MO_PROFILE) { ui_draw_profile(dc, item, option, x, y, selected, hover); return; }
    if (option->kind != MO_INFO && (selected || hover)) {
        ui_box(dc, x, y + 2, w - 12, h - 4, 7, selected ? UI_AMBER_TINT : 0xFFFFFF, 1);
        if (selected) ui_box(dc, x, y + 9, 3.5, h - 18, 2, UI_AMBER, 1);
    } else ui_line(dc, x + 12, y + h - 0.5, x + w - 24, y + h - 0.5, UI_LINE, 0.8, 1);

    wchar_t value[160];
    double right = x + w - 28, left = x + w - 16 - UI_CONTROL_W;
    if (option->kind == MO_INFO) {
        display_value(option, value, 160);
        ui_text(dc, option->label, x + 14, middle, 190, 14.5, 500, UI_MUTED, UI_LEFT);
        ui_text(dc, value, x + 210, middle, right - x - 210, 14.5, 600, UI_INK, UI_RIGHT);
        return;
    }
    const MenuOpt *unmet = ui_unmet(option);
    unsigned ink = !option->present || unmet ? UI_FAINT : UI_INK;
    if (option->kind == MO_ACTION) {
        int profile = !strncmp(option->define, "!PROFILE_", 9), saving = !strcmp(option->define, "!PROFILE_SAVE");
        int removing = !strcmp(option->define, "!PROFILE_DELETE");
        int enabled = !profile || saving || menu_profile_custom() != NULL;
        int danger = profile ? removing && menu_profile_delete_armed() : now_sec() < g_menuResetUntil;
        const wchar_t *button = saving ? L"Save" : removing ? danger ? L"Confirm" : L"Delete" : profile ? L"Export" : danger ? L"Confirm" : L"Reset all";
        if (saving && g_menuPresetNaming) ui_field(dc, x + 10, y + 6, w - 200, h - 12, L"Name this profile", 1);
        else {
            const wchar_t *label = option->label;
            if (profile && !saving && enabled) { display_value(option, value, 64); label = value; }
            ui_text(dc, label, x + 14, middle, w - 210, 15.5, selected ? 600 : 500, enabled ? UI_INK : UI_FAINT, UI_LEFT);
        }
        ui_button(dc, button, right - 130, y + 8, 130, h - 16, part == UI_BUTTON, danger, enabled);
        return;
    }
    int toggle = option->kind == MO_BOOL || option->kind == MO_PACK;
    int modified = ui_modified(option);
    ui_text(dc, option->label, x + 14, middle, (toggle && !modified ? right - 100 : left - (modified ? 40 : 12)) - x - 14,
            15.5, selected ? 600 : 500, ink, UI_LEFT);
    display_value(option, value, 64);
    if (modified) {
        double cx = left - 20;
        if (part == UI_RESET) ui_disc(dc, cx, middle, 12, UI_AMBER, 1);
        unsigned color = part == UI_RESET ? 0xFFFFFF : UI_AMBER_INK;
        ui_color(dc, color, 1);
        cairo_set_line_width(dc, 1.8);
        cairo_new_path(dc);
        cairo_arc(dc, cx, middle, 5.5, -M_PI * 0.75, M_PI * 0.8);
        cairo_stroke(dc);
        cairo_move_to(dc, cx - 7.5, middle - 7);
        cairo_line_to(dc, cx - 7, middle - 0.8);
        cairo_line_to(dc, cx - 1.2, middle - 3.2);
        cairo_close_path(dc);
        cairo_fill(dc);
    }
    if (!option->present) {
        ui_text(dc, value, left, middle, right - left, 14.5, 500, UI_FAINT, UI_RIGHT);
    } else if (toggle) {
        int on = option->value > 0.5;
        double track = right - 48;
        ui_box(dc, track, middle - 12, 48, 24, 12, on ? UI_AMBER : 0xB9BEC7, unmet ? 0.45 : 1);
        ui_disc(dc, on ? right - 12 : track + 12, middle, 9, 0xFFFFFF, 1);
        ui_text(dc, on ? L"On" : L"Off", track - 46, middle, 36, 14, 600, on && !unmet ? UI_AMBER_INK : UI_MUTED, UI_RIGHT);
    } else if (option->kind == MO_RANGE) {
        double span = option->max - option->min;
        double fraction = span > 0 ? fmin(1, fmax(0, (option->value - option->min) / span)) : 0;
        double standard = span > 0 ? fmin(1, fmax(0, (option->def - option->min) / span)) : 0;
        double strength = unmet ? 0.45 : 1;
        ui_box(dc, left, middle - 2.5, UI_TRACK_W, 5, 2.5, 0xCDD1D8, 1);
        ui_box(dc, left, middle - 2.5, UI_TRACK_W * fraction, 5, 2.5, UI_AMBER, strength);
        ui_box(dc, left + UI_TRACK_W * standard - 1, middle + 6, 2, 5, 1, UI_MUTED, 0.8);    // default
        double knob = left + UI_TRACK_W * fraction;
        ui_disc(dc, knob, middle + 1, 9.5, 0x0B1016, 0.18);
        ui_disc(dc, knob, middle, 8.5, 0xFFFFFF, 1);
        ui_color(dc, UI_AMBER, strength);
        cairo_set_line_width(dc, part == UI_TRACK || g_menuDragging == item->option ? 3.4 : 2.2);
        cairo_arc(dc, knob, middle, 7.4, 0, 2 * M_PI);
        cairo_stroke(dc);
        ui_text(dc, value, left + UI_TRACK_W + 8, middle, right - left - UI_TRACK_W - 8, 14.5, 600, unmet ? UI_FAINT : UI_INK, UI_RIGHT);
    } else if (option->kind == MO_KEY) {
        ui_button(dc, value, right - 130, y + 8, 130, h - 16, part == UI_BUTTON || g_menuBinding, 0, 1);
    } else {
        double width = right - left;
        ui_box(dc, left, middle - 15, width, 30, 15, 0xFFFFFF, 1);
        ui_frame(dc, left, middle - 15, width, 30, 15, UI_LINE, 1, 1.2);
        int first = option->nEnum && option->value <= option->enumVal[0] + 1e-6;
        int last = option->nEnum && option->value >= option->enumVal[option->nEnum - 1] - 1e-6;
        if (part == UI_LESS && !first) ui_disc(dc, left + 15, middle, 13, UI_AMBER, 1);
        if (part == UI_MORE && !last) ui_disc(dc, right - 15, middle, 13, UI_AMBER, 1);
        ui_chevron(dc, left + 15, middle, -1, first ? UI_LINE : part == UI_LESS ? 0xFFFFFF : UI_AMBER_INK);
        ui_chevron(dc, right - 15, middle, 1, last ? UI_LINE : part == UI_MORE ? 0xFFFFFF : UI_AMBER_INK);
        ui_text(dc, value, left + 32, middle, width - 64, 14, 600, unmet ? UI_FAINT : UI_INK, UI_CENTER);
    }
}

static void ui_draw_rail(cairo_t *dc)
{
    int active = *g_menuSearch && !g_menuPresetNaming ? -1 : ui_group_of(g_menuTab);
    for (int group = 0; group < UI_GROUPS; group++) {
        double y = ui_rail_y(group);
        int on = group == active, hover = g_uiHover.zone == UI_GROUP && g_uiHover.index == group;
        for (int step = 4; step > 0; step--) ui_disc(dc, UI_RAIL_X, y + 2, UI_RAIL_R + step * 1.5, 0x0B1016, 0.05);
        ui_disc(dc, UI_RAIL_X, y, UI_RAIL_R, on ? UI_AMBER : 0xF6F7F9, on ? 1 : 0.955);
        ui_color(dc, on || hover ? UI_AMBER : 0xFFFFFF, 1);
        cairo_set_line_width(dc, 2);
        cairo_new_path(dc);
        cairo_arc(dc, UI_RAIL_X, y, on ? UI_RAIL_R + 4 : UI_RAIL_R - 1, 0, 2 * M_PI);
        cairo_stroke(dc);
        ui_icon(dc, group, UI_RAIL_X, y, on ? 0xFFFFFF : hover ? UI_AMBER_INK : UI_MUTED);
        ui_box(dc, UI_RAIL_X - 44, y + UI_RAIL_R + 8, 88, 20, 10, 0x12171E, 0.62);
        ui_text(dc, ui_groupNames[group], UI_RAIL_X - 42, y + UI_RAIL_R + 18, 84, 12.5, on ? 700 : 500, 0xFFFFFF, UI_CENTER);
    }
}

static void ui_draw_list(cairo_t *dc)
{
    int group = ui_group_of(g_menuTab), tabs[MENU_TAB_MAX], count = ui_tabs(group, tabs);
    double top, height;
    ui_list_rect(count, &top, &height);
    ui_panel(dc, UI_LIST_X, top, UI_LIST_W, height, 6);
    double pointer = ui_rail_y(group);
    ui_color(dc, 0xF6F7F9, 0.955);      // points back at the group it belongs to
    cairo_move_to(dc, UI_LIST_X, pointer - 9);
    cairo_line_to(dc, UI_LIST_X - 10, pointer);
    cairo_line_to(dc, UI_LIST_X, pointer + 9);
    cairo_close_path(dc);
    cairo_fill(dc);
    ui_text(dc, ui_groupNames[group], UI_LIST_X + 18, top + 25, UI_LIST_W - 36, 17, 700, UI_INK, UI_LEFT);
    ui_line(dc, UI_LIST_X + 14, top + UI_LIST_HEAD - 2, UI_LIST_X + UI_LIST_W - 14, top + UI_LIST_HEAD - 2, UI_LINE, 1, 1);
    for (int index = 0; index < count; index++) {
        double y = top + UI_LIST_HEAD + index * UI_LIST_ROW;
        int on = tabs[index] == g_menuTab && (!*g_menuSearch || g_menuPresetNaming);
        int hover = g_uiHover.zone == UI_TAB && g_uiHover.index == tabs[index];
        if (on) {
            ui_box(dc, UI_LIST_X + 8, y + 3, UI_LIST_W - 16, UI_LIST_ROW - 6, 5, UI_AMBER, 1);
            ui_chevron(dc, UI_LIST_X + UI_LIST_W - 22, y + UI_LIST_ROW / 2.0, 1, 0xFFFFFF);
        } else if (hover) ui_box(dc, UI_LIST_X + 8, y + 3, UI_LIST_W - 16, UI_LIST_ROW - 6, 5, UI_AMBER_TINT, 1);
        ui_text(dc, g_menuTabs[tabs[index]].label, UI_LIST_X + 20, y + UI_LIST_ROW / 2.0, UI_LIST_W - 52, 15,
                on ? 700 : 500, on ? 0xFFFFFF : UI_INK, UI_LEFT);
    }
}

// What the hovered or selected setting does, what it costs and its default.
static void ui_draw_help(cairo_t *dc)
{
    double x = UI_MAIN_X + 24, w = UI_MAIN_W - 48;
    ui_line(dc, UI_MAIN_X + 16, UI_FOOT_Y, UI_MAIN_X + UI_MAIN_W - 16, UI_FOOT_Y, UI_LINE, 1, 1);
    int index = g_uiHover.zone == UI_ITEM ? g_uiHover.index : g_moSel;
    wchar_t line[192] = L"";
    unsigned color = UI_MUTED;
    if (index >= 0 && index < g_nMo) {
        MenuOpt *option = &g_mo[index];
        static const struct { const wchar_t *label; int level; const wchar_t *text; } costs[] = {
            {L"Impact: Boosts FPS", 0, L"Raises FPS"}, {L"Impact: Low", 1, L"GPU cost: low"}, {L"Impact: Medium", 2, L"GPU cost: medium"},
            {L"Impact: High", 3, L"GPU cost: high"}, {L"Impact: Very High", 4, L"GPU cost: very high"},
        };
        const wchar_t *impact = L"";
        COLORREF unusedBack, unusedFront;
        menu_perf_impact(option->define, &impact, &unusedBack, &unusedFront);
        double room = w;
        for (int cost = 0; cost < 5; cost++) {
            if (wcscmp(impact, costs[cost].label)) continue;
            unsigned tone = !cost ? 0x2E7D4F : cost >= 3 ? UI_RED : cost == 2 ? UI_AMBER_INK : UI_MUTED;
            double drawn = ui_text(dc, costs[cost].text, x + w - 180, UI_FOOT_Y + 20, 180, 13, 600, tone, UI_RIGHT);
            for (int bar = 0; cost && bar < 4; bar++)
                ui_box(dc, x + w - drawn - 36 + bar * 7, UI_FOOT_Y + 24 - bar * 2.5 - 3, 4, 5 + bar * 2.5, 1, tone, bar < cost ? 1 : 0.22);
            room = w - drawn - 60;
        }
        ui_text(dc, option->label, x, UI_FOOT_Y + 20, room, 15.5, 700, UI_INK, UI_LEFT);
        ui_wrap(dc, option->help, x, UI_FOOT_Y + 42, w, 3, 13.5, UI_MUTED);
        const MenuOpt *unmet = ui_unmet(option);
        if (unmet) {
            _snwprintf(line, 192, L"No effect until \x201C%ls\x201D is on (%ls)", unmet->label, g_menuTabs[unmet->tab].label);
            color = UI_AMBER_INK;
        } else if (MENU_SELECTABLE(option) && option->kind != MO_ACTION && option->kind != MO_PROFILE) {
            MenuOpt standard = *option;
            wchar_t value[64];
            standard.value = standard.def;
            display_value(&standard, value, 64);
            _snwprintf(line, 192, L"Default: %ls", value);
        }
        line[191] = 0;
    }
    double drawn = 0;
    if (*g_menuStatus) drawn = ui_text(dc, g_menuStatus, x + w - 330, UI_FOOT_Y + 102, 330, 13, 600, UI_AMBER_INK, UI_RIGHT);
    ui_text(dc, line, x, UI_FOOT_Y + 102, w - drawn - 16, 13, 600, color, UI_LEFT);
}

static void ui_draw_keys(cairo_t *dc)
{
    static const wchar_t *const keys[][2] = {
        {L"Ctrl", L"hold to play"}, {L"Arrows", L"navigate"}, {L"Enter", L"apply"},
        {L"Del", L"reset"}, {L"PgUp PgDn", L"category"}, {L"Esc", L"close"},
    };
    double x = UI_MAIN_X + 12, y = UI_TOP + UI_PANEL_H + 10;
    ui_box(dc, UI_MAIN_X, y, UI_MAIN_W, 30, 15, 0x12171E, 0.66);
    for (int index = 0; index < 6; index++) {
        char text[64];
        au_to_utf8(text, sizeof text, keys[index][0]);
        ui_font(dc, 12, 700);
        double width = ui_width(dc, text) + 12;
        ui_box(dc, x, y + 6, width, 18, 4, 0xFFFFFF, 0.9);
        ui_text(dc, keys[index][0], x, y + 15, width, 12, 700, UI_INK, UI_CENTER);
        x += width + 6;
        x += ui_text(dc, keys[index][1], x, y + 15, 120, 12.5, 500, 0xFFFFFF, UI_LEFT) + 12;
    }
}

static void menu_render(int screenWidth, int screenHeight)
{
    g_uiScale = fmin(3.0, fmin(screenHeight / 1080.0, screenWidth / 1500.0));
    if (g_uiScale < 0.8) g_uiScale = fmin(0.8, fmin(screenHeight / (double)UI_H, screenWidth / (double)UI_W));
    MenuLayout *layout = &g_menuLayout;
    layout->width = (int)(UI_W * g_uiScale);
    layout->height = (int)(UI_H * g_uiScale);
    layout->x = (int)fmin(24 * g_uiScale, screenWidth - layout->width);
    layout->y = (screenHeight - layout->height) / 2;
    cairo_t *dc = g_menuTabCount && layout->width > 0 && layout->height > 0 ? ui_surface(layout->width, layout->height) : NULL;
    if (!dc) return;
    ui_layout();
    ui_scroll_to(g_moTop);

    ui_draw_rail(dc);
    ui_draw_list(dc);
    ui_panel(dc, UI_MAIN_X, UI_TOP, UI_MAIN_W, UI_PANEL_H, 8);
    int searching = *g_menuSearch && !g_menuPresetNaming;
    ui_text(dc, searching ? L"Search results" : g_menuTabs[g_menuTab].label, UI_MAIN_X + 24, UI_TOP + 38,
            UI_SEARCH_X - UI_MAIN_X - 40, 25, 300, UI_INK, UI_LEFT);
    if (g_menuPresetNaming) {   // the name is typed in its own row; do not repeat it here
        ui_box(dc, UI_SEARCH_X, UI_TOP + 20, UI_SEARCH_W, 36, 18, 0xFFFFFF, 1);
        ui_text(dc, L"Search a setting", UI_SEARCH_X + 20, UI_TOP + 38, 180, 14, 400, UI_FAINT, UI_LEFT);
    } else ui_field(dc, UI_SEARCH_X, UI_TOP + 20, UI_SEARCH_W, 36, L"Search a setting", g_menuSearchFocus);
    double glass = UI_SEARCH_X + UI_SEARCH_W - 20;
    if (searching) {
        ui_line(dc, glass - 4, UI_TOP + 34, glass + 4, UI_TOP + 42, UI_MUTED, 1, 1.8);
        ui_line(dc, glass + 4, UI_TOP + 34, glass - 4, UI_TOP + 42, UI_MUTED, 1, 1.8);
    } else {
        ui_color(dc, UI_MUTED, 1);
        cairo_set_line_width(dc, 1.8);
        cairo_new_path(dc);
        cairo_arc(dc, glass - 1, UI_TOP + 37, 5, 0, 2 * M_PI);
        cairo_stroke(dc);
        ui_line(dc, glass + 3, UI_TOP + 41, glass + 6, UI_TOP + 44, UI_MUTED, 1, 1.8);
    }
    int closing = g_uiHover.zone == UI_CLOSE;
    ui_disc(dc, UI_CLOSE_X, UI_TOP + 38, 16, closing ? UI_RED : 0xE6E8EC, 1);
    ui_line(dc, UI_CLOSE_X - 5, UI_TOP + 33, UI_CLOSE_X + 5, UI_TOP + 43, closing ? 0xFFFFFF : UI_MUTED, 1, 2);
    ui_line(dc, UI_CLOSE_X + 5, UI_TOP + 33, UI_CLOSE_X - 5, UI_TOP + 43, closing ? 0xFFFFFF : UI_MUTED, 1, 2);
    ui_line(dc, UI_MAIN_X + 16, UI_VIEW_Y - 4, UI_MAIN_X + UI_MAIN_W - 16, UI_VIEW_Y - 4, UI_LINE, 1, 1);

    cairo_save(dc);
    cairo_rectangle(dc, UI_MAIN_X, UI_VIEW_Y, UI_MAIN_W, UI_VIEW_H);
    cairo_clip(dc);
    for (int index = 0; index < ui_itemCount; index++)
        if (ui_items[index].y + ui_items[index].h >= g_moTop && ui_items[index].y <= g_moTop + UI_VIEW_H) ui_draw_item(dc, &ui_items[index]);
    if (!ui_itemCount) ui_text(dc, L"No setting matches your search", UI_VIEW_X, UI_VIEW_Y + 60, UI_VIEW_W, 16, 500, UI_MUTED, UI_CENTER);
    cairo_restore(dc);
    if (ui_scroll_max()) {
        double thumb = fmax(36, UI_VIEW_H * UI_VIEW_H / ui_contentH);
        double top = UI_VIEW_Y + (UI_VIEW_H - thumb) * g_moTop / ui_scroll_max();
        int hot = g_uiHover.zone == UI_SCROLL || g_menuDragging == UI_DRAG_SCROLL;
        ui_box(dc, UI_MAIN_X + UI_MAIN_W - 13, UI_VIEW_Y, 5, UI_VIEW_H, 2.5, UI_LINE, 1);
        ui_box(dc, UI_MAIN_X + UI_MAIN_W - 13, top, 5, thumb, 2.5, hot ? UI_AMBER : UI_FAINT, 1);
    }
    ui_draw_help(dc);
    ui_draw_keys(dc);
    cairo_surface_flush(g_ovBmp);
}

// ---- Performance HUD ----

// A slanted gauge; `fraction` below zero means the reading is not available.
static void ui_gauge(cairo_t *dc, double x, double y, double w, double h, double fraction, unsigned color)
{
    for (int pass = 0; pass < 2; pass++) {
        double length = pass ? (w - h) * fmin(1, fraction) : w - h;
        if (length <= 0) break;
        ui_color(dc, pass ? color : 0xFFFFFF, pass ? 1 : 0.2);
        cairo_move_to(dc, x + h * 0.6, y);
        cairo_line_to(dc, x + h * 0.6 + length, y);
        cairo_line_to(dc, x + length, y + h);
        cairo_line_to(dc, x, y + h);
        cairo_close_path(dc);
        cairo_fill(dc);
    }
}

static void hud_render(int screenWidth, int screenHeight)
{
    g_uiScale = fmin(3.0, fmax(0.8, screenHeight / 1080.0));
    int detailed = g_setPerfOverlay >= 2;
    double width = detailed ? 316 : 216, height = detailed ? 236 : 78;
    int pixelW = (int)(width * g_uiScale), pixelH = (int)(height * g_uiScale);
    cairo_t *dc = pixelW <= screenWidth && pixelH <= screenHeight ? ui_surface(pixelW, pixelH) : NULL;
    if (!dc) return;
    ui_box(dc, 0, 0, width, height, 8, 0x12171E, 0.66);
    ui_frame(dc, 0, 0, width, height, 8, 0xFFFFFF, 0.28, 1);
    ui_box(dc, 0, 14, 3, 50, 1.5, UI_AMBER, 1);

    int ready = g_perf.frames >= 2, factor = perf_framegen_factor();
    wchar_t text[160];
    _snwprintf(text, 160, ready ? L"%.0f" : L"--", g_perf.fps);
    double x = 16 + ui_text(dc, text, 16, 29, 120, 34, 300, 0xFFFFFF, UI_LEFT) + 7;
    x += ui_text(dc, L"FPS", x, 35, 40, 13, 700, 0xFFC465, UI_LEFT) + 10;
    if (ready && factor > 1) {
        _snwprintf(text, 160, detailed ? L"%.0f with FG %dx" : L"FG %.0f", g_perf.fps * factor, factor);
        ui_text(dc, text, x, 35, width - x - 12, 13, 600, 0xFFFFFF, UI_RIGHT);
    }
    if (ready) _snwprintf(text, 160, L"%.1f ms    1%% low %.0f    0.1%% %.0f", g_perf.frameMs, g_perf.low1, g_perf.low01);
    else _snwprintf(text, 160, L"measuring...");
    ui_text(dc, text, 16, 59, width - 28, 12.5, 500, 0xD5DAE1, UI_LEFT);
    if (detailed) {
        double y = 88;
        for (int row = 0; row < 4; row++, y += 26) {
            static const wchar_t *const names[] = {L"GPU", L"VRAM", L"CPU", L"RAM"};
            double fraction = -1;
            _snwprintf(text, 160, L"n/a");
            if (row == 0 && g_perf.gpuSource) {
                fraction = g_perf.gpuUse / 100;
                if (g_perf.gpuSource == 1) _snwprintf(text, 160, L"%.0f%%  %.0f\x00B0  %.0f W", g_perf.gpuUse, g_perf.gpuTemp, g_perf.gpuPower);
                else _snwprintf(text, 160, L"%.0f%%", g_perf.gpuUse);
            } else if (row == 1 && g_perf.gpuSource && g_perf.gpuMemUsed >= 0) {
                if (g_perf.gpuMemTotal > 0) fraction = g_perf.gpuMemUsed / g_perf.gpuMemTotal;
                _snwprintf(text, 160, L"%.1f / %.0f GB", g_perf.gpuMemUsed, g_perf.gpuMemTotal);
            } else if (row == 2 && g_perf.cpuOk) {
                // The render thread, because it caps the frame rate long before the whole CPU is busy.
                double load = g_perf.cpuRender >= 0 ? g_perf.cpuRender : g_perf.cpuGame;
                fraction = load / 100;
                _snwprintf(text, 160, g_perf.cpuRender >= 0 ? L"render %.0f%%" : L"game %.0f%%", load);
            } else if (row == 3 && g_perf.ramOk) {
                if (g_perf.ramTotal > 0) fraction = g_perf.ramUsed / g_perf.ramTotal;
                _snwprintf(text, 160, L"%.1f / %.0f GB", g_perf.ramUsed, g_perf.ramTotal);
            }
            // A busy GPU or CPU is normal; full memory is a problem.
            unsigned color = fraction < 0.9 ? 0x7FD858 : row & 1 ? 0xFF7A5C : 0xF5C04A;
            ui_text(dc, names[row], 16, y + 4, 44, 12.5, 700, 0xD5DAE1, UI_LEFT);
            ui_gauge(dc, 62, y, 122, 9, fraction, color);
            ui_text(dc, text, 190, y + 4, width - 202, 12.5, 600, 0xFFFFFF, UI_RIGHT);
        }
        ui_line(dc, 14, y - 4, width - 14, y - 4, 0xFFFFFF, 0.2, 1);
        perf_text("!PERF_RENDER", text, 160);
        ui_text(dc, text, 16, y + 10, width - 28, 12.5, 500, 0xD5DAE1, UI_LEFT);
        wchar_t limit[96];
        _snwprintf(limit, 96, L"Limited by: %ls", perf_limit());
        limit[95] = 0;
        ui_text(dc, limit, 16, y + 29, width - 28, 12.5, 600, 0xFFC465, UI_LEFT);
    }
    cairo_surface_flush(g_ovBmp);
    // Corner (AU_PERF_OVERLAY_POS), clear of the game's compass at the top and its hotbar hints at the bottom.
    int margin = (int)(14 * g_uiScale);
    g_menuLayout.x = (g_setPerfOverlayPos & 1) ? screenWidth - pixelW - margin : margin;
    g_menuLayout.y = (g_setPerfOverlayPos & 2) ? screenHeight - pixelH - (int)(140 * g_uiScale) : (int)(48 * g_uiScale);
}
