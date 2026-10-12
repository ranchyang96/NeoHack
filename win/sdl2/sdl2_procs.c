/* NetHack 5.0  sdl2_procs.c */
/* Copyright (c) 2025 - SDL2 graphics port */
/* NetHack may be freely redistributed.  See license for details. */

/* SDL2 window port - basic window, text display, keyboard input */

#include "winos.h"
#include "hack.h"
#include "func_tab.h"
#include "dlb.h"

#ifdef SDL2_GRAPHICS

#include <stdio.h>
#include <string.h>
#include <SDL.h>
#include <SDL_ttf.h>

/* GUILaunched is referenced by mdlib.c and windmain.c;
 * consoletty.c defines it for TTY builds, NetHackW.c for MSWIN builds.
 * We provide our own for the SDL2 build. */
int GUILaunched = FALSE;

/*==========================================================
 * SDL2 window data structures
 *==========================================================*/

#define MAX_SDL2_WINDOWS 16
#define MAX_MESSAGES 64
#define VISIBLE_MESSAGES 5
#define WINDOW_WIDTH 1024
#define WINDOW_HEIGHT 768
#define FONT_SIZE 16
#define MSG_AREA_HEIGHT 100

/* One selectable (or header) line in an NHW_MENU window */
struct sdl2_menu_entry {
    ANY_P ident;
    char letter;         /* accelerator, 0 if not selectable */
    char groupacc;
    int attr;
    int clr;
    char *str;
    unsigned itemflags;
    boolean selected;    /* PICK_ANY mark */
};

typedef struct {
    int type;        /* NHW_MESSAGE, NHW_MAP, etc. */
    boolean used;
    /* message window buffer */
    char *messages[MAX_MESSAGES];
    int msg_attrs[MAX_MESSAGES];
    int msg_count;
    /* menu / paged-text window buffer */
    struct sdl2_menu_entry *menu_items;
    int menu_count, menu_alloc;
    char *menu_prompt;
    int menu_how;        /* PICK_ONE / PICK_ANY / PICK_NONE */
    int menu_cursor;     /* highlighted line */
    int menu_scroll;     /* first visible line (menus and TEXT paging) */
    char menu_next_letter;
} sdl2_nhwindow;

static sdl2_nhwindow sdl2_windows[MAX_SDL2_WINDOWS];

/* SDL2 global state */
static SDL_Window *sdl2_window = NULL;
static SDL_Renderer *sdl2_renderer = NULL;
static TTF_Font *sdl2_font = NULL;
static boolean sdl2_initialized = FALSE;
static boolean sdl2_software_renderer = FALSE;

/* Map glyph buffer, rendered as colored tty characters */
static char sdl2_map_chars[ROWNO][COLNO];
static int sdl2_map_colors[ROWNO][COLNO];
static boolean sdl2_map_pets[ROWNO][COLNO];

/* Active inline input line (getlin / yn prompts) drawn in the
 * message area; empty when no prompt is pending */
static boolean sdl2_input_active = FALSE;
static char sdl2_input_line[BUFSZ];

/* While a menu selection loop runs, arrow/page keys navigate the menu
 * instead of being translated to movement commands */
static boolean sdl2_menu_active = FALSE;

/* Private navigation codes produced by nhgetch while a menu is active */
#define SDL2K_UP    0x101
#define SDL2K_DOWN  0x102
#define SDL2K_PGUP  0x103
#define SDL2K_PGDN  0x104
#define SDL2K_HOME  0x105
#define SDL2K_END   0x106

/* Status lines shown at the bottom of the screen */
#define MAX_STATUS_LINES 3
static char sdl2_status_lines[MAX_STATUS_LINES][BUFSZ];
static int sdl2_status_count = 0;
static int sdl2_status_row = 0;

/* NHW_TEXT / NHW_MENU window currently shown as a fullscreen overlay */
static winid sdl2_overlay_wid = WIN_ERR;

/* debug counters for headless diagnostics */
static int sdl2_dbg_status_puts = 0, sdl2_dbg_msg_puts = 0;

static SDL_Texture *sdl2_char_cache[2][16][256];
static int sdl2_cell_w = 8, sdl2_cell_h = 16;

/* Font path on Windows */
#define SDL2_FONT_PATH "C:\\Windows\\Fonts\\consola.ttf"

/*==========================================================
 * Internal helper functions
 *==========================================================*/

/* Forward declarations */
static int sdl2_nhgetch(void);
static void sdl2_refresh_screen(void);
static void sdl2_render_text(const char *text, int x, int y);
static void sdl2_render_text_clr(const char *text, int x, int y, int color);
static void sdl2_render_text_attr(const char *text, int x, int y,
                                  int color, int attr);
static void sdl2_render_menu(sdl2_nhwindow *w);
static int sdl2_overlay_page_lines(void);
static int sdl2_more_y(int page);
static int sdl2_select_menu(winid, int, MENU_ITEM_P **);
static void sdl2_getlin(const char *, char *);
static winid sdl2_create_nhwindow(int);
static void sdl2_start_menu(winid, unsigned long);
static void sdl2_add_menu(winid, const glyph_info *, const ANY_P *,
                          char, char, int, int, const char *,
                          unsigned int);
static void sdl2_end_menu(winid, const char *);
static void sdl2_destroy_nhwindow(winid);
static void sdl2_raw_print(const char *);

/* Sanitize text for TTF rendering - remove unprintable/unsupported chars */
static const char *
sdl2_sanitize_text(const char *str)
{
    static char buf[BUFSZ];
    int i, j;

    if (!str) return "";

    for (i = 0, j = 0; str[i] && j < BUFSZ - 1; i++) {
        unsigned char c = (unsigned char)str[i];
        if (c >= 32 && c < 127) {
            buf[j++] = (char)c;
        } else if (c == '\t') {
            /* Replace tab with spaces */
            int spaces = 4 - (j % 4);
            while (spaces-- > 0 && j < BUFSZ - 1)
                buf[j++] = ' ';
        } else if (c >= 128) {
            /* Replace non-ASCII with '?' */
            buf[j++] = '?';
        }
        /* Skip other control characters (0-31 except tab) */
    }
    buf[j] = '\0';
    return buf;
}

/* Classic 16-color NetHack palette (matches tty ANSI colors) */
static const SDL_Color sdl2_palette[16] = {
    {0, 0, 0, 255},       /* CLR_BLACK */
    {170, 0, 0, 255},     /* CLR_RED */
    {0, 170, 0, 255},     /* CLR_GREEN */
    {170, 85, 0, 255},    /* CLR_BROWN */
    {0, 0, 170, 255},     /* CLR_BLUE */
    {170, 0, 170, 255},   /* CLR_MAGENTA */
    {0, 170, 170, 255},   /* CLR_CYAN */
    {170, 170, 170, 255}, /* CLR_GRAY */
    {85, 85, 85, 255},    /* no-color / dark gray */
    {255, 85, 85, 255},   /* CLR_ORANGE */
    {85, 255, 85, 255},   /* CLR_BRIGHT_GREEN */
    {255, 255, 85, 255},  /* CLR_YELLOW */
    {85, 85, 255, 255},   /* CLR_BRIGHT_BLUE */
    {255, 85, 255, 255},  /* CLR_BRIGHT_MAGENTA */
    {85, 255, 255, 255},  /* CLR_BRIGHT_CYAN */
    {255, 255, 255, 255}, /* CLR_WHITE */
};

/* Get (and cache) a texture for one colored character */
static SDL_Texture *
sdl2_char_texture(int ch, int color)
{
    Uint16 str[2];
    SDL_Surface *surf, *cell;
    SDL_Texture *tex;
    SDL_Rect dst;
    int minx, maxy, ascent;
    int ibm = SYMHANDLING(H_IBM);

    if (ch <= 0 || ch >= 256 || (!ibm && ch >= 128))
        return NULL;
    if (color < 0 || color >= 16)
        color = CLR_WHITE;
    if (sdl2_char_cache[ibm][color][ch])
        return sdl2_char_cache[ibm][color][ch];
    if (!sdl2_font || !sdl2_renderer)
        return NULL;

    str[0] = (Uint16) (ibm ? cp437[ch] : ch);
    str[1] = 0;
    surf = TTF_RenderUNICODE_Blended(sdl2_font, str, sdl2_palette[color]);
    if (!surf)
        return NULL;
    if (TTF_GlyphMetrics(sdl2_font, str[0], &minx, NULL, NULL, &maxy,
                         NULL) < 0) {
        SDL_FreeSurface(surf);
        return NULL;
    }
    cell = SDL_CreateRGBSurfaceWithFormat(0, sdl2_cell_w, sdl2_cell_h, 32,
                                          SDL_PIXELFORMAT_RGBA32);
    if (!cell) {
        SDL_FreeSurface(surf);
        return NULL;
    }
    /* Box-drawing glyphs extend above the font ascent; keep a shared baseline. */
    ascent = TTF_FontAscent(sdl2_font);
    dst.x = minx < 0 ? minx : 0;
    dst.y = sdl2_cell_h + TTF_FontDescent(sdl2_font)
            - (maxy > ascent ? maxy : ascent);
    dst.w = surf->w;
    dst.h = surf->h;
    SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_NONE);
    SDL_BlitSurface(surf, NULL, cell, &dst);
    tex = SDL_CreateTextureFromSurface(sdl2_renderer, cell);
    SDL_FreeSurface(cell);
    SDL_FreeSurface(surf);
    if (tex)
        sdl2_char_cache[ibm][color][ch] = tex;
    return tex;
}

