#include <libdragon.h>
#include <t3d/t3d.h>
#include <math.h>
#include "tank.h"

/**
 * Tank arena — big multi-level map, 4-player split-screen.
 *
 *  Map: a large ground plane with raised PLATFORMS reached by RAMPS. A tank can
 *  only climb via a ramp; platform sides are cliffs. Tanks are small relative to
 *  the map so there's room to roam.
 *
 *  View: 2x2 split-screen, one quadrant per player, each camera follows its tank.
 *
 *  Controls (per player, LIVE mode):
 *    C-Up/Down  drive   C-Left/Right rotate   stick aim turret   Z fire   L/R weapon
 *    Start (P1) toggles DEMO (all AI) / LIVE (each port drives its tank)
 */

// ---- geometry helpers ------------------------------------------------------

typedef struct { int16_t pos[3]; uint32_t rgba; uint16_t norm; } Vtx;

static uint16_t pack_norm(float x, float y, float z) {
  return t3d_vert_pack_normal(&(fm_vec3_t){{x, y, z}});
}

static void box_verts(Vtx* out, float cx, float cy, float cz,
                      float hx, float hy, float hz, uint32_t color) {
  static const int sx[8] = {-1, 1, 1,-1,-1, 1, 1,-1};
  static const int sy[8] = {-1,-1, 1, 1,-1,-1, 1, 1};
  static const int sz[8] = {-1,-1,-1,-1, 1, 1, 1, 1};
  for (int i = 0; i < 8; i++) {
    out[i].pos[0] = (int16_t)(cx + sx[i]*hx);
    out[i].pos[1] = (int16_t)(cy + sy[i]*hy);
    out[i].pos[2] = (int16_t)(cz + sz[i]*hz);
    out[i].rgba   = color;
    out[i].norm   = pack_norm(sx[i], sy[i], sz[i]);
  }
}

static const uint8_t BOX_TRI[12][3] = {
  {0,1,2},{0,2,3},{5,4,7},{5,7,6},{4,0,3},{4,3,7},
  {1,5,6},{1,6,2},{3,2,6},{3,6,7},{4,5,1},{4,1,0},
};
// octahedron (shield bubble): 6 verts (±x,±y,±z), 8 faces
static const uint8_t OCTA_TRI[8][3] = {
  {2,0,4},{2,4,1},{2,1,5},{2,5,0},
  {3,4,0},{3,1,4},{3,5,1},{3,0,5},
};

static void pack_verts(const Vtx* src, int n, T3DVertPacked* dst) {
  for (int i = 0; i < n; i += 2) {
    T3DVertPacked* p = &dst[i/2];
    p->posA[0]=src[i].pos[0];   p->posA[1]=src[i].pos[1];   p->posA[2]=src[i].pos[2];
    p->rgbaA=src[i].rgba;       p->normA=src[i].norm;
    p->posB[0]=src[i+1].pos[0]; p->posB[1]=src[i+1].pos[1]; p->posB[2]=src[i+1].pos[2];
    p->rgbaB=src[i+1].rgba;     p->normB=src[i+1].norm;
  }
}

static void draw_box_tris(int b) {
  for (int t = 0; t < 12; t++)
    t3d_tri_draw(BOX_TRI[t][0]+b, BOX_TRI[t][1]+b, BOX_TRI[t][2]+b);
}

// ---- tuning ----------------------------------------------------------------

#define MAP_HALF     640.0f     // big map: -640..640 on each axis (4x the area)
#define TS           0.6f       // tank scale (smaller tanks)
#define MOVE_RATE    1.4f       // slower driving
#define TURN_RATE    0.030f     // slower rotation
#define NUM_TANKS    4
#define MAX_BULLETS  24
#define TANK_R       (14.0f*TS) // ~8.4
#define STUN_TIME    14
#define PLAT_H       34.0f      // platform top height
#define MAX_STEP     9.0f       // biggest height change a tank can take per frame
#define NUM_CRATES   12
#define CRATE_R      13.0f      // pushable crate half-size
#define CRATE_HP     150        // crate health (shoot to destroy -> drops an item)
#define NUM_ITEMS    12         // pickups (now dropped by destroyed crates)
#define NUM_ITYPES   4          // item kinds (by colour)
#define ITEM_R       12.0f      // pickup touch radius
static const uint32_t ITEM_COL[NUM_ITYPES] = {
  0xFFD000FF, 0x40E0FFFF, 0xFF60C0FF, 0x70FF70FF }; // gold, cyan, pink, green

typedef struct { float x0, z0, x1, z1; } Rect;
// raised platforms (top at PLAT_H), sides are cliffs
static const Rect PLATS[] = {
  {-430,-430,-210,-210},   // SW corner
  { 210,-430, 430,-210},   // SE corner
  {-430, 210,-210, 430},   // NW corner
  { 210, 210, 430, 430},   // NE corner
  {-110,-110, 110, 110},   // center
};
#define NUM_PLATS ((int)(sizeof(PLATS)/sizeof(PLATS[0])))
// ramps: slope along one axis from lo->hi height. axis 0 = along x, 1 = along z.
typedef struct { float x0, z0, x1, z1; int axis; float lo, hi; } Ramp;
static const Ramp RAMPS[] = {
  {-210,-360,-150,-280, 0, PLAT_H, 0},    // SW ramp, sloping toward center
  { 150,-360, 210,-280, 0, 0, PLAT_H},    // SE
  {-210, 280,-150, 360, 0, PLAT_H, 0},    // NW
  { 150, 280, 210, 360, 0, 0, PLAT_H},    // NE
  { -40, 110,  40, 170, 1, PLAT_H, 0},    // center platform
};
#define NUM_RAMPS ((int)(sizeof(RAMPS)/sizeof(RAMPS[0])))

// weapons: name, bullet speed, half-size, color, cooldown, life, damage, crate-knock
typedef struct { const char* name; float speed; float size; uint32_t color; int cd; int life; int dmg; float knock; } Weapon;
static const Weapon WEAPONS[] = {
  {"CANNON", 6.0f, 3.0f, 0xFFE000FF, 38,  90, 22, 3.5f},
  {"RAPID",  9.0f, 2.0f, 0x40E0FFFF, 12,  70,  8, 1.5f},
  {"HEAVY",  4.2f, 5.0f, 0xFF5060FF, 70, 120, 50, 7.0f},
};
#define HEALTH_MAX 100
#define WIN_SCORE  15          // points (kills + gold) to win a round
#define BOOST_MAX    6000.0f   // boost meter = 100 seconds at 60fps (no auto-refill)
#define BOOST_DRAIN  1.0f      // per frame while boosting
#define BOOST_MULT   2.0f      // speed multiplier while boosting
#define SHIELD_MAX   60        // shield damage pool (pink pickup); absorbs hits
#define NUM_WEAPONS ((int)(sizeof(WEAPONS)/sizeof(WEAPONS[0])))

static float wrap_pi(float a) {
  while (a >  (float)M_PI) a -= 2.0f*(float)M_PI;
  while (a < -(float)M_PI) a += 2.0f*(float)M_PI;
  return a;
}
static bool in_rect(const Rect* r, float x, float z) {
  return x > r->x0 && x < r->x1 && z > r->z0 && z < r->z1;
}

// ground height under (x,z): ramps slope, platforms are flat tops, else 0.
static float terrain_height(float x, float z) {
  for (int i = 0; i < NUM_RAMPS; i++) {
    const Ramp* r = &RAMPS[i];
    if (x > r->x0 && x < r->x1 && z > r->z0 && z < r->z1) {
      float t = r->axis ? (z - r->z0)/(r->z1 - r->z0) : (x - r->x0)/(r->x1 - r->x0);
      t = fmaxf(0.0f, fminf(1.0f, t));
      return r->lo + (r->hi - r->lo) * t;
    }
  }
  for (int i = 0; i < NUM_PLATS; i++)
    if (in_rect(&PLATS[i], x, z)) return PLAT_H;
  return 0.0f;
}

// on a platform top or a ramp (hard surface) vs the open green floor?
static bool on_structure(float x, float z) {
  for (int i = 0; i < NUM_RAMPS; i++) {
    const Ramp* r = &RAMPS[i];
    if (x > r->x0 && x < r->x1 && z > r->z0 && z < r->z1) return true;
  }
  for (int i = 0; i < NUM_PLATS; i++)
    if (in_rect(&PLATS[i], x, z)) return true;
  return false;
}

// Direction convention: Tiny3D's srt_euler maps a model's local +Z (the barrel
// / front) to world (-sin(yaw), cos(yaw)). So "forward" and "yaw from a target
// direction" MUST use that, or rendered facing won't match motion/aim/fire.
static inline float fwd_x(float yaw) { return -sinf(yaw); }
static inline float fwd_z(float yaw) { return  cosf(yaw); }
static inline float yaw_to(float dx, float dz) { return atan2f(-dx, dz); }

// ---- entities --------------------------------------------------------------

typedef struct {
  float px, pz, y;       // y follows the terrain height
  float bodyYaw, turretYaw;
  float camYaw;          // camera orbit angle, lazily follows the turret
  uint32_t bodyCol;
  float treadL, treadR;  // tread scroll phase per side (animated)
  int   weapon, cooldown, stun;
  int   health, hitFlash; // health, and frames left flashing the quadrant red
  int   dead;             // >0 = exploded/removed, counts down to respawn
  int   shield, speed;    // power-up timers (frames)
  int   score;            // kills + bonus pickups
  float boost;            // boost meter (0..BOOST_MAX)
  bool  boosting;         // wants to boost this frame (A held / AI chasing)
  bool  wasBoost;         // boost active last frame (for whoosh on rising edge)
  float vel;             // smoothed forward speed (momentum)
  int   prey, preyTimer, stuck;
  int   avoid;            // frames left following a cliff edge (hysteresis)
  float avoidDir;         // which way to turn while avoiding (+1/-1)
  float prevx, prevz;
  uint32_t rng;
  T3DMat4FP *bodyMat, *turretMat;
  T3DVertPacked *chassis, *turret;
} Tank;

typedef struct { float x, y, z, vx, vz; int life, owner, weapon; } Bullet;
typedef struct { float x, z, y, vx, vz; int health, respawn; bool alive; } Crate;
typedef struct { float x, z; int type; bool active; } Item;

// game flow: dev-logo intro -> title -> menu -> difficulty -> playing (<-> paused)
enum { GS_DEVLOGO, GS_TITLE, GS_MENU, GS_DIFF, GS_PLAY, GS_PAUSE };
static int gameState = GS_DEVLOGO;
static int numHumans  = 0;   // ports 0..numHumans-1 are human (0 = attract/all-AI)
static int numPlayers = 1;   // chosen in the menu (1..4)
static int menuSel    = 0;   // highlighted menu row
static int pauseSel   = 0;   // highlighted pause-menu row (0=resume,1=main menu)
static int diffSel    = 1;   // highlighted difficulty row
static int difficulty = 1;   // AI skill: 0=easy, 1=medium, 2=hard
static bool tankQuit  = false; // set by pause->QUIT to return to the launcher
static uint32_t gFrame = 0;  // global frame counter (so AI aim can wobble over time)
// per-difficulty AI: aim wobble (rad), engagement range, extra fire cooldown (frames)
static const float DIFF_AIM[3]   = {0.42f, 0.17f, 0.03f};
static const float DIFF_RANGE[3] = {195.0f, 255.0f, 300.0f};
static const int   DIFF_COOL[3]  = {40, 16, 0};
static Bullet bullets[MAX_BULLETS];
static Crate  crates[NUM_CRATES];
static Item   items[NUM_ITEMS];
static int    inv[NUM_TANKS][NUM_ITYPES];  // each player's collected counts
static uint32_t itemRng = 0x9E3779B9u;

