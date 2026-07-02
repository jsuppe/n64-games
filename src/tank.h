#ifndef TANK_H
#define TANK_H
// Tank Arena game module. Assumes the launcher has already done hardware init
// (display/rdpq/joypad/t3d/font). Runs its own loop; returns to the launcher
// when the player picks QUIT from the pause menu.
void tank_run(void);
#endif