/* Render all visible messages to the screen */
static void
sdl2_render_messages(void)
{
    int i, y;
    winid msgwin = WIN_ERR;

    if (!sdl2_renderer || !sdl2_font)
        return;

    /* Find the MESSAGE window */
    for (i = 0; i < MAX_SDL2_WINDOWS; i++) {
        if (sdl2_windows[i].used && sdl2_windows[i].type == NHW_MESSAGE) {
            msgwin = i;
            break;
        }
    }
    if (msgwin == WIN_ERR)
        return;

    /* Clear the message area (top portion) */
    SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
    SDL_Rect msg_area = {0, 0, WINDOW_WIDTH, MSG_AREA_HEIGHT};
    SDL_RenderFillRect(sdl2_renderer, &msg_area);

    /* Draw visible messages */
    y = 4;
    int start = sdl2_windows[msgwin].msg_count - VISIBLE_MESSAGES;
    if (start < 0) start = 0;

    for (i = start; i < sdl2_windows[msgwin].msg_count; i++) {
        if (sdl2_windows[msgwin].messages[i]
            && sdl2_windows[msgwin].messages[i][0] != '\0') {
            const char *clean = sdl2_sanitize_text(
                sdl2_windows[msgwin].messages[i]);
            if (clean[0] != '\0')
                sdl2_render_text_attr(clean, 4, y, CLR_WHITE,
                                      sdl2_windows[msgwin].msg_attrs[i]);
        }
        y += FONT_SIZE + 2;
    }
}

/* Full screen refresh */
static void
sdl2_refresh_screen(void)
{
    SDL_Color gray = {128, 128, 128, 255};

    if (!sdl2_renderer)
        return;

    /* Clear screen */
    SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
    SDL_RenderClear(sdl2_renderer);

    /* Render messages at top */
    sdl2_render_messages();

    /* Inline prompt line (getlin / yn) at the bottom of message area */
    if (sdl2_input_active) {
        SDL_Rect area = { 0, MSG_AREA_HEIGHT - sdl2_cell_h - 4,
                          WINDOW_WIDTH, sdl2_cell_h + 4 };
        SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
        SDL_RenderFillRect(sdl2_renderer, &area);
        sdl2_render_text_clr(sdl2_input_line, 4, area.y + 2, CLR_WHITE);
    }

    /* Render the map glyph buffer below the message area */
    {
        int mx, my;

        for (my = 0; my < ROWNO; my++) {
            for (mx = 0; mx < COLNO; mx++) {
                unsigned char ch = (unsigned char) sdl2_map_chars[my][mx];
                SDL_Texture *tex;

                if (!ch)
                    continue;
                if (sdl2_map_pets[my][mx]) {
                    SDL_Rect bg = { mx * sdl2_cell_w,
                                    MSG_AREA_HEIGHT + my * sdl2_cell_h,
                                    sdl2_cell_w, sdl2_cell_h };
                    SDL_SetRenderDrawColor(sdl2_renderer, 90, 20, 20, 255);
                    SDL_RenderFillRect(sdl2_renderer, &bg);
                }
                tex = sdl2_char_texture(ch, sdl2_map_colors[my][mx]);
                if (tex) {
                    SDL_Rect dst = { mx * sdl2_cell_w,
                                     MSG_AREA_HEIGHT + my * sdl2_cell_h,
                                     sdl2_cell_w, sdl2_cell_h };
                    SDL_RenderCopy(sdl2_renderer, tex, NULL, &dst);
                }
            }
        }
    }

    /* Render an NHW_TEXT / NHW_MENU overlay on top of the map */
    if (sdl2_overlay_wid != WIN_ERR && sdl2_overlay_wid >= 0
        && sdl2_overlay_wid < MAX_SDL2_WINDOWS
        && sdl2_windows[sdl2_overlay_wid].used) {
        sdl2_nhwindow *ow = &sdl2_windows[sdl2_overlay_wid];
        SDL_Rect ov = { 0, MSG_AREA_HEIGHT, WINDOW_WIDTH,
                        WINDOW_HEIGHT - MSG_AREA_HEIGHT };
        int i, y, line = 0, page = sdl2_overlay_page_lines();

        SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 220);
        SDL_RenderFillRect(sdl2_renderer, &ov);
        if (ow->type == NHW_MENU) {
            sdl2_render_menu(ow);
        } else {
            for (i = ow->menu_scroll; i < ow->msg_count && line < page;
                 i++, line++) {
                y = MSG_AREA_HEIGHT + 4 + line * (sdl2_cell_h + 2);
                sdl2_render_text_attr(ow->messages[i] ? ow->messages[i] : "",
                                      8, y, CLR_WHITE, ow->msg_attrs[i]);
            }
            if (ow->menu_scroll > 0 || ow->msg_count > ow->menu_scroll + page)
                sdl2_render_text_clr("-- more --", 8, sdl2_more_y(page),
                                     CLR_GRAY);
        }
    }

    /* Render status lines at the bottom, above the hint */
    {
        int i, y;

        for (i = 0; i < sdl2_status_count && i < MAX_STATUS_LINES; i++) {
            y = WINDOW_HEIGHT - (FONT_SIZE + 6)
                - (sdl2_status_count - i) * (sdl2_cell_h + 2);
            sdl2_render_text(sdl2_status_lines[i], 4, y);
        }
    }

    /* Render a status hint at the bottom */
    if (sdl2_font) {
        const char *hint = "NeoHack SDL2 - Use vi keys or arrows to move";
        SDL_Surface *surf = TTF_RenderText_Blended(sdl2_font, hint, gray);
        if (surf) {
            SDL_Texture *tex =
                SDL_CreateTextureFromSurface(sdl2_renderer, surf);
            if (tex) {
                SDL_Rect dst = {4, WINDOW_HEIGHT - FONT_SIZE - 6,
                                surf->w, surf->h};
                SDL_RenderCopy(sdl2_renderer, tex, NULL, &dst);
                SDL_DestroyTexture(tex);
            }
            SDL_FreeSurface(surf);
        }
    }

    /* Capture before Present invalidates the backbuffer. */
    /* Optional framebuffer dump for headless debugging:
     * set NH_SDL2_DUMP=1 to write the current frame to nh_frame.bmp */
    if (getenv("NH_SDL2_DUMP")) {
        SDL_Surface *ss = SDL_CreateRGBSurfaceWithFormat(
            0, WINDOW_WIDTH, WINDOW_HEIGHT, 32, SDL_PIXELFORMAT_RGBA32);
        if (ss) {
            if (SDL_RenderReadPixels(sdl2_renderer, NULL,
                                     ss->format->format, ss->pixels,
                                     ss->pitch) == 0) {
                if (getenv("NH_SDL2_DUMP_SEQ")
                    && (sdl2_overlay_wid != WIN_ERR
                        || sdl2_input_active)) {
                    static int dump_seq = 0;
                    char fn[64];

                    Snprintf(fn, sizeof fn, "nh_seq_%04d.bmp",
                             dump_seq++);
                    SDL_SaveBMP(ss, fn);
                } else {
                    SDL_SaveBMP(ss, "nh_frame.bmp");
                }
            }
            SDL_FreeSurface(ss);
        }
        /* also dump render state diagnostics */
        {
            int i, j, nmap = 0, nmsg = -1;
            FILE *df = fopen("nh_diag.txt", "w");

            for (i = 0; i < ROWNO; i++)
                for (j = 0; j < COLNO; j++)
                    if (sdl2_map_chars[i][j])
                        nmap++;
            for (i = 0; i < MAX_SDL2_WINDOWS; i++)
                if (sdl2_windows[i].used
                    && sdl2_windows[i].type == NHW_MESSAGE)
                    nmsg = sdl2_windows[i].msg_count;
            if (df) {
                fprintf(df, "overlay=%d status=%d nmap=%d nmsg=%d"
                        " sputs=%d mputs=%d\n",
                        (int) sdl2_overlay_wid, sdl2_status_count,
                        nmap, nmsg, sdl2_dbg_status_puts,
                        sdl2_dbg_msg_puts);
                fclose(df);
            }
        }
    }
    SDL_RenderPresent(sdl2_renderer);
}