static float rng_unit(void) { // 0..1 pseudo-random
  itemRng = itemRng*1664525u + 1013904223u;
  return ((itemRng >> 16) & 0xFFFF) / 65535.0f;
}
// within margin `m` of any platform or ramp footprint?
static bool near_structure(float x, float z, float m) {
  for (int i = 0; i < NUM_PLATS; i++) { const Rect* r = &PLATS[i];
    if (x > r->x0-m && x < r->x1+m && z > r->z0-m && z < r->z1+m) return true; }
  for (int i = 0; i < NUM_RAMPS; i++) { const Ramp* r = &RAMPS[i];
    if (x > r->x0-m && x < r->x1+m && z > r->z0-m && z < r->z1+m) return true; }
  return false;
}

// a destroyed crate drops a pickup at (x,z): take the first free item slot
static void drop_item(float x, float z) {
  for (int i = 0; i < NUM_ITEMS; i++) {
    if (items[i].active) continue;
    items[i].x = x; items[i].z = z;
    items[i].type = (int)(rng_unit() * NUM_ITYPES) % NUM_ITYPES;
    items[i].active = true;
    return;
  }
}

// Can a crate occupy (x,z)? Ground crates stay off platform/ramp walls (no
// clipping into the base); crates on a platform stay on its top.
static bool crate_can(const Crate* c, float x, float z) {
  if (x < -MAP_HALF || x > MAP_HALF || z < -MAP_HALF || z > MAP_HALF) return false;
  if (c->y < 5.0f) return !near_structure(x, z, CRATE_R);
  return fabsf(terrain_height(x, z) - c->y) < 6.0f;
}

#define MAX_PARTS 64
#define NUM_PCOL  3
static const uint32_t PART_COL[NUM_PCOL] = { 0xFF8000FF, 0xFFE000FF, 0xFF3020FF };
typedef struct { float x,y,z,vx,vy,vz; int life; int ci; } Part;
static Part parts[MAX_PARTS];

static void spawn_explosion(float x, float y, float z) {
  for (int n = 0; n < 26; n++) {
    for (int i = 0; i < MAX_PARTS; i++) {
      if (parts[i].life > 0) continue;
      float a = rng_unit() * 6.2832f, sp = 2.5f + rng_unit()*5.0f;
      parts[i] = (Part){ x, y, z, cosf(a)*sp, 3.0f + rng_unit()*5.0f, sinf(a)*sp,
                         34 + (int)(rng_unit()*20), (int)(rng_unit()*NUM_PCOL) % NUM_PCOL };
      break;
    }
  }
}

static void fire_bullet(Tank* t, int owner) {
  const Weapon* w = &WEAPONS[t->weapon];
  float fx = fwd_x(t->turretYaw), fz = fwd_z(t->turretYaw);
  for (int i = 0; i < MAX_BULLETS; i++) {
    if (bullets[i].life > 0) continue;
    bullets[i] = (Bullet){
      .x = t->px + fx*16.0f, .y = t->y + 10.0f, .z = t->pz + fz*16.0f,
      .vx = fx*w->speed, .vz = fz*w->speed,
      .life = w->life, .owner = owner, .weapon = t->weapon };
    return;
  }
}

// can a tank stand at (x,z)? blocked only by the map edge or a cliff (a height
// step bigger than a ramp can provide). Tank-vs-tank is handled by pushing, not
// blocking, so tanks can shove each other.
static bool spot_clear(float x, float z, float curY) {
  if (x < -MAP_HALF || x > MAP_HALF || z < -MAP_HALF || z > MAP_HALF) return false;
  if (fabsf(terrain_height(x, z) - curY) > MAX_STEP) return false;
  return true;
}

static void control_tank(Tank* t, int idx, Tank* all,
                         float* turn, float* move, bool* fire) {
  *turn = 0; *move = 0; *fire = false; t->boosting = false;
  if (t->stun > 0) return;

  // --- human: ports 0..numHumans-1 drive their own tank ---
  if (idx < numHumans) {
    joypad_port_t port = (joypad_port_t)idx;
    joypad_inputs_t  in = joypad_get_inputs(port);
    joypad_buttons_t hb = joypad_get_buttons_held(port);
    *move = (hb.c_up   ? 1.0f : 0.0f) - (hb.c_down ? 1.0f : 0.0f);
    *turn = (hb.c_left ? 1.0f : 0.0f) - (hb.c_right? 1.0f : 0.0f); // C-left = turn left
    if (abs(in.stick_x) > 12 || abs(in.stick_y) > 12)
      t->turretYaw = yaw_to((float)in.stick_x, (float)in.stick_y);
    else
      t->turretYaw += wrap_pi(t->bodyYaw - t->turretYaw) * 0.15f;
    *fire = hb.z;
    t->boosting = hb.a;     // hold A to boost
    return;
  }

  // --- DEMO AI: chase nearest rival, turret tracks it ---
  if (--t->preyTimer <= 0 || t->prey == idx) {
    t->preyTimer = 40;
    float best = 1e18f; int bi = idx;
    for (int j = 0; j < NUM_TANKS; j++) {
      if (j == idx) continue;
      float dx = all[j].px - t->px, dz = all[j].pz - t->pz, d2 = dx*dx + dz*dz;
      if (d2 < best) { best = d2; bi = j; }
    }
    t->prey = bi;
  }
  Tank* prey = &all[t->prey];
  float dx = prey->px - t->px, dz = prey->pz - t->pz;
  float dist = sqrtf(dx*dx + dz*dz);
  // aim at the prey, but with a difficulty-based wandering error (easy AI misses)
  float aimErr = DIFF_AIM[difficulty] * sinf(gFrame*0.05f + (float)(t->rng & 0xFF));
  t->turretYaw = yaw_to(dx, dz) + aimErr;

  float tox = dx, toz = dz, tl = dist > 0.001f ? dist : 1.0f;
  tox /= tl; toz /= tl;
  for (int j = 0; j < NUM_TANKS; j++) {            // separation
    if (j == idx) continue;
    float ex = t->px - all[j].px, ez = t->pz - all[j].pz, d2 = ex*ex + ez*ez;
    if (d2 < 40.0f*40.0f && d2 > 0.01f) {
      float d = sqrtf(d2), wgt = (40.0f - d)/40.0f;
      tox += ex/d*wgt*1.6f; toz += ez/d*wgt*1.6f;
    }
  }
  float desired = yaw_to(tox, toz);
  float headErr = wrap_pi(desired - t->bodyYaw);
  *turn = fmaxf(-1.0f, fminf(1.0f, headErr * 2.5f));
  *move = (dist > 90.0f) ? fmaxf(0.2f, cosf(headErr)) : 0.0f;
  if (dist < DIFF_RANGE[difficulty] && t->cooldown <= 0) *fire = true; // shoot at prey
  t->boosting = (*move > 0.4f && t->boost > 30.0f && dist > 160.0f); // AI sprints when far

  // cliff whisker with hysteresis: when a platform edge / unclimbable wall is
  // ahead, COMMIT to turning one way and follow the edge for a while (so it
  // walks around to a ramp instead of oscillating at the lip and stalling).
  const float LA = 34.0f;
  float curY = terrain_height(t->px, t->pz);
  float fx = fwd_x(t->bodyYaw), fz = fwd_z(t->bodyYaw);
  bool cliffAhead = fabsf(terrain_height(t->px + fx*LA, t->pz + fz*LA) - curY) > MAX_STEP;
  if (t->avoid > 0) {                  // mid-maneuver: keep following the edge
    t->avoid--;
    *turn = t->avoidDir;
    *move = 0.45f;                      // drive along the edge, don't just spin
  } else if (cliffAhead) {
    float lx = fwd_x(t->bodyYaw + 0.9f), lz = fwd_z(t->bodyYaw + 0.9f);
    bool leftOk = fabsf(terrain_height(t->px + lx*LA, t->pz + lz*LA) - curY) <= MAX_STEP;
    t->avoidDir = leftOk ? 1.0f : -1.0f;
    t->avoid = 26;                     // commit ~0.4s of edge-following
    *turn = t->avoidDir; *move = 0.45f;
  }
}

#define HUD_FONT 1

// (Re)build the chassis verts: body + 2 dark treads + 2 silver rungs per side
// that SCROLL along the tread (animated) by writing new local-Z each frame. The
// rungs live in the single chassis buffer, so animating them costs no extra draws.
#define TREAD_LEN 30.0f
// blend two 0xRRGGBBAA colours by t (0..1)
static uint32_t col_lerp(uint32_t a, uint32_t b, float t) {
  int ar=(a>>24)&0xFF, ag=(a>>16)&0xFF, ab=(a>>8)&0xFF;
  int br=(b>>24)&0xFF, bg=(b>>16)&0xFF, bb=(b>>8)&0xFF;
  return ((uint32_t)(ar+(br-ar)*t)<<24) | ((uint32_t)(ag+(bg-ag)*t)<<16)
       | ((uint32_t)(ab+(bb-ab)*t)<<8) | 0xFF;
}
static void build_chassis(Tank* t) {
  Vtx v[56];
  uint32_t dark = 0x303038FF, silver = 0xC8C8D0FF;
  // body darkens/chars toward burnt as health drops (visible damage)
  float dmg = 1.0f - (float)t->health / HEALTH_MAX;
  dmg = fmaxf(0.0f, fminf(0.72f, dmg));
  uint32_t bodyC = col_lerp(t->bodyCol, 0x3A1810FF, dmg);
  box_verts(&v[0],   0, 7, 0,   8, 6, 14, bodyC);      // body
  box_verts(&v[8], -10, 3, 0,   3, 4, 15, dark);       // left tread
  box_verts(&v[16], 10, 3, 0,   3, 4, 15, dark);       // right tread
  for (int s = 0; s < 2; s++) {
    float phase = s ? t->treadR : t->treadL;
    float lx = s ? 10.0f : -10.0f;
    int base = 24 + s*16;
    for (int k = 0; k < 2; k++) {
      float lz = fmodf(phase + k*(TREAD_LEN*0.5f), TREAD_LEN);
      if (lz < 0) lz += TREAD_LEN;
      lz -= TREAD_LEN * 0.5f;
      box_verts(&v[base + k*8], lx, 7.5f, lz, 4, 0.8f, 1.6f, silver);
    }
  }
  pack_verts(v, 56, t->chassis);
}

// ---- build a tank's geometry (unit-ish; scaled by TS via the matrix) ----
static void build_tank(Tank* t, uint32_t bodyCol) {
  t->bodyCol = bodyCol; t->treadL = t->treadR = 0; t->health = HEALTH_MAX;
  t->chassis = malloc_uncached(sizeof(T3DVertPacked) * 28);
  build_chassis(t);

  Vtx u[16];
  uint32_t turCol = ((bodyCol >> 1) & 0x7F7F7F00) | 0xFF;
  box_verts(&u[0], 0, 4, 0,    6, 4, 7, turCol);     // turret
  box_verts(&u[8], 0, 4, 15,   1.6f, 1.6f, 9, 0x101014FF); // barrel
  t->turret = malloc_uncached(sizeof(T3DVertPacked) * 8);
  pack_verts(u, 16, t->turret);

  t->bodyMat   = malloc_uncached(sizeof(T3DMat4FP));
  t->turretMat = malloc_uncached(sizeof(T3DMat4FP));
}

