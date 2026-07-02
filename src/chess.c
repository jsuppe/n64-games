// Chess (3D board) — module entered from the launcher. v1 stub: renders an 8x8
// board with placeholder piece blocks in their starting squares under a slowly
// orbiting camera. Real pieces, selection, movement and rules come next.
#include <libdragon.h>
#include <t3d/t3d.h>
#include <math.h>
#include "chess.h"

// ---- geometry helpers (file-local; separate from tank's copies) ------------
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

#define CHESS_FONT 1
#define TSQ 18.0f            // board square size

static bool built = false;   // resources built once (survives re-entry)
static T3DVertPacked *tileV[2], *pieceV[2];
static T3DMat4FP *tileMat[64], *pieceMat[32];
static int tileCol[64], pieceCount, pieceSide[32];
static T3DViewport vp;

// square centre in world coords (files c=0..7 on X, ranks r=0..7 on Z)
static void sq_pos(int r, int c, float* x, float* z) {
  *x = (c - 3.5f) * TSQ; *z = (r - 3.5f) * TSQ;
}

static void chess_build(void) {
  Vtx v[8];
  // board tiles: thin boxes, light/dark
  static const uint32_t TILECOL[2] = { 0xEAD9B0FF, 0x9A6B3FFF };
  for (int k = 0; k < 2; k++) {
    box_verts(v, 0,0,0, TSQ*0.5f, 1.5f, TSQ*0.5f, TILECOL[k]);
    tileV[k] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(v, 8, tileV[k]);
  }
  for (int r = 0, i = 0; r < 8; r++) for (int c = 0; c < 8; c++, i++) {
    float x, z; sq_pos(r, c, &x, &z);
    tileMat[i] = malloc_uncached(sizeof(T3DMat4FP));
    t3d_mat4fp_from_srt_euler(tileMat[i], (float[]){1,1,1}, (float[]){0,0,0}, (float[]){x,0,z});
    tileCol[i] = (r + c) & 1;
  }
  // placeholder pieces: unit boxes, white/black, sized per piece type
  static const uint32_t PCOL[2] = { 0xF0F0E6FF, 0x2A2A2EFF };
  for (int k = 0; k < 2; k++) {
    box_verts(v, 0,0,0, 1,1,1, PCOL[k]);
    pieceV[k] = malloc_uncached(sizeof(T3DVertPacked)*4);
    pack_verts(v, 8, pieceV[k]);
  }
  static const float backH[8] = { 9, 11, 12, 16, 18, 12, 11, 9 }; // R N B Q K B N R
  pieceCount = 0;
  for (int side = 0; side < 2; side++) {
    int backRow = side ? 7 : 0, pawnRow = side ? 6 : 1;
    for (int c = 0; c < 8; c++) {
      float x, z;
      // back-rank piece
      sq_pos(backRow, c, &x, &z);
      float h = backH[c], w = 3.6f;
      pieceMat[pieceCount] = malloc_uncached(sizeof(T3DMat4FP));
      t3d_mat4fp_from_srt_euler(pieceMat[pieceCount], (float[]){w, h*0.5f, w},
        (float[]){0,0,0}, (float[]){x, h*0.5f + 3.0f, z});
      pieceSide[pieceCount++] = side;
      // pawn
      sq_pos(pawnRow, c, &x, &z);
      pieceMat[pieceCount] = malloc_uncached(sizeof(T3DMat4FP));
      t3d_mat4fp_from_srt_euler(pieceMat[pieceCount], (float[]){3.0f, 3.5f, 3.0f},
        (float[]){0,0,0}, (float[]){x, 3.5f + 3.0f, z});
      pieceSide[pieceCount++] = side;
    }
  }
  vp = t3d_viewport_create();
  t3d_viewport_set_area(&vp, 0, 0, 320, 240);
  built = true;
}

void chess_run(void)
{
  if (!built) chess_build();

  uint8_t amb[4] = {90,90,105,255}, dir[4] = {255,250,240,255};
  fm_vec3_t ld = {{0.3f, 0.9f, 0.35f}}; fm_vec3_norm(&ld, &ld);
  uint32_t frame = 0;

  for (;;)
  {
    joypad_poll();
    joypad_buttons_t p = joypad_get_buttons_pressed(JOYPAD_PORT_1);
    if (p.start || p.b) return;               // back to the launcher

    float a = frame * 0.008f;                  // slowly orbit the board
    fm_vec3_t eye = {{ sinf(a)*150.0f, 165.0f, cosf(a)*150.0f }};
    fm_vec3_t at  = {{ 0, 0, 0 }};

    rdpq_attach(display_get(), display_get_zbuf());
    t3d_frame_start();
    t3d_screen_clear_color(RGBA32(28, 32, 52, 0));
    t3d_screen_clear_depth();

    t3d_viewport_set_projection(&vp, T3D_DEG_TO_RAD(42.0f), 12.0f, 600.0f);
    t3d_viewport_look_at(&vp, &eye, &at, &(fm_vec3_t){{0,1,0}});
    t3d_viewport_attach(&vp);

    rdpq_mode_combiner(RDPQ_COMBINER_SHADE);
    t3d_light_set_ambient(amb);
    t3d_light_set_directional(0, dir, &ld);
    t3d_light_set_count(1);
    t3d_state_set_drawflags(T3D_FLAG_SHADED | T3D_FLAG_DEPTH);

    for (int i = 0; i < 64; i++) {             // board
      t3d_matrix_push(tileMat[i]);
      t3d_vert_load(tileV[tileCol[i]], 0, 8);
      t3d_matrix_pop(1);
      draw_box_tris(0); t3d_tri_sync();
    }
    for (int i = 0; i < pieceCount; i++) {     // pieces
      t3d_matrix_push(pieceMat[i]);
      t3d_vert_load(pieceV[pieceSide[i]], 0, 8);
      t3d_matrix_pop(1);
      draw_box_tris(0); t3d_tri_sync();
    }

    rdpq_sync_pipe();
    rdpq_set_scissor(0, 0, 320, 240);
    rdpq_text_printf(NULL, CHESS_FONT, 138, 20, "CHESS");
    rdpq_text_printf(NULL, CHESS_FONT, 78, 224, "START = back to menu");
    rdpq_detach_show();
    frame++;
  }
}