/* Render a single line of text at a given position (used by raw_print, yn) */
/* Render one line of text with tty-style attributes */
static void
sdl2_render_text_attr(const char *text, int x, int y, int color, int attr)
{
    const char *clean;
    SDL_Surface *surf;
    SDL_Texture *tex;
    SDL_Rect dst;
    int fg = color;

    if (!sdl2_renderer || !sdl2_font || !text || !*text)
        return;
    if (fg < 0 || fg >= 16)
        fg = CLR_WHITE;
    if (attr & ATR_DIM)
        fg = NO_COLOR;

    clean = sdl2_sanitize_text(text);
    if (!clean[0])
        return;

    if (attr & (ATR_INVERSE | ATR_BLINK)) {
        SDL_Surface *probe =
            TTF_RenderText_Blended(sdl2_font, clean, sdl2_palette[fg]);
        if (probe) {
            SDL_Rect bg = {x, y, probe->w, probe->h};

            SDL_SetRenderDrawColor(sdl2_renderer, sdl2_palette[fg].r,
                                   sdl2_palette[fg].g, sdl2_palette[fg].b,
                                   255);
            SDL_RenderFillRect(sdl2_renderer, &bg);
            SDL_FreeSurface(probe);
        }
        fg = CLR_BLACK;
    }

    surf = TTF_RenderText_Blended(sdl2_font, clean, sdl2_palette[fg]);
    if (!surf)
        return;
    dst.x = x;
    dst.y = y;
    dst.w = surf->w;
    dst.h = surf->h;
    tex = SDL_CreateTextureFromSurface(sdl2_renderer, surf);
    if (tex) {
        SDL_RenderCopy(sdl2_renderer, tex, NULL, &dst);
        if (attr & ATR_BOLD) { /* fake bold: second pass offset 1px */
            dst.x = x + 1;
            SDL_RenderCopy(sdl2_renderer, tex, NULL, &dst);
        }
        SDL_DestroyTexture(tex);
    }
    if (attr & ATR_ULINE) {
        SDL_SetRenderDrawColor(sdl2_renderer, sdl2_palette[fg].r,
                               sdl2_palette[fg].g, sdl2_palette[fg].b, 255);
        dst.x = x;
        dst.y = y + surf->h - 1;
        dst.w = surf->w;
        dst.h = 1;
        SDL_RenderFillRect(sdl2_renderer, &dst);
    }
    SDL_FreeSurface(surf);
}

static void
sdl2_render_text_clr(const char *text, int x, int y, int color)
{
    sdl2_render_text_attr(text, x, y, color, ATR_NONE);
}

static void
sdl2_render_text(const char *text, int x, int y)
{
    sdl2_render_text_clr(text, x, y, CLR_WHITE);
}

/* Number of text lines that fit in the overlay area, leaving room for
 * the "-- more --" indicator above the status lines */
static int
sdl2_overlay_page_lines(void)
{
    int bottom = WINDOW_HEIGHT - (FONT_SIZE + 6)
                 - sdl2_status_count * (sdl2_cell_h + 2)
                 - (sdl2_cell_h + 2);
    int page = (bottom - MSG_AREA_HEIGHT - 4) / (sdl2_cell_h + 2);

    return (page > 1) ? page : 1;
}

/* Y position of the "-- more --" indicator: below the last overlay
 * line, but never underneath the status lines at the bottom */
static int
sdl2_more_y(int page)
{
    int y = MSG_AREA_HEIGHT + 4 + page * (sdl2_cell_h + 2);
    int status_top = WINDOW_HEIGHT - (FONT_SIZE + 6)
                     - sdl2_status_count * (sdl2_cell_h + 2);

    if (y > status_top - (sdl2_cell_h + 2))
        y = status_top - (sdl2_cell_h + 2);
    if (y < MSG_AREA_HEIGHT + 4)
        y = MSG_AREA_HEIGHT + 4;
    return y;
}

/* Render a menu window: prompt, visible entries, cursor and marks */
static void
sdl2_render_menu(sdl2_nhwindow *w)
{
    int page = sdl2_overlay_page_lines();
    int i, line = 0;
    char buf[BUFSZ];

    if (w->menu_prompt && w->menu_prompt[0]) {
        sdl2_render_text_clr(w->menu_prompt, 8,
                             MSG_AREA_HEIGHT + 4
                                 + line * (sdl2_cell_h + 2),
                             CLR_WHITE);
        line++;
        page--;
    }
    for (i = w->menu_scroll; i < w->menu_count && line < page; i++, line++) {
        struct sdl2_menu_entry *e = &w->menu_items[i];
        SDL_Rect row = { 4,
                         MSG_AREA_HEIGHT + 4 + line * (sdl2_cell_h + 2),
                         WINDOW_WIDTH - 8, sdl2_cell_h };

        if (e->letter && i == w->menu_cursor) {
            SDL_SetRenderDrawColor(sdl2_renderer, 70, 70, 70, 255);
            SDL_RenderFillRect(sdl2_renderer, &row);
        } else if (e->attr & ATR_INVERSE) {
            SDL_SetRenderDrawColor(sdl2_renderer, 40, 40, 40, 255);
            SDL_RenderFillRect(sdl2_renderer, &row);
        }
        if (e->letter) {
            char mark = ' ';

            if (w->menu_how == PICK_ANY)
                mark = e->selected ? '+' : '-';
            Snprintf(buf, sizeof buf, "%c %c - %s", mark, e->letter,
                     e->str ? e->str : "");
        } else {
            Snprintf(buf, sizeof buf, "  %s", e->str ? e->str : "");
        }
        sdl2_render_text_attr(buf, 8, row.y, e->clr, e->attr);
    }
    if (w->menu_scroll > 0 || w->menu_count > w->menu_scroll + page)
        sdl2_render_text_clr("-- more --", 8, sdl2_more_y(page),
                             CLR_GRAY);
}

/*==========================================================
 * SDL2 window_procs implementation
 *==========================================================*/

static void
sdl2_init_nhwindows(int *argc, char **argv)
{
    /* keep console log live for debugging (stdout is redirected) */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Initialize SDL2 */
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        iflags.window_inited = TRUE; /* let NH continue with fallback */
        return;
    }

    /* Initialize SDL_ttf */
    if (TTF_Init() < 0) {
        fprintf(stderr, "TTF_Init failed: %s\n", TTF_GetError());
        SDL_Quit();
        iflags.window_inited = TRUE;
        return;
    }

    /* Create window */
    sdl2_window = SDL_CreateWindow(
        "NeoHack",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WINDOW_WIDTH, WINDOW_HEIGHT,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!sdl2_window) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        TTF_Quit();
        SDL_Quit();
        iflags.window_inited = TRUE;
        return;
    }

    /* Create renderer */
    if (getenv("NH_SDL2_SOFTWARE")) {
        /* software renderer: framebuffer readback works headless */
        sdl2_renderer = SDL_CreateRenderer(sdl2_window, -1,
                                           SDL_RENDERER_SOFTWARE);
        sdl2_software_renderer = (sdl2_renderer != NULL);
    }
    if (!sdl2_renderer) {
        sdl2_renderer = SDL_CreateRenderer(
            sdl2_window, -1,
            SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    }
    if (!sdl2_renderer) {
        /* Fallback to software renderer */
        sdl2_renderer = SDL_CreateRenderer(sdl2_window, -1,
                                           SDL_RENDERER_SOFTWARE);
        sdl2_software_renderer = (sdl2_renderer != NULL);
    }
    if (!sdl2_renderer) {
        fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(sdl2_window);
        sdl2_window = NULL;
        TTF_Quit();
        SDL_Quit();
        iflags.window_inited = TRUE;
        return;
    }
    /* Keep a fixed logical layout; the window itself may be resized */
    SDL_RenderSetLogicalSize(sdl2_renderer, WINDOW_WIDTH, WINDOW_HEIGHT);
    if (sdl2_software_renderer) {
        /* SDL's software renderer does not survive window resizes
         * reliably; keep the window fixed in that case */
        SDL_SetWindowResizable(sdl2_window, SDL_FALSE);
    }

    /* Load font */
    sdl2_font = TTF_OpenFont(SDL2_FONT_PATH, FONT_SIZE);
    if (!sdl2_font) {
        fprintf(stderr, "TTF_OpenFont failed (%s): %s\n",
                SDL2_FONT_PATH, TTF_GetError());
        /* Continue without font - text will only print to console */
    } else {
        /* Measure one character cell for the map grid */
        TTF_SizeText(sdl2_font, "M", &sdl2_cell_w, &sdl2_cell_h);
        sdl2_cell_h = TTF_FontLineSkip(sdl2_font);
        if (sdl2_cell_w < 1)
            sdl2_cell_w = 8;
        if (sdl2_cell_h < 1)
            sdl2_cell_h = FONT_SIZE;
    }

    /* Enable text input for SDL_TEXTINPUT events */
    SDL_StartTextInput();

    /* Clear screen to black */
    SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
    SDL_RenderClear(sdl2_renderer);
    SDL_RenderPresent(sdl2_renderer);

    /* Initialize window slots */
    memset(sdl2_windows, 0, sizeof(sdl2_windows));

    sdl2_initialized = TRUE;
    iflags.window_inited = TRUE;
}

/* Show a PICK_ONE menu of names; returns chosen index, -2 for "Random"
 * (or ESC), -1 on failure */
static int
sdl2_run_choice_menu(const char *prompt, const char **names,
                     const boolean *allowed, int nnames)
{
    winid w;
    ANY_P id;
    MENU_ITEM_P *sel = NULL;
    int i, n, picked = -2;

    w = sdl2_create_nhwindow(NHW_MENU);
    if (w == WIN_ERR)
        return -1;
    sdl2_start_menu(w, PICK_ONE);
    for (i = 0; i < nnames; i++) {
        if (!allowed[i])
            continue;
        id.a_int = i + 1;
        sdl2_add_menu(w, NULL, &id, 0, 0, ATR_NONE, CLR_WHITE,
                      names[i], MENU_ITEMFLAGS_NONE);
    }
    id.a_int = -1;
    sdl2_add_menu(w, NULL, &id, 0, 0, ATR_NONE, CLR_WHITE, "Random",
                  MENU_ITEMFLAGS_NONE);
    sdl2_end_menu(w, prompt);
    n = sdl2_select_menu(w, PICK_ONE, &sel);
    if (n > 0 && sel) {
        picked = (sel[0].item.a_int < 0) ? -2 : sel[0].item.a_int - 1;
        free((genericptr_t) sel);
    }
    sdl2_destroy_nhwindow(w);
    return picked;
}