// ---- audio: tiny procedural synth (no asset files, no DFS) -----------------
// A pool of one-shot "voices", each a small generator (square/sine/noise + env).
// Game code calls play_sfx(); the main loop pumps audio_render() into the AI
// buffer each frame. All synthesis is LUT/integer math — no sinf in the hot loop.
#define AUDIO_RATE   22050
#define MAX_VOICES   16
enum { SFX_FIRE, SFX_HIT, SFX_EXPL, SFX_PICKUP, SFX_BOOST, SFX_WIN };

typedef struct {
  int type, param; uint32_t pos, len; float phase, freq, amp; uint32_t rng;
} Voice;
static Voice    voices[MAX_VOICES];
static float    sinLUT[256];
static uint32_t sfxSeed = 0x12345u;

static void audio_synth_init(void) {
  for (int i = 0; i < 256; i++) sinLUT[i] = sinf(i * (6.2831853f/256.0f));
  for (int i = 0; i < MAX_VOICES; i++) voices[i].len = voices[i].pos = 0;
  audio_init(AUDIO_RATE, 4);
}

static inline float lut_sin(float ph) { return sinLUT[((int)(ph*256.0f)) & 255]; }

static void play_sfx(int type, int param) {
  // grab a free voice, else steal whichever is closest to finishing
  int slot = 0; uint32_t bestRem = 0xFFFFFFFFu;
  for (int i = 0; i < MAX_VOICES; i++) {
    uint32_t rem = (voices[i].pos >= voices[i].len) ? 0u : voices[i].len - voices[i].pos;
    if (rem < bestRem) { bestRem = rem; slot = i; if (rem == 0) break; }
  }
  Voice* v = &voices[slot];
  v->type = type; v->param = param; v->pos = 0; v->phase = 0;
  sfxSeed = sfxSeed*1664525u + 1013904223u; v->rng = sfxSeed;
  switch (type) {
    case SFX_FIRE:   v->len = AUDIO_RATE*12/100; v->freq = 230.0f - param*30.0f; v->amp = 0.34f; break; // heavier weapon = lower thump
    case SFX_HIT:    v->len = AUDIO_RATE* 6/100; v->freq = 0;                     v->amp = 0.30f; break;
    case SFX_EXPL:   v->len = param ? AUDIO_RATE*60/100 : AUDIO_RATE*38/100;
                     v->freq = 64.0f; v->amp = param ? 0.48f : 0.34f; break;      // param=1 = big (tank kill)
    case SFX_PICKUP: v->len = AUDIO_RATE*20/100; v->freq = 540.0f + param*60.0f;  v->amp = 0.26f; break;
    case SFX_BOOST:  v->len = AUDIO_RATE*32/100; v->freq = 0;                     v->amp = 0.20f; break;
    case SFX_WIN:    v->len = AUDIO_RATE*95/100; v->freq = 0;                     v->amp = 0.30f; break;
  }
}

// fill `n` stereo-interleaved samples by summing all active voices
static void audio_render(short* buf, int n) {
  static const float WIN_NOTE[4] = { 392.0f, 523.0f, 659.0f, 784.0f }; // G C E G rising
  for (int s = 0; s < n; s++) {
    float mix = 0.0f;
    for (int i = 0; i < MAX_VOICES; i++) {
      Voice* v = &voices[i];
      if (v->pos >= v->len) continue;
      float t = (float)v->pos / (float)v->len;   // 0..1 through the sound's life
      float smp = 0.0f, env = 0.0f;
      switch (v->type) {
        case SFX_FIRE: {                          // downward square chirp = pew/thump
          float f = v->freq * (1.0f - 0.5f*t);
          v->phase += f / AUDIO_RATE; if (v->phase >= 1.0f) v->phase -= 1.0f;
          smp = (v->phase < 0.5f) ? 1.0f : -1.0f;
          env = (1.0f - t); env *= env;
        } break;
        case SFX_HIT: {                           // short noise tick
          v->rng = v->rng*1664525u + 1013904223u;
          smp = (float)((v->rng >> 9) & 0xFFFF) * (1.0f/32768.0f) - 1.0f;
          env = (1.0f - t); env *= env; env *= env;
        } break;
        case SFX_EXPL: {                          // noise + low rumble, fast decay
          v->rng = v->rng*1664525u + 1013904223u;
          float noise = (float)((v->rng >> 9) & 0xFFFF) * (1.0f/32768.0f) - 1.0f;
          v->phase += v->freq / AUDIO_RATE; if (v->phase >= 1.0f) v->phase -= 1.0f;
          smp = noise*0.7f + lut_sin(v->phase)*0.6f;
          env = (1.0f - t); env *= env;
        } break;
        case SFX_PICKUP: {                        // two-step rising sine = bling
          float f = v->freq * (t < 0.5f ? 1.0f : 1.5f);
          v->phase += f / AUDIO_RATE; if (v->phase >= 1.0f) v->phase -= 1.0f;
          smp = lut_sin(v->phase);
          env = (t < 0.85f) ? 1.0f : (1.0f - t)*6.6667f;
        } break;
        case SFX_BOOST: {                         // noise swell = whoosh
          v->rng = v->rng*1664525u + 1013904223u;
          smp = (float)((v->rng >> 9) & 0xFFFF) * (1.0f/32768.0f) - 1.0f;
          env = t*(1.0f - t)*4.0f;
        } break;
        case SFX_WIN: {                           // four rising notes = fanfare
          int idx = (int)(t*4.0f); if (idx > 3) idx = 3;
          v->phase += WIN_NOTE[idx] / AUDIO_RATE; if (v->phase >= 1.0f) v->phase -= 1.0f;
          smp = lut_sin(v->phase)*0.6f + ((v->phase < 0.5f) ? 0.4f : -0.4f);
          env = 1.0f - t*0.3f;
        } break;
      }
      mix += smp * env * v->amp;
      v->pos++;
    }
    if (mix >  1.0f) mix =  1.0f;
    if (mix < -1.0f) mix = -1.0f;
    short o = (short)(mix * 30000.0f);
    buf[s*2] = o; buf[s*2+1] = o;
  }
}

// ---- 3D vector-font logo (dev intro "jsuppe" + title "TANK ARENA") ---------
// Each glyph is drawn as thick 3D STROKES (line segments extruded into oriented
// boxes) so diagonals (A/K/N/R) are smooth and curves are polylines, not a pixel
// staircase. Each letter's strokes bake into one vertex buffer (x-offset within
// the word baked in) so the whole word spins with one Y matrix, or a letter drops
// with its own translation. Letters are on a 3-wide x 5-tall design box.
#define LOGO_MAXLETTER 8
#define LOGO_MAXSEG    8    // max strokes/letter (<=8 -> <=64 verts, one vert_load)
#define DROP_GAP   28   // frames between successive letters starting to fall
#define DROP_FALL  26   // frames a letter takes to reach the floor (see logo_drop)
typedef struct { float x0,y0,x1,y1; } Seg;   // stroke endpoints in letter units
typedef struct {
  int   nLetter; float cell;
  int   lStrokes[LOGO_MAXLETTER];             // # strokes (boxes) in each letter
  T3DVertPacked* lv[LOGO_MAXLETTER];          // baked verts per letter (lStrokes*8)
  T3DMat4FP*     lmat[LOGO_MAXLETTER];         // per-letter draw matrix
} Logo;

// stroke outlines per glyph, on a 3(w) x 5(h) box, y up (0=baseline, 5=cap)
static int glyph_segs(char c, const Seg** out) {
  static const Seg
   Sj[]={{2.4f,5,2.4f,1.2f},{2.4f,1.2f,1.5f,0.2f},{1.5f,0.2f,0.4f,0.5f},{0.4f,0.5f,0.1f,1.5f}},
   Ss[]={{2.8f,4.6f,1.0f,5},{1.0f,5,0.1f,4},{0.1f,4,0.7f,2.9f},{0.7f,2.9f,2.4f,2.3f},
         {2.4f,2.3f,2.9f,1.1f},{2.9f,1.1f,2.0f,0.1f},{2.0f,0.1f,0.2f,0.5f}},
   Su[]={{0,5,0,1.0f},{0,1.0f,0.7f,0.1f},{0.7f,0.1f,2.3f,0.1f},{2.3f,0.1f,3,1.0f},{3,1.0f,3,5}},
   Sp[]={{0,0,0,5},{0,5,2.2f,5},{2.2f,5,2.8f,4.2f},{2.8f,4.2f,2.2f,2.6f},{2.2f,2.6f,0,2.6f}},
   Se[]={{0,0,0,5},{0,5,3,5},{0,2.6f,2.3f,2.6f},{0,0,3,0}},
   St[]={{0,5,3,5},{1.5f,5,1.5f,0}},
   Sa[]={{0.1f,0,1.5f,5},{1.5f,5,2.9f,0},{0.75f,2.0f,2.25f,2.0f}},
   Sn[]={{0,0,0,5},{0,5,3,0},{3,0,3,5}},
   Sk[]={{0,0,0,5},{0,2.4f,3,5},{0,2.4f,3,0}},
   Sr[]={{0,0,0,5},{0,5,2.2f,5},{2.2f,5,2.8f,4.2f},{2.8f,4.2f,2.2f,2.6f},
         {2.2f,2.6f,0,2.6f},{1.0f,2.6f,3,0}};
  switch (c) {
    case 'j':*out=Sj;return 4; case 's':*out=Ss;return 7; case 'u':*out=Su;return 5;
    case 'p':*out=Sp;return 5; case 'e':*out=Se;return 4; case 't':*out=St;return 2;
    case 'a':*out=Sa;return 3; case 'n':*out=Sn;return 3; case 'k':*out=Sk;return 3;
    case 'r':*out=Sr;return 6; default:*out=St;return 0;
  }
}

// 8 verts for an oriented box: local X = along-stroke u, Y = perp n, Z = depth.
// Same corner order as box_verts so draw_box_tris() forms the 6 faces.
static void obox_verts(Vtx* out, float cx, float cy, float cz,
                       float ux, float uy, float hl, float ht, float hd, uint32_t col) {
  static const int sx[8]={-1,1,1,-1,-1,1,1,-1};
  static const int sy[8]={-1,-1,1,1,-1,-1,1,1};
  static const int sz[8]={-1,-1,-1,-1,1,1,1,1};
  float nx = -uy, ny = ux;                       // in-plane perpendicular
  for (int i = 0; i < 8; i++) {
    float lx = sx[i]*hl, ly = sy[i]*ht;
    out[i].pos[0] = (int16_t)(cx + lx*ux + ly*nx);
    out[i].pos[1] = (int16_t)(cy + lx*uy + ly*ny);
    out[i].pos[2] = (int16_t)(cz + sz[i]*hd);
    out[i].rgba   = col;
    out[i].norm   = pack_norm(sx[i]*ux + sy[i]*nx, sx[i]*uy + sy[i]*ny, (float)sz[i]);
  }
}

