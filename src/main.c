// Launcher: one-time hardware init, then a game-select menu that dispatches to
// the game modules. Each game runs its own loop and returns here on QUIT.
#include <libdragon.h>
#include <t3d/t3d.h>
#include "tank.h"
#include "chess.h"

#define MENU_FONT 1
#define NUM_GAMES 2

int main(void)
{
  debug_init_isviewer();
  debug_init_usblog();

  display_init(RESOLUTION_320x240, DEPTH_16_BPP, 3, GAMMA_NONE, FILTERS_RESAMPLE);
  rdpq_init();
  joypad_init();
  t3d_init((T3DInitParams){});
  rdpq_text_register_font(MENU_FONT, rdpq_font_load_builtin(FONT_BUILTIN_DEBUG_MONO));

  static const char* GAMES[NUM_GAMES] = { "TANK ARENA", "CHESS" };
  int sel = 0;
  uint32_t t = 0;

  for (;;)
  {
    // -------- game-select menu --------
    for (;;)
    {
      joypad_poll();
      joypad_buttons_t p = joypad_get_buttons_pressed(JOYPAD_PORT_1);
      if (p.d_up   || p.c_up)   sel = (sel + NUM_GAMES - 1) % NUM_GAMES;
      if (p.d_down || p.c_down) sel = (sel + 1) % NUM_GAMES;
      bool go = (p.a || p.start);

      rdpq_attach(display_get(), NULL);
      rdpq_set_mode_fill(RGBA32(16, 18, 32, 255));      // dark background
      rdpq_fill_rectangle(0, 0, 320, 240);
      for (int g = 0; g < NUM_GAMES; g++) {             // highlight selected row
        if (g != sel) continue;
        rdpq_set_fill_color(RGBA32(60, 110, 220, 255));
        rdpq_fill_rectangle(84, 116 + g*24 - 3, 236, 116 + g*24 + 15);
      }
      rdpq_text_printf(NULL, MENU_FONT, 118, 64, "SUPPE GAMES");
      for (int g = 0; g < NUM_GAMES; g++)
        rdpq_text_printf(NULL, MENU_FONT, 110, 116 + g*24 + 9, "%s %s",
          g == sel ? ">" : " ", GAMES[g]);
      if ((t / 24) & 1)
        rdpq_text_printf(NULL, MENU_FONT, 96, 200, "PRESS A TO PLAY");
      rdpq_detach_show();
      t++;
      if (go) break;
    }

    // -------- run the chosen game (returns here on QUIT) --------
    if (sel == 0) tank_run();
    else          chess_run();
  }
}