static void
sdl2_player_selection(void)
{
    const char *names[64];
    boolean allowed[64];
    int i, n, pick;

    if (flags.initrole < 0) {
        for (i = 0, n = 0; roles[i].name.m && n < 64; i++, n++) {
            allowed[n] = ok_role(i, flags.initrace, flags.initgend,
                                 flags.initalign);
            names[n] = roles[i].name.m;
        }
        pick = sdl2_run_choice_menu("Pick a role or race", names,
                                    allowed, n);
        if (pick >= 0)
            flags.initrole = pick;
    }
    if (flags.initrace < 0) {
        for (i = 0, n = 0; races[i].noun && n < 64; i++, n++) {
            allowed[n] = ok_race(flags.initrole, i, flags.initgend,
                                 flags.initalign);
            names[n] = races[i].noun;
        }
        pick = sdl2_run_choice_menu("Pick a race", names, allowed, n);
        if (pick >= 0)
            flags.initrace = pick;
    }
    if (flags.initgend < 0) {
        for (i = 0; i < ROLE_GENDERS; i++) {
            allowed[i] = ok_gend(flags.initrole, flags.initrace, i,
                                 flags.initalign);
            names[i] = genders[i].adj;
        }
        pick = sdl2_run_choice_menu("Pick a gender", names, allowed,
                                    ROLE_GENDERS);
        if (pick >= 0)
            flags.initgend = pick;
    }
    if (flags.initalign < 0) {
        for (i = 0; i < ROLE_ALIGNS; i++) {
            allowed[i] = ok_align(flags.initrole, flags.initrace,
                                  flags.initgend, i);
            names[i] = aligns[i].adj;
        }
        pick = sdl2_run_choice_menu("Pick an alignment", names, allowed,
                                    ROLE_ALIGNS);
        if (pick >= 0)
            flags.initalign = pick;
    }
    /* ESC or missing entries fall back to random, as the core expects */
    if (flags.initrole < 0)
        flags.initrole = randrole(FALSE);
    if (flags.initrace < 0)
        flags.initrace = randrace(flags.initrole);
    if (flags.initgend < 0)
        flags.initgend = randgend(flags.initrole, flags.initrace);
    if (flags.initalign < 0)
        flags.initalign = randalign(flags.initrole, flags.initrace);
}

static void
sdl2_askname(void)
{
    char buf[BUFSZ];
    char prompt[BUFSZ];

    Snprintf(prompt, sizeof prompt, "Who are you? [%s]",
             svp.plname[0] ? svp.plname : "Player");
    sdl2_getlin(prompt, buf);
    if (buf[0] && buf[0] != '\033')
        Strcpy(svp.plname, buf);
    else if (!svp.plname[0])
        Strcpy(svp.plname, "Player");
}

static void
sdl2_get_nh_event(void)
{
    /* Process pending SDL events without blocking */
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            /* User closed the window */
            done(QUIT);
        }
    }
}

static void
sdl2_exit_nhwindows(const char *str)
{
    int i, j;

    if (str && *str) {
        if (sdl2_initialized && sdl2_font) {
            /* Display exit message */
            sdl2_render_text(str, 4, WINDOW_HEIGHT / 2);
            SDL_RenderPresent(sdl2_renderer);
            SDL_Delay(1000);
        } else {
            printf("%s\n", str);
        }
    }

    /* Free message buffers */
    for (i = 0; i < MAX_SDL2_WINDOWS; i++) {
        if (sdl2_windows[i].used) {
            for (j = 0; j < sdl2_windows[i].msg_count; j++) {
                if (sdl2_windows[i].messages[j]) {
                    free(sdl2_windows[i].messages[j]);
                    sdl2_windows[i].messages[j] = NULL;
                }
            }
            sdl2_windows[i].used = FALSE;
        }
    }

    /* Clean up SDL2 */
    SDL_StopTextInput();

    if (sdl2_font) {
        TTF_CloseFont(sdl2_font);
        sdl2_font = NULL;
    }
    TTF_Quit();

    /* Free cached character textures before destroying the renderer */
    {
        int ibm, c, ch;

        for (ibm = 0; ibm < 2; ibm++)
            for (c = 0; c < 16; c++)
                for (ch = 1; ch < 256; ch++)
                    if (sdl2_char_cache[ibm][c][ch]) {
                        SDL_DestroyTexture(sdl2_char_cache[ibm][c][ch]);
                        sdl2_char_cache[ibm][c][ch] = NULL;
                    }
    }

    if (sdl2_renderer) {
        SDL_DestroyRenderer(sdl2_renderer);
        sdl2_renderer = NULL;
    }
    if (sdl2_window) {
        SDL_DestroyWindow(sdl2_window);
        sdl2_window = NULL;
    }
    SDL_Quit();

    sdl2_initialized = FALSE;
    iflags.window_inited = FALSE;
}

static void
sdl2_suspend_nhwindows(const char *str)
{
    /* no-op */
}

static void
sdl2_resume_nhwindows(void)
{
    /* no-op */
}

static winid
sdl2_create_nhwindow(int type)
{
    int i;

    for (i = 0; i < MAX_SDL2_WINDOWS; i++) {
        if (!sdl2_windows[i].used) {
            memset(&sdl2_windows[i], 0, sizeof(sdl2_nhwindow));
            sdl2_windows[i].type = type;
            sdl2_windows[i].used = TRUE;
            sdl2_windows[i].msg_count = 0;
            return (winid) i;
        }
    }
    /* No free slots */
    return WIN_ERR;
}

static void
sdl2_clear_nhwindow(winid wid)
{
    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used)
        return;

    switch (sdl2_windows[wid].type) {
    case NHW_MESSAGE:
        /* Do NOT clear message history - messages should persist so the
         * screen is never blank.  The game will scroll them away naturally. */
        break;
    case NHW_MAP:
        /* Wipe the glyph buffer so stale cells don't linger */
        memset(sdl2_map_chars, 0, sizeof(sdl2_map_chars));
        memset(sdl2_map_colors, 0, sizeof(sdl2_map_colors));
        memset(sdl2_map_pets, 0, sizeof(sdl2_map_pets));
        break;
    case NHW_STATUS:
        sdl2_status_count = 0;
        break;
    case NHW_MENU:
        sdl2_windows[wid].menu_count = 0;
        sdl2_windows[wid].menu_scroll = 0;
        sdl2_windows[wid].menu_cursor = 0;
        break;
    case NHW_TEXT:
        sdl2_windows[wid].menu_scroll = 0;
        break;
    default:
        break;
    }
}

static void
sdl2_display_nhwindow(winid wid, boolean blocking)
{
    if (!sdl2_initialized)
        return;

    /* MENU windows are interactive: showing one runs the selection loop */
    if (wid >= 0 && wid < MAX_SDL2_WINDOWS && sdl2_windows[wid].used
        && sdl2_windows[wid].type == NHW_MENU) {
        if (blocking) {
            MENU_ITEM_P *list = NULL;
            int n = sdl2_select_menu(wid, PICK_NONE, &list);

            if (n > 0 && list)
                free((genericptr_t) list);
        } else {
            sdl2_refresh_screen();
        }
        return;
    }

    /* TEXT windows page through their lines */
    if (wid >= 0 && wid < MAX_SDL2_WINDOWS && sdl2_windows[wid].used
        && sdl2_windows[wid].type == NHW_TEXT) {
        sdl2_nhwindow *w = &sdl2_windows[wid];
        int page = sdl2_overlay_page_lines();
        int ch;

        w->menu_scroll = 0;
        sdl2_overlay_wid = wid;
        sdl2_menu_active = TRUE; /* arrow/page keys page the text */
        sdl2_refresh_screen();
        if (blocking) {
            for (;;) {
                ch = sdl2_nhgetch();
                if (ch == '\033' || ch == 'q')
                    break;
                if (ch == 'b' || ch == SDL2K_PGUP || ch == SDL2K_UP) {
                    w->menu_scroll -= (ch == SDL2K_UP) ? 1 : page;
                    if (w->menu_scroll < 0)
                        w->menu_scroll = 0;
                    sdl2_refresh_screen();
                    continue;
                }
                if (w->menu_scroll + page >= w->msg_count)
                    break; /* last page: any other key closes */
                w->menu_scroll += (ch == SDL2K_DOWN) ? 1 : page;
                sdl2_refresh_screen();
            }
        }
        sdl2_overlay_wid = WIN_ERR;
        sdl2_menu_active = FALSE;
        sdl2_refresh_screen();
        return;
    }

    sdl2_refresh_screen();

    if (blocking) {
        /* Block on a real keypress; sdl2_nhgetch uses SDL_WaitEvent
         * which keeps the window responsive. */
        (void) sdl2_nhgetch();
    }
}