// bake each letter's strokes into one vertex buffer (centred word, x baked in)
static void build_logo(Logo* lg, const char* word, float cell, uint32_t col) {
  int n = 0; while (word[n]) n++;
  lg->nLetter = n; lg->cell = cell;
  int cols = n*4 - 1;                    // 3 wide per glyph + 1 gap
  float x0 = -(cols - 1) * 0.5f;         // centre horizontally
  float th = 0.85f * cell, hd = 0.5f * cell;      // stroke thickness / half-depth (world)
  for (int L = 0; L < n; L++) {
    const Seg* segs; int ns = glyph_segs(word[L], &segs);
    if (ns > LOGO_MAXSEG) ns = LOGO_MAXSEG;
    Vtx v[LOGO_MAXSEG*8];
    for (int s = 0; s < ns; s++) {
      float X0 = (x0 + L*4 + segs[s].x0)*cell, Y0 = segs[s].y0*cell;
      float X1 = (x0 + L*4 + segs[s].x1)*cell, Y1 = segs[s].y1*cell;
      float dx = X1-X0, dy = Y1-Y0, len = sqrtf(dx*dx+dy*dy);
      if (len < 0.001f) { dx = cell; dy = 0; len = cell; }
      float ux = dx/len, uy = dy/len;
      // stagger each stroke slightly in depth so overlapping joints resolve by
      // ordering instead of z-fighting (kills the seam flicker)
      float cz = (s - (ns-1)*0.5f) * 0.9f;
      obox_verts(&v[s*8], (X0+X1)*0.5f, (Y0+Y1)*0.5f, cz, ux, uy,
                 len*0.5f + th*0.5f, th*0.5f, hd, col);   // cap-extend to fill joints
    }
    lg->lStrokes[L] = ns;
    lg->lv[L]   = malloc_uncached(sizeof(T3DVertPacked) * (ns*4 + 1));
    if (ns) pack_verts(v, ns*8, lg->lv[L]);
    lg->lmat[L] = malloc_uncached(sizeof(T3DMat4FP));
  }
}

// vertical offset of a letter during the drop-in animation (age in frames)
static float logo_drop(int age) {
  const int FALL = 26; const float H = 175.0f;
  if (age < 0)    return 10000.0f;                 // not dropped yet: hide far away
  if (age >= FALL) { int b = age - FALL;           // settle with a small damped bounce
    return fabsf(sinf(b*0.5f)) * expf(-b*0.12f) * 7.0f; }
  float t = age / (float)FALL;                      // accelerate downward
  return H * (1.0f - t*t);
}

// draw a whole word spinning about the vertical axis through its centre (x=0),
// baseline at baseY (all letters share one Y-spin matrix; x-offset is baked in).
static void draw_logo_spin(Logo* lg, float baseY, float spin) {
  for (int L = 0; L < lg->nLetter; L++) {
    if (lg->lStrokes[L] == 0) continue;
    t3d_mat4fp_from_srt_euler(lg->lmat[L], (float[]){1,1,1},
      (float[]){0, spin, 0}, (float[]){0, baseY, 0});
    t3d_matrix_push(lg->lmat[L]);
    t3d_vert_load(lg->lv[L], 0, lg->lStrokes[L]*8);
    t3d_matrix_pop(1);
    for (int s = 0; s < lg->lStrokes[L]; s++) draw_box_tris(s*8);
    t3d_tri_sync();
  }
}

// split-screen layout for N players (mode 1..4); fills view rects + which tank
// each view follows, and configures the viewport areas. mode 4 == 2x2 (also the
// attract-mode background). Returns the number of views via *nView.
static void setup_layout(int mode, T3DViewport* vp, int* nView,
                         int* rx, int* ry, int* rw, int* rh, int* vt) {
  switch (mode) {
    case 1:  // one fullscreen view
      *nView = 1;
      rx[0]=0; ry[0]=0; rw[0]=320; rh[0]=240; vt[0]=0;
      break;
    case 2:  // horizontal split: top / bottom
      *nView = 2;
      rx[0]=0; ry[0]=0;   rw[0]=320; rh[0]=120; vt[0]=0;
      rx[1]=0; ry[1]=120; rw[1]=320; rh[1]=120; vt[1]=1;
      break;
    case 3:  // two on top, a third of equal size centred underneath (fair)
      *nView = 3;
      rx[0]=0;   ry[0]=0;   rw[0]=160; rh[0]=120; vt[0]=0;
      rx[1]=160; ry[1]=0;   rw[1]=160; rh[1]=120; vt[1]=1;
      rx[2]=80;  ry[2]=120; rw[2]=160; rh[2]=120; vt[2]=2;
      break;
    default: // 4-up 2x2 (also the attract background)
      *nView = 4;
      rx[0]=0;   ry[0]=0;   rw[0]=160; rh[0]=120; vt[0]=0;
      rx[1]=160; ry[1]=0;   rw[1]=160; rh[1]=120; vt[1]=1;
      rx[2]=0;   ry[2]=120; rw[2]=160; rh[2]=120; vt[2]=2;
      rx[3]=160; ry[3]=120; rw[3]=160; rh[3]=120; vt[3]=3;
      break;
  }
  for (int v = 0; v < *nView; v++)
    t3d_viewport_set_area(&vp[v], rx[v], ry[v], rw[v], rh[v]);
}

