/* Copyright (c) 2026 Skitzelles - part of Game Vault, https://github.com/skitzellez/xbox-game-vault
 * GPL-3.0 like the rest of RetroArch; this notice stays in every copy.
 *
 * The raw values of the leaderboard runs that were sent to RetroAchievements and wait for its answer.
 * A game can send several leaderboards in one frame (Tetris: score, lines ...), and by the time the answers come the
 * game has often set its score back to 0. So every sent run is kept here, and an answer finds its run by the
 * leaderboard and the score text RetroAchievements sends back (two quick runs of one leaderboard stay apart).
 * Needs rc_format_value (rcheevos). Used by cheevos.c, main thread only. */
#ifndef GV_LBVALUES_H
#define GV_LBVALUES_H
#include <stdint.h>
#include <string.h>

#define GV_LBVALUES_MAX 64
typedef struct { uint32_t lb; int32_t value; int format; } gv_lbvalue_t;
typedef struct { gv_lbvalue_t run[GV_LBVALUES_MAX]; unsigned count; } gv_lbvalues_t;

static void gv_lbvalues_sent(gv_lbvalues_t *v, uint32_t lb, int32_t value, int format)
{
   gv_lbvalue_t *r = &v->run[v->count++ % GV_LBVALUES_MAX];   /* the oldest run makes room */
   r->lb     = lb;
   r->value  = value;
   r->format = format;
}

/* 1 and the value of the newest sent run with this leaderboard and score text; 0 when there is none */
static int gv_lbvalues_find(const gv_lbvalues_t *v, uint32_t lb, const char *shown, int32_t *value)
{
   unsigned i, n = v->count < GV_LBVALUES_MAX ? v->count : GV_LBVALUES_MAX;
   for (i = 1; i <= n; i++)
   {
      char text[32];
      const gv_lbvalue_t *r = &v->run[(v->count - i) % GV_LBVALUES_MAX];
      if (r->lb != lb)
         continue;
      rc_format_value(text, sizeof(text), r->value, r->format);
      if (strcmp(text, shown))
         continue;
      *value = r->value;
      return 1;
   }
   return 0;
}
#endif