static void
sdl2_destroy_nhwindow(winid wid)
{
    int i;

    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used)
        return;

    /* Free messages */
    for (i = 0; i < sdl2_windows[wid].msg_count; i++) {
        if (sdl2_windows[wid].messages[i]) {
            free(sdl2_windows[wid].messages[i]);
            sdl2_windows[wid].messages[i] = NULL;
        }
    }
    /* Free menu entries */
    for (i = 0; i < sdl2_windows[wid].menu_count; i++) {
        if (sdl2_windows[wid].menu_items[i].str) {
            free(sdl2_windows[wid].menu_items[i].str);
            sdl2_windows[wid].menu_items[i].str = NULL;
        }
    }
    if (sdl2_windows[wid].menu_items) {
        free(sdl2_windows[wid].menu_items);
        sdl2_windows[wid].menu_items = NULL;
    }
    sdl2_windows[wid].menu_count = sdl2_windows[wid].menu_alloc = 0;
    if (sdl2_windows[wid].menu_prompt) {
        free(sdl2_windows[wid].menu_prompt);
        sdl2_windows[wid].menu_prompt = NULL;
    }
    if (sdl2_overlay_wid == wid)
        sdl2_overlay_wid = WIN_ERR;
    sdl2_windows[wid].used = FALSE;
}

static void
sdl2_curs(winid wid, int x, int y)
{
    /* status lines are positioned by the core via curs(); track the
     * row so consecutive putstr() calls land on the right line */
    if (wid >= 0 && wid < MAX_SDL2_WINDOWS && sdl2_windows[wid].used
        && sdl2_windows[wid].type == NHW_STATUS) {
        if (y >= 0 && y < MAX_STATUS_LINES)
            sdl2_status_row = y;
    }
}

static void
sdl2_putstr(winid wid, int attr, const char *str)
{
    if (!str)
        return;

    /* Fallback: always print to console as well */
    printf("%s\n", str);

    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used)
        return;

    if (!sdl2_initialized || !sdl2_font)
        return;

    /* Status lines render at the bottom instead of the message list */
    if (sdl2_windows[wid].type == NHW_STATUS) {
        int row = sdl2_status_row;

        sdl2_dbg_status_puts++;
        strncpy(sdl2_status_lines[row], str, BUFSZ - 1);
        sdl2_status_lines[row][BUFSZ - 1] = '\0';
        if (row + 1 > sdl2_status_count)
            sdl2_status_count = row + 1;
        sdl2_refresh_screen();
        return;
    }

    /* Store message in buffer */
    if (sdl2_windows[wid].type == NHW_MESSAGE)
        sdl2_dbg_msg_puts++;
    if (sdl2_windows[wid].msg_count >= MAX_MESSAGES) {
        /* Scroll: discard oldest message */
        if (sdl2_windows[wid].messages[0])
            free(sdl2_windows[wid].messages[0]);
        memmove(&sdl2_windows[wid].messages[0],
                &sdl2_windows[wid].messages[1],
                (MAX_MESSAGES - 1) * sizeof(char *));
        memmove(&sdl2_windows[wid].msg_attrs[0],
                &sdl2_windows[wid].msg_attrs[1],
                (MAX_MESSAGES - 1) * sizeof(int));
        sdl2_windows[wid].msg_count = MAX_MESSAGES - 1;
    }

    sdl2_windows[wid].messages[sdl2_windows[wid].msg_count] =
        dupstr(str);
    sdl2_windows[wid].msg_attrs[sdl2_windows[wid].msg_count] = attr;
    sdl2_windows[wid].msg_count++;

    /* Refresh display */
    sdl2_refresh_screen();
}

static void
sdl2_putmixed(winid wid, int attr, const char *str)
{
    char buf[BUFSZ];

    /* decode \GXXXXNNNN glyph escapes (e.g. the gold field) */
    decode_mixed(buf, str);
    sdl2_putstr(wid, attr, buf);
}

static void
sdl2_display_file(const char *fname, boolean complain)
{
    FILE *fp;
    char buf[BUFSZ];
    winid w;

    fp = fopen_datafile(fname, RDTMODE, DATAPREFIX);
    if (!fp) {
        if (complain)
            pline("Cannot open %s.", fname);
        return;
    }
    w = sdl2_create_nhwindow(NHW_TEXT);
    if (w == WIN_ERR) {
        fclose(fp);
        return;
    }
    while (fgets(buf, sizeof buf, fp)) {
        size_t len = strlen(buf);

        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
            buf[--len] = '\0';
        sdl2_putstr(w, 0, buf);
    }
    fclose(fp);
    sdl2_display_nhwindow(w, TRUE);
    sdl2_destroy_nhwindow(w);
}

static void
sdl2_menu_free_entries(sdl2_nhwindow *w)
{
    int i;

    for (i = 0; i < w->menu_count; i++) {
        if (w->menu_items[i].str)
            free(w->menu_items[i].str);
    }
    w->menu_count = 0;
    w->menu_cursor = 0;
    w->menu_scroll = 0;
}

static void
sdl2_start_menu(winid wid, unsigned long mbehavior)
{
    sdl2_nhwindow *w;

    nhUse(mbehavior);
    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used
        || sdl2_windows[wid].type != NHW_MENU)
        return;
    w = &sdl2_windows[wid];
    sdl2_menu_free_entries(w);
    w->menu_how = PICK_NONE;
    w->menu_next_letter = 'a';
    if (w->menu_prompt) {
        free(w->menu_prompt);
        w->menu_prompt = NULL;
    }
}

static void
sdl2_add_menu(winid wid, const glyph_info *glyphinfo,
              const ANY_P *identifier, char accelerator,
              char groupacc, int attr, int clr,
              const char *str, unsigned int itemflags)
{
    sdl2_nhwindow *w;
    struct sdl2_menu_entry *e;

    nhUse(glyphinfo);
    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used
        || sdl2_windows[wid].type != NHW_MENU)
        return;
    w = &sdl2_windows[wid];
    if (w->menu_count >= w->menu_alloc) {
        int na = w->menu_alloc ? w->menu_alloc * 2 : 32;
        struct sdl2_menu_entry *ni =
            (struct sdl2_menu_entry *) alloc((unsigned) na
                                             * (unsigned) sizeof *ni);

        if (w->menu_items) {
            (void) memcpy(ni, w->menu_items,
                          (size_t) w->menu_count * sizeof *ni);
            free(w->menu_items);
        }
        w->menu_items = ni;
        w->menu_alloc = na;
    }
    e = &w->menu_items[w->menu_count++];
    if (identifier)
        e->ident = *identifier;
    else
        e->ident.a_int = 0;
    e->groupacc = groupacc;
    e->attr = attr;
    e->clr = (clr >= 0 && clr < 16) ? clr : CLR_WHITE;
    e->str = dupstr(str ? str : "");
    e->itemflags = itemflags;
    e->selected = (itemflags & MENU_ITEMFLAGS_SELECTED) != 0;
    if (e->ident.a_int != 0) {
        if (accelerator) {
            e->letter = accelerator;
            if (accelerator >= w->menu_next_letter
                && w->menu_next_letter <= 'z')
                w->menu_next_letter = (char) (accelerator + 1);
        } else {
            e->letter = w->menu_next_letter++;
            if (w->menu_next_letter == 'z' + 1)
                w->menu_next_letter = 'A';
        }
    } else {
        e->letter = 0; /* header / non-selectable line */
    }
}

static void
sdl2_end_menu(winid wid, const char *prompt)
{
    sdl2_nhwindow *w;

    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used
        || sdl2_windows[wid].type != NHW_MENU)
        return;
    w = &sdl2_windows[wid];
    if (w->menu_prompt) {
        free(w->menu_prompt);
        w->menu_prompt = NULL;
    }
    if (prompt && *prompt)
        w->menu_prompt = dupstr(prompt);
}

static boolean
sdl2_menu_has_selectable(sdl2_nhwindow *w)
{
    int i;

    for (i = 0; i < w->menu_count; i++)
        if (w->menu_items[i].letter)
            return TRUE;
    return FALSE;
}