// Entry point from the launcher. Hardware (display/rdpq/joypad/t3d/font) is
// already initialised by the launcher; here we just set up game resources and
// run. Returns when the player picks QUIT from the pause menu.
// NOTE: re-entering re-allocates its buffers (minor uncached-mem leak on repeat
// game switches) — fine for now; make the setup one-time later if it matters.
void tank_run(void)
{
  static bool audioReady = false;         // audio synth setup survives re-entry
  if (!audioReady) { audio_synth_init(); audioReady = true; }
  gameState = GS_DEVLOGO; numHumans = 0;  // start fresh at the intro
  tankQuit = false;

  // ---- terrain geometry, all in WORLD space, drawn with one identity matrix ----
  // chunk A: ground (GTxGT checker tiles).
  const int GT = 8; const float GTS = (MAP_HALF*2)/GT;
  Vtx groundV[GT*GT*4]; int gv = 0;
  for (int tz = 0; tz < GT; tz++)
    for (int tx = 0; tx < GT; tx++) {
      float x = -MAP_HALF + tx*GTS, z = -MAP_HALF + tz*GTS;
      uint32_t c = ((tx+tz)&1) ? 0x3A7D44FF : 0x255030FF;
      uint16_t up = pack_norm(0,1,0);
      Vtx* q = &groundV[gv];
      q[0]=(Vtx){{(int16_t)x,0,(int16_t)z},c,up};
      q[1]=(Vtx){{(int16_t)(x+GTS),0,(int16_t)z},c,up};
      q[2]=(Vtx){{(int16_t)(x+GTS),0,(int16_t)(z+GTS)},c,up};
      q[3]=(Vtx){{(int16_t)x,0,(int16_t)(z+GTS)},c,up};
      gv += 4;
    }
  T3DVertPacked* groundP = malloc_uncached(sizeof(T3DVertPacked)*(GT*GT*4/2));
  pack_verts(groundV, GT*GT*4, groundP);

  // chunk B: platform boxes (8 verts each) + ramp quads (4 verts each).
  const int STRUCT_V = NUM_PLATS*8 + NUM_RAMPS*4;
  Vtx sv[NUM_PLATS*8 + NUM_RAMPS*4]; int si = 0;
  for (int i = 0; i < NUM_PLATS; i++) {
    const Rect* r = &PLATS[i];
    box_verts(&sv[si], (r->x0+r->x1)/2, PLAT_H/2, (r->z0+r->z1)/2,
              (r->x1-r->x0)/2, PLAT_H/2, (r->z1-r->z0)/2, 0x9090A0FF);
    si += 8;
  }
  for (int i = 0; i < NUM_RAMPS; i++) {
    const Ramp* r = &RAMPS[i];
    uint16_t up = pack_norm(0,1,0); uint32_t c = 0xB0B0C0FF;
    float yx0z0 = r->lo, yx1z0 = r->lo, yx0z1 = r->lo, yx1z1 = r->lo;
    if (r->axis==0) { yx0z0=yx0z1=r->lo; yx1z0=yx1z1=r->hi; }
    else            { yx0z0=yx1z0=r->lo; yx0z1=yx1z1=r->hi; }
    sv[si+0]=(Vtx){{(int16_t)r->x0,(int16_t)yx0z0,(int16_t)r->z0},c,up};
    sv[si+1]=(Vtx){{(int16_t)r->x1,(int16_t)yx1z0,(int16_t)r->z0},c,up};
    sv[si+2]=(Vtx){{(int16_t)r->x1,(int16_t)yx1z1,(int16_t)r->z1},c,up};
    sv[si+3]=(Vtx){{(int16_t)r->x0,(int16_t)yx0z1,(int16_t)r->z1},c,up};
    si += 4;
  }
  T3DVertPacked* structP = malloc_uncached(sizeof(T3DVertPacked)*(STRUCT_V/2));
  pack_verts(sv, STRUCT_V, structP);

  T3DMat4FP* idMat = malloc_uncached(sizeof(T3DMat4FP));
  t3d_mat4fp_from_srt_euler(idMat, (float[]){1,1,1}, (float[]){0,0,0}, (float[]){0,0,0});

  // record terrain into a display list (replayed once per viewport)
  rspq_block_begin();
  t3d_matrix_push(idMat);
  // ground in 64-vert chunks (16 tiles each) to respect the 70-vert load cap
  for (int off = 0; off < GT*GT*4; off += 64) {
    int cnt = (GT*GT*4 - off) > 64 ? 64 : (GT*GT*4 - off);
    t3d_vert_load(groundP + off/2, 0, cnt);
    for (int t = 0; t < cnt/4; t++) { int b=t*4; t3d_tri_draw(b,b+1,b+2); t3d_tri_draw(b,b+2,b+3); }
    t3d_tri_sync();
  }
  t3d_vert_load(structP, 0, STRUCT_V);
  for (int i = 0; i < NUM_PLATS; i++) draw_box_tris(i*8);
  int rb = NUM_PLATS*8;
  for (int i = 0; i < NUM_RAMPS; i++) { int b=rb+i*4; t3d_tri_draw(b,b+1,b+2); t3d_tri_draw(b,b+2,b+3); }
  t3d_tri_sync();
  t3d_matrix_pop(1);
  rspq_block_t* dplTerrain = rspq_block_end();

  // ---- sky cube: big unlit box, top deep-blue -> bottom pale (gradient) ----
  Vtx skyV[8];
  {
    static const int sx[8]={-1,1,1,-1,-1,1,1,-1}, sy[8]={-1,-1,1,1,-1,-1,1,1},
                     sz[8]={-1,-1,-1,-1,1,1,1,1};
    uint32_t top = 0x2A5CA8FF, bot = 0xAAD0F0FF; uint16_t up = pack_norm(0,1,0);
    for (int i = 0; i < 8; i++)
      skyV[i] = (Vtx){{(int16_t)sx[i],(int16_t)sy[i],(int16_t)sz[i]}, sy[i]>0?top:bot, up};
  }
  T3DVertPacked* skyVerts = malloc_uncached(sizeof(T3DVertPacked)*4);
  pack_verts(skyV, 8, skyVerts);
  T3DMat4FP* skyMat[NUM_TANKS];
  for (int i = 0; i < NUM_TANKS; i++) skyMat[i] = malloc_uncached(sizeof(T3DMat4FP));

  // ---- shield bubble: translucent pink octahedron (6 verts) ----
  Vtx octV[6];
  {
    static const int ox[6]={1,-1,0,0,0,0}, oy[6]={0,0,1,-1,0,0}, oz[6]={0,0,0,0,1,-1};
    uint32_t pc = 0xFF50C080; uint16_t up = pack_norm(0,1,0); // alpha 0x80 = ~50%
    for (int i = 0; i < 6; i++)
      octV[i] = (Vtx){{(int16_t)ox[i],(int16_t)oy[i],(int16_t)oz[i]}, pc, up};
  }
  T3DVertPacked* shieldVerts = malloc_uncached(sizeof(T3DVertPacked)*3);
  pack_verts(octV, 6, shieldVerts);
  T3DMat4FP* shieldMat[NUM_TANKS];
  for (int i = 0; i < NUM_TANKS; i++) shieldMat[i] = malloc_uncached(sizeof(T3DMat4FP));

  // ---- bullet cubes (one per weapon color) ----
  Vtx cubeV[8];
  T3DVertPacked* bulletVerts[NUM_WEAPONS];
  for (int w = 0; w < NUM_WEAPONS; w++) {
    box_verts(cubeV, 0,0,0, 1,1,1, WEAPONS[w].color);
    bulletVerts[w] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(cubeV, 8, bulletVerts[w]);
  }
  T3DMat4FP* bulletMatFP[MAX_BULLETS];
  for (int i = 0; i < MAX_BULLETS; i++) bulletMatFP[i] = malloc_uncached(sizeof(T3DMat4FP));

  // ---- destructible crates (intact + damaged colours) ----
  static const uint32_t CRATE_COL[2] = { 0xB5803AFF, 0x6E4A1EFF }; // wood, cracked
  T3DVertPacked* crateVerts[2];
  for (int k = 0; k < 2; k++) {
    box_verts(cubeV, 0,0,0, 1,1,1, CRATE_COL[k]);
    crateVerts[k] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(cubeV, 8, crateVerts[k]);
  }
  T3DMat4FP* crateMat[NUM_CRATES];
  // ground crates in the open channels, plus one on each platform top
  static const float CRATE_POS[NUM_CRATES][2] = {
    {0,-300},{0,300},{-300,0},{300,0},{0,-560},{-560,0},{560,0},
    {-320,-320},{320,-320},{-320,320},{320,320},{0,0} };
  for (int i = 0; i < NUM_CRATES; i++) {
    crateMat[i] = malloc_uncached(sizeof(T3DMat4FP));
    float cx = CRATE_POS[i][0], cz = CRATE_POS[i][1];
    crates[i] = (Crate){ cx, cz, terrain_height(cx, cz), 0, 0, CRATE_HP, 0, true };
  }

  // ---- pickup items (one cube per colour; spawned by destroyed crates) ----
  T3DVertPacked* itemVerts[NUM_ITYPES];
  for (int k = 0; k < NUM_ITYPES; k++) {
    box_verts(cubeV, 0,0,0, 1,1,1, ITEM_COL[k]);
    itemVerts[k] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(cubeV, 8, itemVerts[k]);
  }
  T3DMat4FP* itemMat[NUM_ITEMS];
  for (int i = 0; i < NUM_ITEMS; i++) {
    itemMat[i] = malloc_uncached(sizeof(T3DMat4FP));
    items[i].active = false;
  }

  // ---- explosion particles (cube per colour) ----
  T3DVertPacked* partVerts[NUM_PCOL];
  for (int k = 0; k < NUM_PCOL; k++) {
    box_verts(cubeV, 0,0,0, 1,1,1, PART_COL[k]);
    partVerts[k] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(cubeV, 8, partVerts[k]);
  }
  T3DMat4FP* partMat[MAX_PARTS];
  for (int i = 0; i < MAX_PARTS; i++) partMat[i] = malloc_uncached(sizeof(T3DMat4FP));

  // ---- tanks ----
  static const uint32_t TANK_COL[NUM_TANKS] = {
    0x3366FFFF, 0xFF3B30FF, 0x34C759FF, 0xFF9500FF };
  static const float START[NUM_TANKS][3] = {
    {-380,-380, 0.8f}, { 380,-380,-0.8f}, {-380,380, 2.3f}, { 380,380,-2.3f} };
  Tank tanks[NUM_TANKS];
  for (int i = 0; i < NUM_TANKS; i++) {
    Tank* t = &tanks[i];
    build_tank(t, TANK_COL[i]);
    t->px = START[i][0]; t->pz = START[i][1]; t->y = 0;
    t->bodyYaw = START[i][2]; t->turretYaw = START[i][2]; t->camYaw = START[i][2];
    t->weapon = 0; t->cooldown = i*8; t->stun = 0; t->vel = 0;
    t->health = HEALTH_MAX; t->hitFlash = 0; t->dead = 0;
    t->shield = 0; t->speed = 0; t->score = 0;
    t->boost = BOOST_MAX; t->boosting = false; t->wasBoost = false;
    t->prey = i; t->preyTimer = 0; t->stuck = 0;
    t->avoid = 0; t->avoidDir = 1.0f;
    t->prevx = t->px; t->prevz = t->pz;
    t->rng = 0x2545F491u + i*0x9E3779B9u;
  }

  // ---- lights & 2x2 viewports ----
  uint8_t colorAmbient[4] = {100,100,110,0xFF};
  uint8_t colorDir[4]     = {0xFF,0xFF,0xFF,0xFF};
  fm_vec3_t lightDirVec   = {{0.3f,0.9f,0.4f}};
  fm_vec3_norm(&lightDirVec, &lightDirVec);

  T3DViewport vp[NUM_TANKS];
  for (int i = 0; i < NUM_TANKS; i++) vp[i] = t3d_viewport_create();

  // ---- intro logo + title "TANK / ARENA" logos + spotlight floor (built once) ----
  Logo devLogo, titleLogo, arenaLogo;
  build_logo(&devLogo,   "jsuppe", 10.0f, 0xF0E6D2FF);   // warm off-white
  build_logo(&titleLogo, "tank",   12.0f, 0xF0E6D2FF);   // stacked two-line title
  build_logo(&arenaLogo, "arena",  12.0f, 0xE8A63CFF);   // ARENA in amber
  // spotlight floor pool: bright centre fading to black at the rim (drawn unlit)
  Vtx spotV[13];
  spotV[0] = (Vtx){{0,0,0}, 0x7A7A96FF, pack_norm(0,1,0)};
  for (int i = 0; i < 12; i++) {
    float a = i * (6.2831853f/12.0f);
    spotV[i+1] = (Vtx){{(int16_t)(cosf(a)*230), 0, (int16_t)(sinf(a)*230)},
                       0x08080EFF, pack_norm(0,1,0)};
  }
  T3DVertPacked* spotVerts = malloc_uncached(sizeof(T3DVertPacked)*7);
  pack_verts(spotV, 13, spotVerts);
  T3DMat4FP* spotMat = malloc_uncached(sizeof(T3DMat4FP));
  t3d_mat4fp_from_srt_euler(spotMat, (float[]){1,1,1}, (float[]){0,0,0}, (float[]){0,0,0});

  const float CAM_H = 150.0f, CAM_DIST = 170.0f;
  uint32_t frame = 0;
  int introT = 0;                  // frames elapsed in the dev-logo intro
  const int DEV_LAND = (devLogo.nLetter-1)*DROP_GAP + DROP_FALL; // last letter lands
  const int DEV_FADE = DEV_LAND + 200;     // hold the finished word, then fade to black
  const int DEV_END  = DEV_FADE + 55;      // hand off to the title screen
  int winner = -1, winTimer = 0;  // round-win banner
  float shake = 0;                 // screen-shake magnitude (decays)

  for (;;)
  {
    // ======== Update ======== //
    joypad_poll();
    gFrame = frame;
    joypad_buttons_t p1 = joypad_get_buttons_pressed(JOYPAD_PORT_1);

    // ---- game-flow state machine ----
    if (gameState == GS_DEVLOGO) {
      introT++;
      for (int L = 0; L < devLogo.nLetter; L++)          // thud as each letter lands
        if (introT - L*DROP_GAP == DROP_FALL) play_sfx(SFX_HIT, 0);
      if (introT >= DEV_END || p1.start) gameState = GS_TITLE;
    } else if (gameState == GS_TITLE) {
      if (p1.start) { gameState = GS_MENU; menuSel = 0; }
    } else if (gameState == GS_MENU) {
      if (p1.d_up   || p1.c_up)   menuSel = (menuSel + 3) & 3;   // D-pad or C-buttons
      if (p1.d_down || p1.c_down) menuSel = (menuSel + 1) & 3;
      if (p1.a) { numPlayers = menuSel + 1; diffSel = difficulty; gameState = GS_DIFF; }
    } else if (gameState == GS_DIFF) {
      if (p1.d_up   || p1.c_up)   diffSel = (diffSel + 2) % 3;   // 3 rows
      if (p1.d_down || p1.c_down) diffSel = (diffSel + 1) % 3;
      if (p1.b) { gameState = GS_MENU; }                  // B backs out to player count
      else if (p1.a) {                                    // A begins the chosen game
        difficulty = diffSel; numHumans = numPlayers;
        for (int i = 0; i < NUM_TANKS; i++) {             // fresh round
          Tank* t = &tanks[i];
          t->px = START[i][0]; t->pz = START[i][1]; t->y = 0;
          t->bodyYaw = t->turretYaw = t->camYaw = START[i][2];
          t->health = HEALTH_MAX; t->dead = 0; t->stun = 0; t->hitFlash = 0;
          t->vel = 0; t->score = 0; t->shield = 0; t->boost = BOOST_MAX;
          t->weapon = 0; t->cooldown = i*8; t->prevx = t->px; t->prevz = t->pz;
          for (int k = 0; k < NUM_ITYPES; k++) inv[i][k] = 0;
        }
        winner = -1; winTimer = 0;
        gameState = GS_PLAY;
      }
    } else if (gameState == GS_PLAY) {
      if (p1.start) { gameState = GS_PAUSE; pauseSel = 0; }   // Start pauses
      else for (int i = 0; i < numHumans; i++) {              // L/R cycle weapons
        joypad_buttons_t pb = joypad_get_buttons_pressed((joypad_port_t)i);
        if (pb.r) tanks[i].weapon = (tanks[i].weapon + 1) % NUM_WEAPONS;
        if (pb.l) tanks[i].weapon = (tanks[i].weapon + NUM_WEAPONS-1) % NUM_WEAPONS;
      }
    } else { // GS_PAUSE: resume, back to this game's menu, or quit to the launcher
      if (p1.d_up   || p1.c_up)   pauseSel = (pauseSel + 2) % 3;
      if (p1.d_down || p1.c_down) pauseSel = (pauseSel + 1) % 3;
      if (p1.start)  gameState = GS_PLAY;                     // Start resumes
      else if (p1.a) {
        if (pauseSel == 0) gameState = GS_PLAY;               // RESUME
        else if (pauseSel == 1) { gameState = GS_MENU; numHumans = 0; menuSel = numPlayers-1; } // MAIN MENU
        else tankQuit = true;                                // QUIT -> launcher
      }
    }

    if (tankQuit) return;   // player chose QUIT -> back to the launcher menu

    // ======== World simulation (title/menu background + play; frozen while paused) ======== //
    if (gameState != GS_DEVLOGO && gameState != GS_PAUSE)
    {
    // screen-shake decay + round-win banner (resets scores when it ends)
    if (shake > 0) { shake -= 0.6f; if (shake < 0) shake = 0; }
    if (gameState == GS_PLAY) {
      if (winTimer > 0) {
        if (--winTimer == 0) {
          for (int i = 0; i < NUM_TANKS; i++) tanks[i].score = 0;
          winner = -1;
        }
      } else {
        for (int i = 0; i < NUM_TANKS; i++)
          if (tanks[i].score >= WIN_SCORE) { winner = i; winTimer = 300; play_sfx(SFX_WIN, 0); break; }
      }
    }

    for (int i = 0; i < NUM_TANKS; i++) {
      Tank* t = &tanks[i];
      if (t->dead > 0) {                 // exploded: frozen until respawn
        if (--t->dead == 0) {            // respawn at start, full health
          t->health = HEALTH_MAX; t->vel = 0; t->stun = STUN_TIME; t->hitFlash = 0;
          t->px = START[i][0]; t->pz = START[i][1];
          t->bodyYaw = t->turretYaw = t->camYaw = START[i][2];
          t->prevx = t->px; t->prevz = t->pz;
          build_chassis(t);
          t3d_mat4fp_from_srt_euler(t->bodyMat, (float[]){TS,TS,TS},
            (float[]){0, t->bodyYaw, 0}, (float[]){t->px, t->y, t->pz});
          t3d_mat4fp_from_srt_euler(t->turretMat, (float[]){TS,TS,TS},
            (float[]){0, t->turretYaw, 0}, (float[]){t->px, t->y + 13.0f*TS, t->pz});
        }
        continue;
      }
      if (t->cooldown > 0) t->cooldown--;
      if (t->stun > 0)     t->stun--;
      if (t->hitFlash > 0) t->hitFlash--;

      float turn, move; bool fire;
      control_tank(t, i, tanks, &turn, &move, &fire);

      t->bodyYaw += turn * TURN_RATE;
      // boost: drains the meter while held + driving; refilled only by blue pickups
      bool boosting = t->boosting && t->boost > 0.5f && fabsf(move) > 0.1f;
      if (boosting && !t->wasBoost) play_sfx(SFX_BOOST, 0); // whoosh on boost start
      t->wasBoost = boosting;
      if (boosting) t->boost = fmaxf(0.0f, t->boost - BOOST_DRAIN);
      float surf = on_structure(t->px, t->pz) ? 1.0f : 0.75f; // green floor is slower
      float targetVel = move * MOVE_RATE * (t->speed > 0 ? 1.6f : 1.0f) * surf
                      * (boosting ? BOOST_MULT : 1.0f);
      t->vel += (targetVel - t->vel) * 0.18f;
      if (fabsf(t->vel) < 0.02f) t->vel = 0;
      float fwdX = fwd_x(t->bodyYaw), fwdZ = fwd_z(t->bodyYaw);
      float curY = terrain_height(t->px, t->pz);
      float nx = t->px + fwdX*t->vel, nz = t->pz + fwdZ*t->vel;
      if (spot_clear(nx, nz, curY)) { t->px = nx; t->pz = nz; }

      if (boosting) {                          // exhaust sparks out the back
        for (int n = 0; n < 2; n++) {
          for (int pi = 0; pi < MAX_PARTS; pi++) {
            if (parts[pi].life > 0) continue;
            parts[pi] = (Part){ t->px - fwdX*16, t->y + 6, t->pz - fwdZ*16,
              -fwdX*2.0f + (rng_unit()-0.5f)*1.5f, 1.0f + rng_unit()*1.5f,
              -fwdZ*2.0f + (rng_unit()-0.5f)*1.5f, 10, (int)(rng_unit()*2) };
            break;
          }
        }
      }

      // tread scroll: lugs grip backward when driving forward; a pivot scrolls
      // the two treads in opposite directions.
      float turnScroll = turn * TURN_RATE * 18.0f;
      t->treadL -= t->vel + turnScroll;
      t->treadR -= t->vel - turnScroll;

      if (fire && t->cooldown <= 0) {
        fire_bullet(t, i); t->cooldown = WEAPONS[t->weapon].cd;
        if (i >= numHumans) t->cooldown += DIFF_COOL[difficulty]; // AI fires slower on easy
        play_sfx(SFX_FIRE, t->weapon);
        float mfx = fwd_x(t->turretYaw), mfz = fwd_z(t->turretYaw); // muzzle flash
        for (int n = 0; n < 3; n++) {
          for (int pi = 0; pi < MAX_PARTS; pi++) {
            if (parts[pi].life > 0) continue;
            parts[pi] = (Part){ t->px+mfx*18, t->y+11, t->pz+mfz*18,
              mfx*1.5f+(rng_unit()-0.5f), 0.6f, mfz*1.5f+(rng_unit()-0.5f), 8, 1 };
            break;
          }
        }
      }

      if (i >= numHumans) { // stuck escape for AI tanks
        float moved = fabsf(t->px - t->prevx) + fabsf(t->pz - t->prevz);
        if (t->stun == 0 && moved < 0.3f) {
          if (++t->stuck > 40) { t->rng = t->rng*1664525u+1013904223u;
            t->bodyYaw += ((t->rng>>16)&1) ? 1.4f : -1.4f; t->stuck = 0; }
        } else t->stuck = 0;
      }
      t->prevx = t->px; t->prevz = t->pz;
    }

    // tanks shove each other apart when they overlap
    for (int it = 0; it < 2; it++)
      for (int a = 0; a < NUM_TANKS; a++)
        for (int c = a+1; c < NUM_TANKS; c++) {
          if (tanks[a].dead > 0 || tanks[c].dead > 0) continue;
          float dx = tanks[c].px - tanks[a].px, dz = tanks[c].pz - tanks[a].pz;
          float d2 = dx*dx + dz*dz, md = 2*TANK_R;
          if (d2 < md*md && d2 > 0.0001f) {
            float d = sqrtf(d2), push = (md-d)*0.5f, ux = dx/d, uz = dz/d;
            float ay = terrain_height(tanks[a].px, tanks[a].pz);
            float cy = terrain_height(tanks[c].px, tanks[c].pz);
            if (spot_clear(tanks[a].px-ux*push, tanks[a].pz-uz*push, ay)) {
              tanks[a].px -= ux*push; tanks[a].pz -= uz*push; }
            if (spot_clear(tanks[c].px+ux*push, tanks[c].pz+uz*push, cy)) {
              tanks[c].px += ux*push; tanks[c].pz += uz*push; }
          }
        }

    // tanks shove crates (wall-checked so a crate can't be pushed into a base)
    for (int i = 0; i < NUM_TANKS; i++) {
      if (tanks[i].dead > 0) continue;
      for (int c = 0; c < NUM_CRATES; c++) {
        if (!crates[c].alive) continue;
        float dx = crates[c].x - tanks[i].px, dz = crates[c].z - tanks[i].pz;
        float d2 = dx*dx + dz*dz, md = TANK_R + CRATE_R;
        if (d2 < md*md && d2 > 0.0001f) {
          float d = sqrtf(d2), ux = dx/d, uz = dz/d, ov = md - d, sp = fabsf(tanks[i].vel);
          if (crate_can(&crates[c], crates[c].x+ux*ov, crates[c].z+uz*ov)) {
            crates[c].x += ux*ov; crates[c].z += uz*ov;
          } else { tanks[i].px += ux*ov; tanks[i].pz += uz*ov; } // crate stuck: stop the tank
          crates[c].vx += ux*(sp*0.5f + 0.4f); crates[c].vz += uz*(sp*0.5f + 0.4f);
        }
      }
    }
    for (int a = 0; a < NUM_CRATES; a++) {
      if (!crates[a].alive) continue;
      for (int c = a+1; c < NUM_CRATES; c++) {
        if (!crates[c].alive) continue;
        float dx = crates[c].x - crates[a].x, dz = crates[c].z - crates[a].z;
        float d2 = dx*dx + dz*dz, md = 2*CRATE_R;
        if (d2 < md*md && d2 > 0.0001f) {
          float d = sqrtf(d2), push = (md-d)*0.5f, ux = dx/d, uz = dz/d;
          if (crate_can(&crates[a], crates[a].x-ux*push, crates[a].z-uz*push)) {
            crates[a].x -= ux*push; crates[a].z -= uz*push; }
          if (crate_can(&crates[c], crates[c].x+ux*push, crates[c].z+uz*push)) {
            crates[c].x += ux*push; crates[c].z += uz*push; }
        }
      }
    }
    for (int c = 0; c < NUM_CRATES; c++) {
      Crate* cr = &crates[c];
      if (!cr->alive) {                         // destroyed: respawn after a delay
        if (--cr->respawn <= 0) {
          cr->x = CRATE_POS[c][0]; cr->z = CRATE_POS[c][1];
          cr->y = terrain_height(cr->x, cr->z);
          cr->vx = cr->vz = 0; cr->health = CRATE_HP; cr->alive = true;
        }
        continue;
      }
      float nx = cr->x + cr->vx, nz = cr->z + cr->vz;
      if (crate_can(cr, nx, cr->z)) cr->x = nx; else cr->vx = 0;
      if (crate_can(cr, cr->x, nz)) cr->z = nz; else cr->vz = 0;
      cr->vx *= 0.84f; cr->vz *= 0.84f;
      float s = CRATE_R * (0.55f + 0.45f * cr->health / (float)CRATE_HP); // shrink w/ damage
      t3d_mat4fp_from_srt_euler(crateMat[c], (float[]){s,s,s},
        (float[]){0,0,0}, (float[]){cr->x, cr->y + s, cr->z});
    }

    // finalize tank positions/height + matrices (after all shoving)
    for (int i = 0; i < NUM_TANKS; i++) {
      Tank* t = &tanks[i];
      if (t->dead > 0) continue;
      t->px = fmaxf(-MAP_HALF, fminf(MAP_HALF, t->px));
      t->pz = fmaxf(-MAP_HALF, fminf(MAP_HALF, t->pz));
      t->y += (terrain_height(t->px, t->pz) - t->y) * 0.3f;
      build_chassis(t); // re-pack with the scrolled tread rungs
      t3d_mat4fp_from_srt_euler(t->bodyMat, (float[]){TS,TS,TS},
        (float[]){0, t->bodyYaw, 0}, (float[]){t->px, t->y, t->pz});
      t3d_mat4fp_from_srt_euler(t->turretMat, (float[]){TS,TS,TS},
        (float[]){0, t->turretYaw, 0}, (float[]){t->px, t->y + 13.0f*TS, t->pz});
    }

    // bullets
    for (int b = 0; b < MAX_BULLETS; b++) {
      Bullet* bl = &bullets[b];
      if (bl->life <= 0) continue;
      bl->x += bl->vx; bl->z += bl->vz;
      if (--bl->life <= 0) continue;
      if (fabsf(bl->x) > MAP_HALF || fabsf(bl->z) > MAP_HALF) { bl->life = 0; continue; }
      // blocked by a platform/ramp wall: bullet is below the ground surface there
      if (terrain_height(bl->x, bl->z) > bl->y) { bl->life = 0; continue; }
      for (int c = 0; c < NUM_CRATES; c++) {           // crates: block + shove + damage
        if (!crates[c].alive) continue;
        float dx = crates[c].x - bl->x, dz = crates[c].z - bl->z;
        float r = CRATE_R + WEAPONS[bl->weapon].size;
        if (dx*dx + dz*dz < r*r) {
          float sp = sqrtf(bl->vx*bl->vx + bl->vz*bl->vz);
          if (sp > 0.001f) {
            float k = WEAPONS[bl->weapon].knock;
            crates[c].vx += bl->vx/sp * k; crates[c].vz += bl->vz/sp * k;
          }
          crates[c].health -= WEAPONS[bl->weapon].dmg;
          if (crates[c].health <= 0) {     // destroyed: drop a pickup, respawn later
            spawn_explosion(crates[c].x, crates[c].y + CRATE_R, crates[c].z);
            play_sfx(SFX_EXPL, 0);
            drop_item(crates[c].x, crates[c].z);
            crates[c].alive = false; crates[c].respawn = 300;
          }
          bl->life = 0; break;
        }
      }
      if (bl->life <= 0) continue;
      for (int j = 0; j < NUM_TANKS; j++) {
        if (j == bl->owner || tanks[j].dead > 0) continue;
        float dx = tanks[j].px - bl->x, dz = tanks[j].pz - bl->z;
        float r = TANK_R + WEAPONS[bl->weapon].size;
        if (dx*dx + dz*dz < r*r) {
          bl->life = 0;
          tanks[j].hitFlash = 16;
          play_sfx(SFX_HIT, 0);
          int dmg = WEAPONS[bl->weapon].dmg;
          if (tanks[j].shield > 0) {        // shield pool absorbs first
            int ab = tanks[j].shield < dmg ? tanks[j].shield : dmg;
            tanks[j].shield -= ab; dmg -= ab;
          }
          if (dmg > 0) {                     // remainder hits health
            tanks[j].stun = STUN_TIME;
            tanks[j].health -= dmg;
            if (tanks[j].health <= 0) {      // destroyed: explode + remove for 3s
              spawn_explosion(tanks[j].px, tanks[j].y + 8.0f, tanks[j].pz);
              play_sfx(SFX_EXPL, 1);
              tanks[j].dead = 180;
              if (bl->owner != j) tanks[bl->owner].score++;  // credit the kill
              shake = 9.0f;
            }
          }
          break;
        }
      }
      if (bl->life > 0) {
        float sz = WEAPONS[bl->weapon].size;
        t3d_mat4fp_from_srt_euler(bulletMatFP[b], (float[]){sz,sz,sz},
          (float[]){0,0,0}, (float[]){bl->x, bl->y, bl->z});
      }
    }

    // pickup items: bounce + spin; collected on touch; respawn after a while
    for (int i = 0; i < NUM_ITEMS; i++) {
      Item* it = &items[i];
      if (!it->active) continue;
      for (int j = 0; j < NUM_TANKS; j++) {
        if (tanks[j].dead > 0) continue;
        float dx = tanks[j].px - it->x, dz = tanks[j].pz - it->z;
        if (dx*dx + dz*dz < (TANK_R+ITEM_R)*(TANK_R+ITEM_R)) {
          inv[j][it->type]++;
          play_sfx(SFX_PICKUP, it->type);
          switch (it->type) {                       // power-ups by colour
            case 0: break;                                    // gold  = just a collectible
            case 1: tanks[j].boost = BOOST_MAX; break;        // blue  = refill boost
            case 2: tanks[j].shield = SHIELD_MAX; break;      // pink  = shield pool
            case 3: tanks[j].health = HEALTH_MAX; break;      // green = refill health
          }
          it->active = false; break;
        }
      }
      if (!it->active) continue;
      float bob = 9.0f + sinf(frame*0.10f + i) * 5.0f;   // bounce
      float spin = frame * 0.06f;                          // rotate
      t3d_mat4fp_from_srt_euler(itemMat[i], (float[]){7,7,7},
        (float[]){0.5f, spin, 0}, (float[]){it->x, terrain_height(it->x,it->z)+bob, it->z});
    }

    // explosion particles: fly out, fall, fade out (shrink)
    for (int i = 0; i < MAX_PARTS; i++) {
      Part* p = &parts[i];
      if (p->life <= 0) continue;
      p->x += p->vx; p->y += p->vy; p->z += p->vz;
      p->vy -= 0.45f;
      if (p->y < 0) { p->y = 0; p->vy *= -0.4f; }   // bounce off the ground
      if (--p->life > 0) {
        float sz = 2.5f + 4.5f * (p->life / 54.0f);
        t3d_mat4fp_from_srt_euler(partMat[i], (float[]){sz,sz,sz},
          (float[]){frame*0.2f, frame*0.3f, 0}, (float[]){p->x, p->y, p->z});
      }
    }

    }  // ======== end world simulation ========

    // ======== Draw ======== //
    rdpq_attach(display_get(), display_get_zbuf());
    t3d_frame_start();

    // -------- developer logo intro (its own scene) --------
    if (gameState == GS_DEVLOGO) {
      t3d_screen_clear_color(RGBA32(6, 6, 10, 0));   // dark room
      t3d_screen_clear_depth();
      t3d_viewport_set_area(&vp[0], 0, 0, 320, 240);
      float orbit = introT * 0.016f;                  // camera pans around
      fm_vec3_t eye = {{ sinf(orbit)*250.0f, 120.0f, cosf(orbit)*250.0f }};
      fm_vec3_t ctr = {{ 0.0f, 42.0f, 0.0f }};
      t3d_viewport_set_projection(&vp[0], T3D_DEG_TO_RAD(55.0f), 20.0f, 1200.0f);
      t3d_viewport_look_at(&vp[0], &eye, &ctr, &(fm_vec3_t){{0,1,0}});
      t3d_viewport_attach(&vp[0]);
      rdpq_mode_combiner(RDPQ_COMBINER_SHADE);
      uint8_t amb[4] = {40,40,52,255}, dir[4] = {255,250,235,255};
      fm_vec3_t ld = {{0.1f, 0.95f, 0.25f}}; fm_vec3_norm(&ld, &ld);
      t3d_light_set_ambient(amb);
      t3d_light_set_directional(0, dir, &ld);
      t3d_light_set_count(1);
      // spotlight pool on the floor (unlit vertex-gradient fan)
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_NO_LIGHT | T3D_FLAG_DEPTH);
      t3d_matrix_push(spotMat);
      t3d_vert_load(spotVerts, 0, 13);
      t3d_matrix_pop(1);
      for (int tr = 0; tr < 12; tr++) t3d_tri_draw(0, tr+1, (tr+1)%12 + 1);
      t3d_tri_sync();
      // solid vector letters drop in one at a time and settle
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_DEPTH | T3D_FLAG_CULL_FRONT);
      float baseY = devLogo.cell * 0.5f;
      for (int L = 0; L < devLogo.nLetter; L++) {
        int age = introT - L*DROP_GAP;
        if (age < 0 || devLogo.lStrokes[L] == 0) continue; // not dropped yet
        float yoff = logo_drop(age);
        t3d_mat4fp_from_srt_euler(devLogo.lmat[L], (float[]){1,1,1},
          (float[]){0,0,0}, (float[]){0, baseY + yoff, 0});
        t3d_matrix_push(devLogo.lmat[L]);
        t3d_vert_load(devLogo.lv[L], 0, devLogo.lStrokes[L]*8);
        t3d_matrix_pop(1);
        for (int s = 0; s < devLogo.lStrokes[L]; s++) draw_box_tris(s*8);
        t3d_tri_sync();
      }
      if (introT >= DEV_FADE) {                        // fade to black at the end
        int a = (introT - DEV_FADE) * 255 / (DEV_END - DEV_FADE);
        if (a > 255) a = 255;
        rdpq_sync_pipe(); rdpq_set_scissor(0,0,320,240);
        rdpq_set_mode_standard(); rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
        rdpq_set_prim_color(RGBA32(0,0,0,a));
        rdpq_fill_rectangle(0,0,320,240);
      }
      rdpq_detach_show();
      while (audio_can_write()) { short* ab = audio_write_begin();
        audio_render(ab, audio_get_buffer_length()); audio_write_end(); }
      frame++;
      continue;                                        // skip the game render
    }

    // -------- game render (title/menu background + play/paused) --------
    bool playing = (gameState == GS_PLAY || gameState == GS_PAUSE);
    bool attract = !playing;                         // title/menu dim the world + show a logo
    int nView, vrx[4], vry[4], vrw[4], vrh[4], vt[4];
    setup_layout(playing ? numPlayers : 4, vp, &nView, vrx, vry, vrw, vrh, vt);
    uint8_t ambUse[4], dirUse[4];                      // dim the world behind the title/menu
    for (int k = 0; k < 4; k++) {
      ambUse[k] = attract ? colorAmbient[k]/2 : colorAmbient[k];
      dirUse[k] = (k==3) ? 255 : (attract ? (uint8_t)(colorDir[k]*3/5) : colorDir[k]);
    }
    t3d_screen_clear_color(RGBA32(92, 152, 208, 0));
    t3d_screen_clear_depth();

    for (int v = 0; v < nView; v++) {
      Tank* pt = &tanks[vt[v]];
      // camera lazily orbits to sit behind wherever the turret is aiming
      pt->camYaw += wrap_pi(pt->turretYaw - pt->camYaw) * 0.05f;
      float ax = fwd_x(pt->camYaw), az = fwd_z(pt->camYaw); // aim forward
      float shx = shake > 0 ? (rng_unit()*2-1)*shake : 0;
      float shy = shake > 0 ? (rng_unit()*2-1)*shake : 0;
      fm_vec3_t camTarget = {{pt->px + ax*20.0f, pt->y + 6.0f, pt->pz + az*20.0f}};
      fm_vec3_t camPos    = {{pt->px - ax*CAM_DIST + shx, pt->y + CAM_H + shy, pt->pz - az*CAM_DIST}};
      t3d_viewport_set_projection(&vp[v], T3D_DEG_TO_RAD(60.0f), 20.0f, 1800.0f);
      t3d_viewport_look_at(&vp[v], &camPos, &camTarget, &(fm_vec3_t){{0,1,0}});
      t3d_viewport_attach(&vp[v]);

      rdpq_mode_combiner(RDPQ_COMBINER_SHADE);
      t3d_light_set_ambient(ambUse);
      t3d_light_set_directional(0, dirUse, &lightDirVec);
      t3d_light_set_count(1);
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_DEPTH);

      rspq_block_run(dplTerrain);

      for (int i = 0; i < NUM_TANKS; i++) {
        Tank* t = &tanks[i];
        if (t->dead > 0) continue;                        // exploded: not drawn
        if (t->stun > 0 && (t->stun/3)%2 == 0) continue; // blink when hit
        t3d_matrix_push(t->bodyMat);
        t3d_vert_load(t->chassis, 0, 56);
        t3d_matrix_pop(1);
        draw_box_tris(0); draw_box_tris(8); draw_box_tris(16);
        draw_box_tris(24); draw_box_tris(32); draw_box_tris(40); draw_box_tris(48);
        t3d_tri_sync();
        t3d_matrix_push(t->turretMat);
        t3d_vert_load(t->turret, 0, 16);
        t3d_matrix_pop(1);
        draw_box_tris(0); draw_box_tris(8);
        t3d_tri_sync();
      }
      for (int b = 0; b < MAX_BULLETS; b++) {
        if (bullets[b].life <= 0) continue;
        t3d_matrix_push(bulletMatFP[b]);
        t3d_vert_load(bulletVerts[bullets[b].weapon], 0, 8);
        t3d_matrix_pop(1);
        draw_box_tris(0); t3d_tri_sync();
      }
      for (int c = 0; c < NUM_CRATES; c++) {
        if (!crates[c].alive) continue;
        int ci = crates[c].health <= CRATE_HP/2 ? 1 : 0; // cracked when half-dead
        t3d_matrix_push(crateMat[c]);
        t3d_vert_load(crateVerts[ci], 0, 8);
        t3d_matrix_pop(1);
        draw_box_tris(0); t3d_tri_sync();
      }
      for (int i = 0; i < NUM_ITEMS; i++) {
        if (!items[i].active) continue;
        t3d_matrix_push(itemMat[i]);
        t3d_vert_load(itemVerts[items[i].type], 0, 8);
        t3d_matrix_pop(1);
        draw_box_tris(0); t3d_tri_sync();
      }
      for (int i = 0; i < MAX_PARTS; i++) {
        if (parts[i].life <= 0) continue;
        t3d_matrix_push(partMat[i]);
        t3d_vert_load(partVerts[parts[i].ci], 0, 8);
        t3d_matrix_pop(1);
        draw_box_tris(0); t3d_tri_sync();
      }
      // shield bubbles: translucent pink octahedron that rotates + pulses (warp)
      rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_NO_LIGHT | T3D_FLAG_DEPTH);
      for (int i = 0; i < NUM_TANKS; i++) {
        Tank* t = &tanks[i];
        if (t->dead > 0 || t->shield <= 0) continue;
        float r = 17.0f * (1.0f + 0.12f*sinf(frame*0.25f + i));   // pulse
        t3d_mat4fp_from_srt_euler(shieldMat[i], (float[]){r,r,r},
          (float[]){frame*0.05f, frame*0.07f, frame*0.03f},        // tumbling warp
          (float[]){t->px, t->y + 8.0f, t->pz});
        t3d_matrix_push(shieldMat[i]);
        t3d_vert_load(shieldVerts, 0, 6);
        t3d_matrix_pop(1);
        for (int tr = 0; tr < 8; tr++)
          t3d_tri_draw(OCTA_TRI[tr][0], OCTA_TRI[tr][1], OCTA_TRI[tr][2]);
        t3d_tri_sync();
      }
      rdpq_mode_blender(0);   // back to opaque

      // skybox LAST: huge unlit box centred on the tank, depth-tested so it only
      // fills background pixels (where no closer geometry was drawn).
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_NO_LIGHT | T3D_FLAG_DEPTH);
      t3d_mat4fp_from_srt_euler(skyMat[v], (float[]){1200,1200,1200},
        (float[]){0,0,0}, (float[]){pt->px, -300.0f, pt->pz});
      t3d_matrix_push(skyMat[v]);
      t3d_vert_load(skyVerts, 0, 8);
      t3d_matrix_pop(1);
      draw_box_tris(0); t3d_tri_sync();
    }

    // -------- title/menu: "TANK / ARENA" 3D logo over the dimmed game --------
    if (attract) {
      rdpq_sync_pipe();
      t3d_screen_clear_depth();                          // logo sits on top of all
      t3d_viewport_set_area(&vp[0], 0, 0, 320, 240);
      fm_vec3_t leye = {{0, 62.0f, -250.0f}}, lctr = {{0, 62.0f, 0.0f}};
      t3d_viewport_set_projection(&vp[0], T3D_DEG_TO_RAD(50.0f), 20.0f, 1200.0f);
      t3d_viewport_look_at(&vp[0], &leye, &lctr, &(fm_vec3_t){{0,1,0}});
      t3d_viewport_attach(&vp[0]);
      rdpq_mode_combiner(RDPQ_COMBINER_SHADE);
      uint8_t la[4] = {80,80,105,255}, ldr[4] = {255,250,235,255};
      fm_vec3_t ld = {{0.2f, 0.8f, -0.4f}}; fm_vec3_norm(&ld, &ld);
      t3d_light_set_ambient(la);
      t3d_light_set_directional(0, ldr, &ld);
      t3d_light_set_count(1);
      // cull back faces so overlapping strokes don't z-fight at the joints
      t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_DEPTH | T3D_FLAG_CULL_FRONT);
      float bob = sinf(frame*0.05f)*4.0f, spin = frame*0.03f;
      draw_logo_spin(&titleLogo, 66.0f + bob, spin);     // TANK on top
      draw_logo_spin(&arenaLogo, -6.0f + bob, spin);     // ARENA below (amber)
    }

    rdpq_sync_pipe();
    rdpq_set_scissor(0, 0, 320, 240);

    if (playing) {
      // dead views fade to black (alpha-blended overlay)
      rdpq_set_mode_standard();
      rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
      rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
      for (int v = 0; v < nView; v++) {
        Tank* tk = &tanks[vt[v]];
        if (tk->dead <= 0) continue;
        int dd = tk->dead, fsd = 180 - dd, alpha = 255;
        if (fsd < 30)      alpha = 0;
        else if (fsd < 62) alpha = (fsd-30) * 8;
        else if (dd < 24)  alpha = dd * 10;
        alpha = alpha > 255 ? 255 : (alpha < 0 ? 0 : alpha);
        rdpq_set_prim_color(RGBA32(0,0,0,alpha));
        rdpq_fill_rectangle(vrx[v], vry[v], vrx[v]+vrw[v], vry[v]+vrh[v]);
      }
      // black frame around each view = split-screen dividers (works any layout)
      rdpq_set_mode_fill(RGBA32(0,0,0,255));
      if (nView == 3) {                 // centred bottom view: fill the empty corners
        rdpq_fill_rectangle(0, 120, 80, 240);
        rdpq_fill_rectangle(240, 120, 320, 240);
      }
      for (int v = 0; v < nView; v++) {
        int x0=vrx[v], y0=vry[v], x1=vrx[v]+vrw[v], y1=vry[v]+vrh[v];
        rdpq_fill_rectangle(x0, y0, x1, y0+2); rdpq_fill_rectangle(x0, y1-2, x1, y1);
        rdpq_fill_rectangle(x0, y0, x0+2, y1); rdpq_fill_rectangle(x1-2, y0, x1, y1);
      }
      // per-view: hit-flash border + health/shield/boost bars + item squares
      for (int v = 0; v < nView; v++) {
        Tank* tk = &tanks[vt[v]];
        int x0=vrx[v], y0=vry[v], x1=vrx[v]+vrw[v], y1=vry[v]+vrh[v];
        if (tk->dead > 0) continue;
        if (tk->hitFlash > 0) {
          rdpq_set_fill_color(RGBA32(235,40,40,255));
          rdpq_fill_rectangle(x0,y0,x1,y0+4); rdpq_fill_rectangle(x0,y1-4,x1,y1);
          rdpq_fill_rectangle(x0,y0,x0+4,y1); rdpq_fill_rectangle(x1-4,y0,x1,y1);
        }
        int hx=x0+4, hy=y0+20, bw=32, fw=bw*tk->health/HEALTH_MAX; if (fw<0) fw=0;
        rdpq_set_fill_color(RGBA32(80,20,20,255));   rdpq_fill_rectangle(hx,hy,hx+bw,hy+3);
        rdpq_set_fill_color(RGBA32(60,210,70,255));  rdpq_fill_rectangle(hx,hy,hx+fw,hy+3);
        if (tk->shield > 0) { int sfw=bw*tk->shield/SHIELD_MAX;
          rdpq_set_fill_color(RGBA32(255,90,200,255)); rdpq_fill_rectangle(hx,hy,hx+sfw,hy+3); }
        int bfw=(int)(bw*tk->boost/BOOST_MAX);
        rdpq_set_fill_color(RGBA32(24,32,60,255));   rdpq_fill_rectangle(hx,hy+5,hx+bw,hy+8);
        rdpq_set_fill_color(RGBA32(90,180,255,255)); rdpq_fill_rectangle(hx,hy+5,hx+bfw,hy+8);
        int ix = x1-10;
        for (int k=0;k<NUM_ITYPES;k++){ if (inv[vt[v]][k]<=0) continue;
          rdpq_set_fill_color(color_from_packed32(ITEM_COL[k]));
          rdpq_fill_rectangle(ix-9, y0+10, ix, y0+19); ix -= 16; }
      }
      // labels + item counts (text)
      for (int v = 0; v < nView; v++) {
        Tank* tk = &tanks[vt[v]];
        int x0=vrx[v], y0=vry[v], x1=vrx[v]+vrw[v];
        if (tk->dead > 0) continue;
        rdpq_text_printf(NULL, HUD_FONT, x0+4, y0+10, "P%d %s  K%d",
          vt[v]+1, WEAPONS[tk->weapon].name, tk->score);
        int ix = x1-10;
        for (int k=0;k<NUM_ITYPES;k++){ if (inv[vt[v]][k]<=0) continue;
          rdpq_text_printf(NULL, HUD_FONT, ix-9, y0+20, "%d", inv[vt[v]][k]); ix -= 16; }
      }
      if (winTimer > 0 && winner >= 0) {
        rdpq_set_mode_fill(RGBA32(0,0,0,255));
        rdpq_fill_rectangle(0, 108, 320, 132);
        rdpq_text_printf(NULL, HUD_FONT, 116, 116, "PLAYER %d WINS!", winner + 1);
      }
      // pause menu over the frozen game
      if (gameState == GS_PAUSE) {
        static const char* PM[3] = {"RESUME", "MAIN MENU", "QUIT TO GAMES"};
        rdpq_sync_pipe();
        rdpq_set_mode_standard();
        rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
        rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
        rdpq_set_prim_color(RGBA32(0,0,0,150));
        rdpq_fill_rectangle(0, 0, 320, 240);              // dim the whole screen
        rdpq_set_prim_color(RGBA32(0,0,0,205));
        rdpq_fill_rectangle(96, 92, 224, 174);            // panel
        for (int m = 0; m < 3; m++) if (m == pauseSel) {
          rdpq_set_prim_color(RGBA32(60,110,220,205));
          rdpq_fill_rectangle(100, 116 + m*18 - 2, 220, 116 + m*18 + 13);
        }
        rdpq_text_printf(NULL, HUD_FONT, 132, 104, "PAUSED");
        for (int m = 0; m < 3; m++)
          rdpq_text_printf(NULL, HUD_FONT, 110, 116 + m*18 + 9, "%s%s",
            m == pauseSel ? "> " : "  ", PM[m]);
      }
    } else if (gameState == GS_TITLE) {
      if ((frame/24) & 1)                                // blinking prompt
        rdpq_text_printf(NULL, HUD_FONT, 122, 192, "PRESS START");
      rdpq_text_printf(NULL, HUD_FONT, 96, 216, "a game by jsuppe");
    } else if (gameState == GS_MENU) {
      static const char* MI[4] = {"1 PLAYER","2 PLAYERS","3 PLAYERS","4 PLAYERS"};
      rdpq_set_mode_standard();
      rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
      rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
      rdpq_set_prim_color(RGBA32(0,0,0,190));
      rdpq_fill_rectangle(96, 118, 224, 212);            // menu backing panel
      for (int m = 0; m < 4; m++) {
        int yy = 126 + m*20;
        if (m == menuSel) {
          rdpq_set_prim_color(RGBA32(60,110,220,205));    // highlight selected
          rdpq_fill_rectangle(100, yy-2, 220, yy+15);
        }
      }
      for (int m = 0; m < 4; m++)
        rdpq_text_printf(NULL, HUD_FONT, 118, 126 + m*20 + 9, "%s%s",
          m == menuSel ? "> " : "  ", MI[m]);
    } else { // GS_DIFF
      static const char* DI[3] = {"EASY","MEDIUM","HARD"};
      rdpq_set_mode_standard();
      rdpq_mode_combiner(RDPQ_COMBINER_FLAT);
      rdpq_mode_blender(RDPQ_BLENDER_MULTIPLY);
      rdpq_set_prim_color(RGBA32(0,0,0,190));
      rdpq_fill_rectangle(96, 122, 224, 208);            // difficulty panel
      for (int m = 0; m < 3; m++) if (m == diffSel) {
        rdpq_set_prim_color(RGBA32(60,110,220,205));
        rdpq_fill_rectangle(100, 146 + m*20 - 2, 220, 146 + m*20 + 15);
      }
      rdpq_text_printf(NULL, HUD_FONT, 122, 134, "DIFFICULTY");
      for (int m = 0; m < 3; m++)
        rdpq_text_printf(NULL, HUD_FONT, 126, 146 + m*20 + 9, "%s%s",
          m == diffSel ? "> " : "  ", DI[m]);
    }

    rdpq_detach_show();

    // pump the audio: fill every free AI buffer with freshly-synthesized samples
    while (audio_can_write()) {
      short* abuf = audio_write_begin();
      audio_render(abuf, audio_get_buffer_length());
      audio_write_end();
    }
    frame++;
  }
}