static int
sdl2_select_menu(winid wid, int how, MENU_ITEM_P **menu_list)
{
    sdl2_nhwindow *w;
    MENU_ITEM_P *list = NULL;
    int ch, i, k, nsel = 0, page;

    *menu_list = NULL;
    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used
        || sdl2_windows[wid].type != NHW_MENU)
        return -1;
    w = &sdl2_windows[wid];
    w->menu_how = how;
    w->menu_scroll = 0;
    /* start the cursor on the first selectable entry, not a header */
    w->menu_cursor = 0;
    for (i = 0; i < w->menu_count; i++)
        if (w->menu_items[i].letter) {
            w->menu_cursor = i;
            break;
        }
    page = sdl2_overlay_page_lines() - (w->menu_prompt ? 1 : 0);
    if (page < 1)
        page = 1;

    sdl2_overlay_wid = wid;
    sdl2_menu_active = TRUE;
    sdl2_refresh_screen();

    for (;;) {
        ch = sdl2_nhgetch();
        if (ch == '\033') {
            sdl2_menu_active = FALSE;
            sdl2_overlay_wid = WIN_ERR;
            sdl2_refresh_screen();
            return -1;
        }
        if (ch == '\r' || ch == '\n') {
            if (how == PICK_ONE) {
                if (w->menu_count
                    && w->menu_items[w->menu_cursor].letter) {
                    nsel = 1;
                    list = (MENU_ITEM_P *) alloc(sizeof *list);
                    list[0].item = w->menu_items[w->menu_cursor].ident;
                    list[0].count = -1L;
                    list[0].itemflags = 0;
                }
            } else if (how == PICK_ANY) {
                for (i = 0; i < w->menu_count; i++)
                    if (w->menu_items[i].letter
                        && w->menu_items[i].selected)
                        nsel++;
                if (nsel) {
                    list = (MENU_ITEM_P *) alloc((unsigned) nsel
                                                 * (unsigned) sizeof *list);
                    for (i = 0, k = 0; i < w->menu_count; i++)
                        if (w->menu_items[i].letter
                            && w->menu_items[i].selected) {
                            list[k].item = w->menu_items[i].ident;
                            list[k].count = -1L;
                            list[k].itemflags = 0;
                            k++;
                        }
                }
            }
            break;
        }
        if (ch == ' ' && !sdl2_menu_has_selectable(w)) {
            /* text-only menu: space pages, last page closes */
            if (w->menu_scroll + page < w->menu_count)
                w->menu_scroll += page;
            else
                break;
            sdl2_refresh_screen();
            continue;
        }
        if (ch == 14 || ch == 16) { /* ctrl-n / ctrl-p: move cursor */
            w->menu_cursor += (ch == 14) ? 1 : -1;
        } else if (ch == SDL2K_UP || ch == SDL2K_DOWN || ch == SDL2K_PGUP
                   || ch == SDL2K_PGDN || ch == SDL2K_HOME
                   || ch == SDL2K_END) {
            if (ch == SDL2K_UP)
                w->menu_cursor--;
            else if (ch == SDL2K_DOWN)
                w->menu_cursor++;
            else if (ch == SDL2K_PGUP)
                w->menu_cursor -= page;
            else if (ch == SDL2K_PGDN)
                w->menu_cursor += page;
            else if (ch == SDL2K_HOME)
                w->menu_cursor = 0;
            else
                w->menu_cursor = w->menu_count - 1;
        } else if (ch >= 32 && ch < 127) {
            int picked = -1;

            for (i = 0; i < w->menu_count; i++)
                if (w->menu_items[i].letter == (char) ch) {
                    picked = i;
                    break;
                }
            if (picked >= 0) {
                if (how == PICK_ONE) {
                    nsel = 1;
                    list = (MENU_ITEM_P *) alloc(sizeof *list);
                    list[0].item = w->menu_items[picked].ident;
                    list[0].count = -1L;
                    list[0].itemflags = 0;
                    break;
                }
                if (how == PICK_ANY) {
                    w->menu_items[picked].selected =
                        !w->menu_items[picked].selected;
                    w->menu_cursor = picked;
                }
            }
        }
        if (ch == 14 || ch == 16 || ch == SDL2K_UP || ch == SDL2K_DOWN
            || ch == SDL2K_PGUP || ch == SDL2K_PGDN || ch == SDL2K_HOME
            || ch == SDL2K_END) {
            if (w->menu_cursor < 0)
                w->menu_cursor = 0;
            if (w->menu_cursor >= w->menu_count)
                w->menu_cursor = w->menu_count - 1;
            if (w->menu_cursor < w->menu_scroll)
                w->menu_scroll = w->menu_cursor;
            if (w->menu_cursor >= w->menu_scroll + page)
                w->menu_scroll = w->menu_cursor - page + 1;
        }
        sdl2_refresh_screen();
    }
    sdl2_menu_active = FALSE;
    sdl2_overlay_wid = WIN_ERR;
    sdl2_refresh_screen();
    *menu_list = list;
    return nsel;
}

static char
sdl2_message_menu(char let, int how, const char *mesg)
{
    int ch;

    nhUse(let);
    nhUse(how);
    if (mesg && *mesg) {
        if (WIN_MESSAGE != WIN_ERR
            && sdl2_windows[WIN_MESSAGE].used)
            sdl2_putstr(WIN_MESSAGE, ATR_NONE, mesg);
        else
            sdl2_raw_print(mesg);
    }
    ch = sdl2_nhgetch();
    return (ch == '\033') ? '\033' : (char) ch;
}

static void
sdl2_mark_synch(void)
{
    /* no-op */
}

static void
sdl2_wait_synch(void)
{
    /* no-op */
}

#ifdef CLIPPING
static void
sdl2_cliparound(int x, int y)
{
    /* no-op */
}
#endif

#ifdef POSITIONBAR
static void
sdl2_update_positionbar(char *features)
{
    /* no-op */
}
#endif

static void
sdl2_print_glyph(winid wid, coordxy x, coordxy y,
                 const glyph_info *glyphinfo,
                 const glyph_info *bkglyphinfo)
{
    nhUse(wid);
    nhUse(bkglyphinfo);

    if (!glyphinfo || x < 0 || x >= COLNO || y < 0 || y >= ROWNO)
        return;

    sdl2_map_chars[y][x] = (char) glyphinfo->ttychar;
    sdl2_map_colors[y][x] = glyphinfo->gm.sym.color;
    sdl2_map_pets[y][x] =
        (iflags.hilite_pet && glyph_is_pet(glyphinfo->glyph)) ? TRUE : FALSE;
}

static void
sdl2_raw_print(const char *str)
{
    if (!str)
        return;

    if (sdl2_initialized && sdl2_font && sdl2_renderer) {
        /* Render in the SDL window */
        /* Use a position in the middle-lower area for raw messages */
        SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
        SDL_Rect area = {0, MSG_AREA_HEIGHT + 4, WINDOW_WIDTH, FONT_SIZE + 4};
        SDL_RenderFillRect(sdl2_renderer, &area);
        sdl2_render_text(str, 4, MSG_AREA_HEIGHT + 4);
        SDL_RenderPresent(sdl2_renderer);
    }
    /* Always print to console too */
    printf("%s\n", str);
}

static void
sdl2_raw_print_bold(const char *str)
{
    if (!str)
        return;

    if (sdl2_initialized && sdl2_font && sdl2_renderer) {
        SDL_SetRenderDrawColor(sdl2_renderer, 0, 0, 0, 255);
        SDL_Rect area = {0, MSG_AREA_HEIGHT + 4, WINDOW_WIDTH, FONT_SIZE + 4};
        SDL_RenderFillRect(sdl2_renderer, &area);
        sdl2_render_text(str, 4, MSG_AREA_HEIGHT + 4);
        SDL_RenderPresent(sdl2_renderer);
    }
    printf("[BOLD] %s\n", str);
}

/* Translate window pixel coordinates (mouse events, script clicks)
 * into the fixed logical render space */
static void
sdl2_to_logical(int wx, int wy, int *lx, int *ly)
{
    float fx = (float) wx, fy = (float) wy;

    if (sdl2_renderer)
        SDL_RenderWindowToLogical(sdl2_renderer, wx, wy, &fx, &fy);
    *lx = (int) fx;
    *ly = (int) fy;
}

/* Translate a left mouse click over the map into a movement command:
 * clicking a cell adjacent to the hero moves that way, clicking the
 * hero's own cell waits.  Returns 0 for clicks that are not adjacent
 * (those are targeting clicks, handled by nh_poskey). */
static int
sdl2_click_char(int px, int py)
{
    coordxy cx, cy, dx, dy;

    if (!sdl2_initialized || py < MSG_AREA_HEIGHT)
        return 0;
    cx = (coordxy) (px / sdl2_cell_w);
    cy = (coordxy) ((py - MSG_AREA_HEIGHT) / sdl2_cell_h);
    if (cx < 0 || cx >= COLNO || cy < 0 || cy >= ROWNO)
        return 0;
    dx = cx - u.ux;
    dy = cy - u.uy;
    if (dx < -1 || dx > 1 || dy < -1 || dy > 1)
        return 0;
    if (!dx && !dy)
        return '.';
    if (dy < 0)
        return (dx < 0) ? 'y' : (dx > 0) ? 'u' : 'k';
    if (dy > 0)
        return (dx < 0) ? 'b' : (dx > 0) ? 'n' : 'j';
    return (dx < 0) ? 'h' : 'l';
}

/* Headless scripting: nh_keys.txt holds one key token per line.
 * A single-character line sends that character; the names ENTER, ESC,
 * SPACE, BACKSPACE, UP, DOWN, LEFT, RIGHT, PGUP, PGDN, HOME, END and
 * CTRL-x are understood, and "M:<x> <y>" injects a left mouse click at
 * window pixels (x, y).  Returns 0 with *ch set for key tokens, 1 with
 * *px/*py set for mouse tokens, -1 at end of file; unknown lines and
 * page keys outside menus are skipped. */
static int
sdl2_script_token(int *a, int *b)
{
    static FILE *kf = NULL;
    char line[64];
    size_t len;

    if (!kf)
        kf = fopen("nh_keys.txt", "r");
    if (!kf)
        return -1;
    for (;;) {
        if (!fgets(line, sizeof line, kf))
            return -1;
        len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (!len)
            continue;
        if (len == 1) {
            *a = (unsigned char) line[0];
            return 0;
        }
        if (!strncmp(line, "M:", 2)
            && sscanf(line + 2, "%d %d", a, b) == 2)
            return 1;
        if (!strcmp(line, "ENTER")) { *a = '\r'; return 0; }
        if (!strcmp(line, "ESC")) { *a = '\033'; return 0; }
        if (!strcmp(line, "SPACE")) { *a = ' '; return 0; }
        if (!strcmp(line, "BACKSPACE")) { *a = '\b'; return 0; }
        if (!strcmp(line, "UP")) {
            *a = sdl2_menu_active ? SDL2K_UP : 'k';
            return 0;
        }
        if (!strcmp(line, "DOWN")) {
            *a = sdl2_menu_active ? SDL2K_DOWN : 'j';
            return 0;
        }
        if (!strcmp(line, "LEFT")) { *a = 'h'; return 0; }
        if (!strcmp(line, "RIGHT")) { *a = 'l'; return 0; }
        if (!strcmp(line, "PGUP") && sdl2_menu_active) {
            *a = SDL2K_PGUP;
            return 0;
        }
        if (!strcmp(line, "PGDN") && sdl2_menu_active) {
            *a = SDL2K_PGDN;
            return 0;
        }
        if (!strcmp(line, "HOME") && sdl2_menu_active) {
            *a = SDL2K_HOME;
            return 0;
        }
        if (!strcmp(line, "END") && sdl2_menu_active) {
            *a = SDL2K_END;
            return 0;
        }
        if (len == 6 && !strncmp(line, "CTRL-", 5)
            && line[5] >= 'A' && line[5] <= 'Z') {
            *a = (line[5] - 'A') + 1;
            return 0;
        }
        if (len == 6 && !strncmp(line, "CTRL-", 5)
            && line[5] >= 'a' && line[5] <= 'z') {
            *a = (line[5] - 'a') + 1;
            return 0;
        }
        /* unknown token: skip */
    }
}

/* Block for the next real SDL event.  Returns a key code, or 0 with
 * *click set and *mx/*my filled for a left mouse button press. */
static int
sdl2_event_next(int *mx, int *my, boolean *click)
{
    SDL_Event event;

    *click = FALSE;
    while (SDL_WaitEvent(&event)) {
        switch (event.type) {
        case SDL_QUIT:
            hangup(0);
            return '\033';

        case SDL_WINDOWEVENT:
            if (event.window.event == SDL_WINDOWEVENT_EXPOSED
                || event.window.event == SDL_WINDOWEVENT_RESIZED
                || event.window.event == SDL_WINDOWEVENT_SHOWN) {
                sdl2_refresh_screen();
            }
            break;

        case SDL_MOUSEBUTTONDOWN:
            if (event.button.button == SDL_BUTTON_LEFT) {
                *click = TRUE;
                sdl2_to_logical(event.button.x, event.button.y, mx, my);
                return 0;
            }
            break;

        case SDL_TEXTINPUT:
            /* SDL_TEXTINPUT gives us proper characters with shift etc. */
            if (event.text.text[0] != '\0') {
                unsigned char c = (unsigned char) event.text.text[0];
                if (c >= 32 && c < 127)
                    return (int)c;
            }
            break;

        case SDL_KEYDOWN: {
            SDL_Keycode sym = event.key.keysym.sym;
            Uint16 mod = event.key.keysym.mod;

            /* Ctrl+letter combinations (must check before TEXTINPUT
             * would eat the key) */
            if ((mod & KMOD_CTRL) && sym >= SDLK_a && sym <= SDLK_z) {
                return (sym - SDLK_a) + 1; /* Ctrl-A=1 ... Ctrl-Z=26 */
            }

            /* Handle special keys that don't generate TEXTINPUT */
            switch (sym) {
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
                return '\r';
            case SDLK_ESCAPE:
                return '\033';
            case SDLK_BACKSPACE:
                return '\b';
            case SDLK_TAB:
                return '\t';
            /* Arrow keys: navigate menus, else vi movement */
            case SDLK_UP:
                return sdl2_menu_active ? SDL2K_UP : 'k';
            case SDLK_DOWN:
                return sdl2_menu_active ? SDL2K_DOWN : 'j';
            case SDLK_LEFT:  return 'h';
            case SDLK_RIGHT: return 'l';
            case SDLK_PAGEUP:
                if (sdl2_menu_active)
                    return SDL2K_PGUP;
                break;
            case SDLK_PAGEDOWN:
                if (sdl2_menu_active)
                    return SDL2K_PGDN;
                break;
            case SDLK_HOME:
                if (sdl2_menu_active)
                    return SDL2K_HOME;
                break;
            case SDLK_END:
                if (sdl2_menu_active)
                    return SDL2K_END;
                break;
            /* Numpad directions */
            case SDLK_KP_8:  return 'k';
            case SDLK_KP_2:  return 'j';
            case SDLK_KP_4:  return 'h';
            case SDLK_KP_6:  return 'l';
            case SDLK_KP_7:  return 'y';
            case SDLK_KP_9:  return 'u';
            case SDLK_KP_1:  return 'b';
            case SDLK_KP_3:  return 'n';
            case SDLK_KP_5:  return '.';
            default:
                break;
            }
            break;
        }
        }
    }
    return '\033';
}

static int
sdl2_nhgetch(void)
{
    int mx, my, a, b, ch, t;
    boolean click;

    /* Headless scripting: consume key tokens from nh_keys.txt before
     * touching SDL. */
    if (getenv("NH_SCRIPT_KEYS")) {
        for (;;) {
            t = sdl2_script_token(&a, &b);
            if (t < 0)
                break;
            if (t == 1) {
                int lx, ly;

                sdl2_to_logical(a, b, &lx, &ly);
                ch = sdl2_click_char(lx, ly);
                if (ch)
                    return ch;
                continue; /* non-adjacent click: ignore, next token */
            }
            if (a)
                return a;
        }
    }

    if (!sdl2_initialized) {
        /* Fallback to console */
        return getchar();
    }

    /* Ensure text input is active (may have been stopped elsewhere) */
    if (!SDL_IsTextInputActive())
        SDL_StartTextInput();

    /* Make sure the latest frame is on screen before we block. */
    sdl2_refresh_screen();

    /* SDL_WaitEvent properly pumps the OS message queue while
     * blocking, so the window stays responsive on Windows. */
    for (;;) {
        ch = sdl2_event_next(&mx, &my, &click);
        if (!click)
            return ch;
        /* Ignore movement clicks while menus or prompts are up */
        if (sdl2_overlay_wid != WIN_ERR || sdl2_input_active)
            continue;
        ch = sdl2_click_char(mx, my);
        if (ch)
            return ch;
    }
}

static int
sdl2_nh_poskey(coordxy *x, coordxy *y, int *mod)
{
    int mx, my, a, b, ch, t;
    boolean click;
    coordxy cx, cy;

    *x = 0;
    *y = 0;
    *mod = 0;

    if (getenv("NH_SCRIPT_KEYS")) {
        for (;;) {
            t = sdl2_script_token(&a, &b);
            if (t < 0)
                break;
            if (t == 1) {
                int lx, ly;

                sdl2_to_logical(a, b, &lx, &ly);
                if (ly >= MSG_AREA_HEIGHT) {
                    cx = (coordxy) (lx / sdl2_cell_w);
                    cy = (coordxy) ((ly - MSG_AREA_HEIGHT) / sdl2_cell_h);
                    if (cx >= 0 && cx < COLNO && cy >= 0 && cy < ROWNO) {
                        *x = cx;
                        *y = cy;
                        *mod = CLICK_1;
                        return 0;
                    }
                }
                continue;
            }
            if (a)
                return a;
        }
    }

    if (!sdl2_initialized)
        return getchar();
    if (!SDL_IsTextInputActive())
        SDL_StartTextInput();
    sdl2_refresh_screen();

    for (;;) {
        ch = sdl2_event_next(&mx, &my, &click);
        if (!click)
            return ch;
        if (my >= MSG_AREA_HEIGHT) {
            cx = (coordxy) (mx / sdl2_cell_w);
            cy = (coordxy) ((my - MSG_AREA_HEIGHT) / sdl2_cell_h);
            if (cx >= 0 && cx < COLNO && cy >= 0 && cy < ROWNO) {
                *x = cx;
                *y = cy;
                *mod = CLICK_1;
                return 0;
            }
        }
    }
}

static void
sdl2_nhbell(void)
{
    SDL_Rect top = {0, 0, WINDOW_WIDTH, 3};
    SDL_Rect bot = {0, WINDOW_HEIGHT - 3, WINDOW_WIDTH, 3};
    SDL_Rect lf = {0, 0, 3, WINDOW_HEIGHT};
    SDL_Rect rt = {WINDOW_WIDTH - 3, 0, 3, WINDOW_HEIGHT};

    if (!sdl2_initialized || !sdl2_renderer)
        return;
    /* visual bell: flash a white frame around the window */
    SDL_SetRenderDrawColor(sdl2_renderer, 255, 255, 255, 255);
    SDL_RenderFillRect(sdl2_renderer, &top);
    SDL_RenderFillRect(sdl2_renderer, &bot);
    SDL_RenderFillRect(sdl2_renderer, &lf);
    SDL_RenderFillRect(sdl2_renderer, &rt);
    SDL_RenderPresent(sdl2_renderer);
    SDL_Delay(60);
    sdl2_refresh_screen();
}

static int
sdl2_doprev_message(void)
{
    sdl2_nhwindow *mw = NULL;
    winid w;
    int i;

    for (i = 0; i < MAX_SDL2_WINDOWS; i++)
        if (sdl2_windows[i].used && sdl2_windows[i].type == NHW_MESSAGE)
            mw = &sdl2_windows[i];
    if (!mw || !mw->msg_count)
        return 0;
    w = sdl2_create_nhwindow(NHW_TEXT);
    if (w == WIN_ERR)
        return 0;
    for (i = 0; i < mw->msg_count; i++)
        sdl2_putstr(w, 0, mw->messages[i]);
    sdl2_display_nhwindow(w, TRUE);
    sdl2_destroy_nhwindow(w);
    return 0;
}

static char
sdl2_yn_function(const char *query, const char *resp, char def)
{
    char prompt[BUFSZ];
    int ch;

    if (!sdl2_initialized || !sdl2_font) {
        /* Fallback */
        return def ? def : 'n';
    }

    /* Build prompt string */
    if (resp)
        Snprintf(prompt, sizeof(prompt), "%s [%s]", query, resp);
    else
        Snprintf(prompt, sizeof(prompt), "%s", query);

    sdl2_input_active = TRUE;
    while (1) {
        Snprintf(sdl2_input_line, sizeof(sdl2_input_line), "%s ", prompt);
        sdl2_refresh_screen();
        ch = sdl2_nhgetch();

        /* If no restriction on responses, accept anything */
        if (!resp || !*resp)
            break;

        /* ESC always returns default (or ESC if no default) */
        if (ch == '\033') {
            ch = def ? def : '\033';
            break;
        }

        /* Enter returns default value */
        if (ch == '\r' || ch == '\n') {
            if (def) {
                ch = def;
                break;
            }
            continue; /* no default, ask again */
        }

        /* Check if it's a valid response character */
        if (strchr(resp, ch))
            break;

        /* Invalid response - try default if available */
        if (def) {
            ch = def;
            break;
        }
        /* Otherwise loop and wait for valid input */
    }
    sdl2_input_active = FALSE;
    sdl2_refresh_screen();
    return (char) ch;
}

static void
sdl2_getlin(const char *prompt, char *bufp)
{
    int pos = 0;
    int ch;

    bufp[0] = '\0';
    sdl2_input_active = TRUE;

    while (1) {
        /* Show current input after prompt */
        Snprintf(sdl2_input_line, sizeof(sdl2_input_line), "%s %s_",
                 prompt ? prompt : "", bufp);
        sdl2_refresh_screen();

        ch = sdl2_nhgetch();

        if (ch == '\r' || ch == '\n') {
            bufp[pos] = '\0';
            break;
        }
        if (ch == '\033') {
            bufp[0] = '\033';
            bufp[1] = '\0';
            break;
        }
        if (ch == '\b' || ch == 127) {
            if (pos > 0) {
                pos--;
                bufp[pos] = '\0';
            }
            continue;
        }
        if (pos < BUFSZ - 2 && ch >= 32 && ch < 127) {
            bufp[pos++] = (char)ch;
            bufp[pos] = '\0';
        }
    }
    sdl2_input_active = FALSE;
    sdl2_refresh_screen();
}

static int
sdl2_get_ext_cmd(void)
{
    char buf[BUFSZ];
    int i, first, nmatch;

    for (;;) {
        sdl2_getlin("#", buf);
        if (buf[0] == '\033' || !buf[0])
            return -1;
        for (i = 0; extcmdlist[i].ef_txt; i++)
            if (!strcmpi(buf, extcmdlist[i].ef_txt))
                return i;
        first = -1;
        nmatch = 0;
        for (i = 0; extcmdlist[i].ef_txt; i++)
            if (!strncmpi(buf, extcmdlist[i].ef_txt, strlen(buf))) {
                if (first < 0)
                    first = i;
                nmatch++;
            }
        if (nmatch == 1)
            return first;
        pline("Unknown or ambiguous extended command: %s", buf);
    }
}

static void
sdl2_number_pad(int state)
{
    /* no-op */
}

static void
sdl2_delay_output(void)
{
    if (sdl2_initialized) {
        SDL_Delay(50);
    }
}

#ifdef CHANGE_COLOR
static void
sdl2_change_color(int color, long rgb, int reverse)
{
    /* no-op */
}

static char *
sdl2_get_color_string(void)
{
    return (char *) "";
}
#endif

static void
sdl2_outrip(winid wid, int how, time_t when)
{
    char buf[BUFSZ];
    struct tm *tm = localtime(&when);

    nhUse(how);
    if (wid < 0 || wid >= MAX_SDL2_WINDOWS || !sdl2_windows[wid].used)
        return;
    sdl2_putstr(wid, 0, "");
    Sprintf(buf, "  Here lies %s, the %s %s.", svp.plname,
            gu.urace.noun ? gu.urace.noun : "unknown",
            (flags.female && gu.urole.name.f) ? gu.urole.name.f
                                              : gu.urole.name.m);
    sdl2_putstr(wid, 0, buf);
    if (svk.killer.name[0]) {
        Sprintf(buf, "  %s", svk.killer.name);
        sdl2_putstr(wid, 0, buf);
    }
    if (tm) {
        Sprintf(buf, "  Died %04d-%02d-%02d.", tm->tm_year + 1900,
                tm->tm_mon + 1, tm->tm_mday);
        sdl2_putstr(wid, 0, buf);
    }
}

static void
sdl2_preference_update(const char *pref)
{
    /* no-op */
}

static char *
sdl2_getmsghistory(boolean init)
{
    static int idx = 0;
    sdl2_nhwindow *mw = NULL;
    int i;

    for (i = 0; i < MAX_SDL2_WINDOWS; i++)
        if (sdl2_windows[i].used && sdl2_windows[i].type == NHW_MESSAGE)
            mw = &sdl2_windows[i];
    if (init)
        idx = 0;
    if (!mw)
        return (char *) 0;
    if (idx < mw->msg_count)
        return mw->messages[idx++];
    return (char *) 0;
}

static void
sdl2_putmsghistory(const char *msg, boolean restoring)
{
    sdl2_nhwindow *mw = NULL;
    int i;

    nhUse(restoring);
    if (!msg)
        return;
    for (i = 0; i < MAX_SDL2_WINDOWS; i++)
        if (sdl2_windows[i].used && sdl2_windows[i].type == NHW_MESSAGE)
            mw = &sdl2_windows[i];
    if (!mw)
        return;
    if (mw->msg_count >= MAX_MESSAGES) {
        if (mw->messages[0])
            free(mw->messages[0]);
        memmove(&mw->messages[0], &mw->messages[1],
                (MAX_MESSAGES - 1) * sizeof(char *));
        mw->msg_count = MAX_MESSAGES - 1;
    }
    mw->messages[mw->msg_count++] = dupstr(msg);
}

static void
sdl2_status_init(void)
{
    /* no-op */
}

static void
sdl2_status_finish(void)
{
    /* no-op */
}

static void
sdl2_status_enablefield(int fieldidx, const char *nm,
                        const char *fmt, boolean enable)
{
    /* no-op */
}

static void
sdl2_status_update(int fldidx, genericptr_t ptr, int chg,
                   int percent, int color,
                   unsigned long *colormasks)
{
    /* no-op */
}

static boolean
sdl2_can_suspend(void)
{
    return FALSE;
}

static void
sdl2_update_inventory(int arg)
{
    /* no-op */
}

static win_request_info *
sdl2_ctrl_nhwindow(winid wid, int request, win_request_info *wri)
{
    return NULL;
}

/* --- SDL2 window_procs structure --- */
struct window_procs sdl2_procs = {
    WPID(sdl2),
    (0
     | WC_COLOR
     | WC_MOUSE_SUPPORT
     | WC_HILITE_PET),
    (0
     /* status is rendered via putstr(WIN_STATUS) lines; do not
      * advertise the field-based status API (WC2_FLUSH_STATUS) */
     | WC2_DARKGRAY
     | WC2_STATUSLINES),
    {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1},   /* color availability */
    sdl2_init_nhwindows,
    sdl2_player_selection,
    sdl2_askname,
    sdl2_get_nh_event,
    sdl2_exit_nhwindows,
    sdl2_suspend_nhwindows,
    sdl2_resume_nhwindows,
    sdl2_create_nhwindow,
    sdl2_clear_nhwindow,
    sdl2_display_nhwindow,
    sdl2_destroy_nhwindow,
    sdl2_curs,
    sdl2_putstr,
    sdl2_putmixed,
    sdl2_display_file,
    sdl2_start_menu,
    sdl2_add_menu,
    sdl2_end_menu,
    sdl2_select_menu,
    sdl2_message_menu,
    sdl2_mark_synch,
    sdl2_wait_synch,
#ifdef CLIPPING
    sdl2_cliparound,
#endif
#ifdef POSITIONBAR
    sdl2_update_positionbar,
#endif
    sdl2_print_glyph,
    sdl2_raw_print,
    sdl2_raw_print_bold,
    sdl2_nhgetch,
    sdl2_nh_poskey,
    sdl2_nhbell,
    sdl2_doprev_message,
    sdl2_yn_function,
    sdl2_getlin,
    sdl2_get_ext_cmd,
    sdl2_number_pad,
    sdl2_delay_output,
#ifdef CHANGE_COLOR
    sdl2_change_color,
#ifdef MAC
    (void (*)(int)) 0,
    (short (*)(winid, char *)) 0,
#endif
    sdl2_get_color_string,
#endif
    sdl2_outrip,
    sdl2_preference_update,
    sdl2_getmsghistory,
    sdl2_putmsghistory,
    sdl2_status_init,
    sdl2_status_finish,
    sdl2_status_enablefield,
    sdl2_status_update,
    sdl2_can_suspend,
    sdl2_update_inventory,
    sdl2_ctrl_nhwindow,
};

#endif /* SDL2_GRAPHICS */
