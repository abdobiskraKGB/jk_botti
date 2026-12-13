//
// JK_Botti - be more human!
//
// bot_agmove.cpp
//
// Adrenaline Gamer movement layer. Runs right before every RunPlayerMove:
//
//   1. turns the bot's existing move intent (forward/side relative to the
//      view it had when it decided) into a world-space direction, so aim
//      flicks no longer drag the bot sideways,
//   2. probes ahead with hull traces and steers around walls, pillars and
//      low obstacles instead of grinding along them,
//   3. runs purposeful bunny-hop / strafe-jump chains with real HL pmove
//      air-strafing (see bot_agmove_math.h), only when the landing spot is
//      safe and the bot is travelling somewhere,
//   4. projects the final direction back onto the view the engine will use.
//

#include <string.h>

#include <extdll.h>
#include <dllapi.h>
#include <h_export.h>
#include <meta_api.h>

#include "bot.h"
#include "bot_func.h"
#include "waypoint.h"
#include "bot_skill.h"
#include "bot_trace.h"
#include "bot_ag.h"
#include "bot_agmove.h"

extern WAYPOINT waypoints[MAX_WAYPOINTS];
extern int num_waypoints;
extern float bot_think_spf;

// cvars read once per frame (cheap, but avoid string lookups per bot)
static float s_cvar_read_time = -1.0f;
static float s_airaccel = 10.0f;
static float s_gravity = 800.0f;

static void AGMove_ReadCvars(void)
{
   if (s_cvar_read_time == gpGlobals->time)
      return;

   s_cvar_read_time = gpGlobals->time;

   s_airaccel = CVAR_GET_FLOAT("sv_airaccelerate");
   if (s_airaccel <= 0.0f)
      s_airaccel = 10.0f;

   s_gravity = CVAR_GET_FLOAT("sv_gravity");
   if (s_gravity <= 1.0f)
      s_gravity = 800.0f;
}

// physinfo "bj" == 1 disables PM_PreventMegaBunnyJumping (AG sets it from
// sv_ag_oldphysics at spawn).
static qboolean AGMove_BhopUncapped(edict_t *pEdict)
{
   if (!g_engfuncs.pfnGetPhysicsKeyValue)
      return FALSE;

   const char *bj = (*g_engfuncs.pfnGetPhysicsKeyValue)(pEdict, "bj");

   return (bj && atoi(bj) == 1);
}

static inline void Rotate2D(float &x, float &y, float deg)
{
   float ox, oy;
   AGM_Rotate2D(x, y, AGM_DEG2RAD(deg), &ox, &oy);
   x = ox;
   y = oy;
}

void BotAGMoveReset(bot_t &pBot)
{
   AGM_HopReset(&pBot.agm_hop);
   pBot.agm_hopping = FALSE;
   pBot.agm_hop_roll_time = 0.0f;
   pBot.agm_hop_block_time = 0.0f;
   pBot.agm_strafe_noise = 0.0f;
   pBot.agm_probe_time = 0.0f;
   pBot.agm_avoid_target = 0.0f;
   pBot.agm_avoid_offset = 0.0f;
   pBot.agm_avoid_hold_time = 0.0f;
   pBot.agm_push_target = 0.0f;
   pBot.agm_push_offset = 0.0f;
   pBot.agm_avoid_side = 1;
   pBot.agm_slow_since = 0.0f;
   pBot.agm_obstacle_jump_time = 0.0f;
   pBot.agm_override = FALSE;
   pBot.agm_override_dx = 0.0f;
   pBot.agm_override_dy = 0.0f;
}

static void AGMove_EndChain(bot_t &pBot, float block_time)
{
   if (pBot.agm_hopping)
      BotTrace(pBot, "bhop: end hops=%d v=%.0f", pBot.agm_hop.hops,
               pBot.pEdict->v.velocity.Make2D().Length());

   pBot.agm_hopping = FALSE;
   AGM_HopReset(&pBot.agm_hop);

   if (block_time > 0.0f)
      pBot.agm_hop_block_time = gpGlobals->time + block_time;
}

//
// ---------------------------------------------------------------------------
// Obstacle probing and steering
// ---------------------------------------------------------------------------
//

// Is the direction (dx,dy) walkable for 'dist' units from the bot?
// Also refuses directions that walk off a ledge.
static qboolean AGMove_DirectionClear(edict_t *pEdict, const Vector &v_start, float dx, float dy, float dist, qboolean check_ground)
{
   TraceResult tr;
   Vector v_end = v_start + Vector(dx, dy, 0) * dist;

   UTIL_TraceHull(v_start, v_end, ignore_monsters, human_hull, pEdict, &tr);

   if (tr.fStartSolid || tr.flFraction < 0.999f)
   {
      // a ramp is fine
      if (!tr.fStartSolid && tr.vecPlaneNormal.z > 0.7f)
         return TRUE;
      return FALSE;
   }

   if (check_ground)
   {
      // ground within a step / small drop below the end point?
      UTIL_TraceHull(v_end, v_end - Vector(0, 0, 64 + 18), ignore_monsters, human_hull, pEdict, &tr);

      if (tr.flFraction >= 1.0f)
         return FALSE;
   }

   return TRUE;
}

// Start point for probes: lift by a step when on ground so stairs don't
// count as walls, unless the ceiling is too low for that.
static Vector AGMove_ProbeStart(bot_t &pBot)
{
   edict_t *pEdict = pBot.pEdict;
   Vector v_start = pEdict->v.origin;

   if (pBot.b_on_ground && !pBot.b_ducking)
   {
      TraceResult tr;
      Vector v_up = v_start + Vector(0, 0, 18);

      UTIL_TraceHull(v_start, v_up, ignore_monsters, human_hull, pEdict, &tr);

      if (!tr.fStartSolid && tr.flFraction >= 1.0f)
         v_start = v_up;
   }

   return v_start;
}

// Low obstacle in front (crate, step that is too tall to walk up)?
static qboolean AGMove_CanHopOver(bot_t &pBot, const Vector &v_start, float dx, float dy, float dist)
{
   edict_t *pEdict = pBot.pEdict;
   TraceResult tr;

   // hull lifted 40 units above the step-lifted start
   Vector v_high = v_start + Vector(0, 0, 40 - 18);

   UTIL_TraceHull(v_start, v_high, ignore_monsters, human_hull, pEdict, &tr);
   if (tr.fStartSolid || tr.flFraction < 1.0f)
      return FALSE;   // no head room

   UTIL_TraceHull(v_high, v_high + Vector(dx, dy, 0) * dist, ignore_monsters, human_hull, pEdict, &tr);

   return (!tr.fStartSolid && tr.flFraction >= 0.999f);
}

// Distance to whatever the bot is walking to right now. A wall behind the
// target is not an obstacle (items and chargers often sit against walls).
static float AGMove_TargetDistance(bot_t &pBot)
{
   edict_t *pEdict = pBot.pEdict;
   float best = 1e9f;

   if (pBot.curr_waypoint_index != -1)
   {
      float d = (pBot.waypoint_origin - pEdict->v.origin).Length();
      if (d < best) best = d;
   }

   if (!FNullEnt(pBot.pBotPickupItem) && !pBot.pBotPickupItem->free)
   {
      float d = (UTIL_GetOrigin(pBot.pBotPickupItem) - pEdict->v.origin).Length();
      if (d < best) best = d;
   }

   if (!FNullEnt(pBot.ag_objective_ent) && !pBot.ag_objective_ent->free)
   {
      float d = (pBot.ag_objective_ent->v.origin - pEdict->v.origin).Length();
      if (d < best) best = d;
   }

   return best;
}

static void AGMove_Probe(bot_t &pBot, float &dx, float &dy, float speed, unsigned short &buttons)
{
   edict_t *pEdict = pBot.pEdict;

   pBot.agm_probe_time = gpGlobals->time + 0.05f;

   float look = 32.0f + 0.30f * speed;
   if (look < 56.0f) look = 56.0f;
   if (look > 180.0f) look = 180.0f;

   Vector v_start = AGMove_ProbeStart(pBot);
   TraceResult tr;

   UTIL_TraceHull(v_start, v_start + Vector(dx, dy, 0) * look, ignore_monsters, human_hull, pEdict, &tr);

   qboolean blocked = (tr.fStartSolid || (tr.flFraction < 0.999f && tr.vecPlaneNormal.z <= 0.7f));

   // the thing we walk to is in front of the wall: keep going
   if (blocked && !tr.fStartSolid && tr.flFraction * look + 16.0f >= AGMove_TargetDistance(pBot))
      blocked = FALSE;

   if (!blocked)
   {
      if (pBot.agm_avoid_hold_time <= gpGlobals->time)
         pBot.agm_avoid_target = 0.0f;
   }
   else if (pBot.pBotEnemy != NULL && !tr.fStartSolid && pBot.f_jump_time + 0.5f < gpGlobals->time)
   {
      // fighting: bounce off the wall (reverse the dodge) instead of sliding
      // along it, so the bot stays on the enemy rather than on the wall
      Vector2D n(tr.vecPlaneNormal.x, tr.vecPlaneNormal.y);
      float nl = n.Length();

      if (nl > 0.01f)
      {
         n = n / nl;
         float d = dx * n.x + dy * n.y;

         if (d < 0.0f)
         {
            dx -= 2.0f * d * n.x;
            dy -= 2.0f * d * n.y;

            float l = sqrtf(dx * dx + dy * dy);
            if (l > 0.01f) { dx /= l; dy /= l; }
         }
      }

      // reverse the dodge once, not every probe while we're still close
      if (pBot.agm_avoid_hold_time <= gpGlobals->time)
      {
         pBot.f_strafe_direction = -pBot.f_strafe_direction;
         pBot.f_strafe_time = gpGlobals->time + RANDOM_FLOAT2(0.3f, 0.6f);
         pBot.agm_avoid_hold_time = gpGlobals->time + 0.4f;

         BotTrace(pBot, "move: combat wall bounce");
      }

      pBot.agm_avoid_target = 0.0f;
   }
   else
   {
      float hit_dist = tr.fStartSolid ? 0.0f : tr.flFraction * look;

      // low obstacle we can hop onto / over, and it is close
      if (pBot.b_on_ground && hit_dist < 48.0f &&
          pBot.agm_obstacle_jump_time + 0.8f < gpGlobals->time &&
          AGMove_CanHopOver(pBot, v_start, dx, dy, hit_dist + 24.0f))
      {
         buttons |= IN_JUMP;
         pBot.agm_obstacle_jump_time = gpGlobals->time;
         pBot.agm_avoid_target = 0.0f;

         BotTrace(pBot, "move: hop over obstacle d=%.0f", hit_dist);
      }
      else
      {
         // which side does the wall slope towards? (slide direction)
         int pref_side = pBot.agm_avoid_side;

         if (!tr.fStartSolid)
         {
            Vector2D n(tr.vecPlaneNormal.x, tr.vecPlaneNormal.y);
            float nl = n.Length();

            if (nl > 0.01f)
            {
               n = n / nl;
               float d = dx * n.x + dy * n.y;
               float sx = dx - n.x * d;
               float sy = dy - n.y * d;

               if (sx * sx + sy * sy > 0.02f)
                  pref_side = (dx * sy - dy * sx > 0.0f) ? 1 : -1;
            }
         }

         static const float angles[] = { 25.0f, 45.0f, 65.0f, 85.0f };
         float found = 0.0f;
         qboolean got = FALSE;

         for (int i = 0; i < 4 && !got; i++)
         {
            for (int k = 0; k < 2 && !got; k++)
            {
               int side = (k == 0) ? pref_side : -pref_side;
               float cx = dx, cy = dy;
               Rotate2D(cx, cy, side * angles[i]);

               if (AGMove_DirectionClear(pEdict, v_start, cx, cy, look * 0.8f, pBot.b_on_ground))
               {
                  found = side * angles[i];
                  pBot.agm_avoid_side = side;
                  got = TRUE;
               }
            }
         }

         if (got)
         {
            pBot.agm_avoid_target = found;
            pBot.agm_avoid_hold_time = gpGlobals->time + 0.35f;

            BotTrace(pBot, "move: steer %+.0f around wall d=%.0f", found, hit_dist);
         }
         else
         {
            // dead end: let the classic stuck logic deal with it
            pBot.agm_avoid_target = 0.0f;
         }

         // no bunny-hopping into a wall
         if (pBot.agm_hopping && hit_dist < speed * 0.4f && !got)
            AGMove_EndChain(pBot, 1.0f);
      }
   }

   // keep a little distance from side walls so we don't scrape along them
   pBot.agm_push_target = 0.0f;

   if (!pBot.b_narrow_path)
   {
      for (int side = -1; side <= 1; side += 2)
      {
         float cx = dx, cy = dy;
         Rotate2D(cx, cy, side * 55.0f);

         UTIL_TraceHull(v_start, v_start + Vector(cx, cy, 0) * 40.0f, ignore_monsters, human_hull, pEdict, &tr);

         if (!tr.fStartSolid && tr.flFraction < 1.0f && tr.vecPlaneNormal.z <= 0.7f)
            pBot.agm_push_target -= side * (1.0f - tr.flFraction) * 22.0f;
      }
   }
}

static void AGMove_Steer(bot_t &pBot, float &dx, float &dy, float speed, float wish_len, float frametime, unsigned short &buttons)
{
   // doors/ladders/lifts handle their own walls; narrow paths must not wiggle;
   // chargers and buttons are on walls on purpose
   if (pBot.f_dont_avoid_wall_time > gpGlobals->time || pBot.b_narrow_path ||
       pBot.b_use_health_station || pBot.b_use_HEV_station || pBot.b_use_button)
   {
      pBot.agm_avoid_target = pBot.agm_avoid_offset = 0.0f;
      pBot.agm_push_target = pBot.agm_push_offset = 0.0f;
      return;
   }

   if (pBot.agm_probe_time <= gpGlobals->time)
      AGMove_Probe(pBot, dx, dy, speed, buttons);

   // grinding: pushing hard but barely moving -> commit to the other side
   if (pBot.b_on_ground && speed < pBot.f_max_speed * 0.25f && wish_len > pBot.f_max_speed * 0.7f)
   {
      if (pBot.agm_slow_since == 0.0f)
         pBot.agm_slow_since = gpGlobals->time;
      else if (pBot.agm_slow_since + 0.6f < gpGlobals->time)
      {
         pBot.agm_avoid_side = -pBot.agm_avoid_side;
         pBot.agm_avoid_target = pBot.agm_avoid_side * 70.0f;
         pBot.agm_avoid_hold_time = gpGlobals->time + 0.6f;
         pBot.agm_slow_since = gpGlobals->time;

         BotTrace(pBot, "move: grinding, switch side %+d", pBot.agm_avoid_side);
      }
   }
   else
      pBot.agm_slow_since = 0.0f;

   float k = frametime * 12.0f;
   if (k > 1.0f) k = 1.0f;

   pBot.agm_avoid_offset += (pBot.agm_avoid_target - pBot.agm_avoid_offset) * k;
   pBot.agm_push_offset += (pBot.agm_push_target - pBot.agm_push_offset) * k;

   float total = pBot.agm_avoid_offset + pBot.agm_push_offset;

   if (fabsf(total) > 0.5f)
      Rotate2D(dx, dy, total);
}

//
// ---------------------------------------------------------------------------
// Bunny-hop decisions
// ---------------------------------------------------------------------------
//

// Will a jump in direction (dx,dy) at 'speed' land somewhere safe?
static qboolean AGMove_HopPathSafe(bot_t &pBot, float dx, float dy, float speed)
{
   edict_t *pEdict = pBot.pEdict;
   TraceResult tr;

   // head room for the jump arc
   UTIL_TraceHull(pEdict->v.origin, pEdict->v.origin + Vector(0, 0, 48), ignore_monsters, human_hull, pEdict, &tr);
   if (tr.fStartSolid || tr.flFraction < 1.0f)
      return FALSE;

   float dist = speed * AGM_JumpAirTime(s_gravity);
   if (dist < 120.0f) dist = 120.0f;
   if (dist > 420.0f) dist = 420.0f;

   // flight path, at mid-jump height so small steps and stairs don't count
   Vector v_start = pEdict->v.origin + Vector(0, 0, 24);
   Vector v_end = v_start + Vector(dx, dy, 0) * dist;

   UTIL_TraceHull(v_start, v_end, ignore_monsters, human_hull, pEdict, &tr);
   if (tr.fStartSolid)
      return FALSE;
   if (tr.flFraction < 0.8f && tr.vecPlaneNormal.z <= 0.7f)
      return FALSE;

   Vector v_land = tr.vecEndPos;

   // landing ground
   UTIL_TraceHull(v_land, v_land - Vector(0, 0, 220), ignore_monsters, human_hull, pEdict, &tr);

   if (tr.flFraction >= 1.0f)
   {
      // a big drop: only fine if our route goes down there anyway
      if (pBot.curr_waypoint_index == -1 ||
          waypoints[pBot.curr_waypoint_index].origin.z > pEdict->v.origin.z - 96.0f)
         return FALSE;
   }
   else
   {
      int contents = POINT_CONTENTS(tr.vecEndPos + Vector(0, 0, -30));

      if (contents == CONTENTS_LAVA || contents == CONTENTS_SLIME)
         return FALSE;
   }

   return TRUE;
}

static qboolean AGMove_HopAllowedHere(bot_t &pBot, unsigned short buttons)
{
   if (jk_botti_ag_bhop.value <= 0.0f)
      return FALSE;

   if (pBot.b_on_ladder || pBot.b_in_water || pBot.b_narrow_path)
      return FALSE;

   if (buttons & IN_DUCK)
      return FALSE;

   if (pBot.f_longjump_time > gpGlobals->time || pBot.b_combat_longjump || pBot.b_longjump_do_jump)
      return FALSE;

   if (pBot.f_pause_time > gpGlobals->time || pBot.b_not_maxspeed)
      return FALSE;

   if (pBot.b_use_health_station || pBot.b_use_HEV_station || pBot.b_use_button)
      return FALSE;

   if (pBot.agm_hop_block_time > gpGlobals->time)
      return FALSE;

   // bunny-hop is for travelling: not while fighting, right after a fight,
   // while being shot at, or while hunting a nearby enemy
   if (!skill_settings[pBot.bot_skill].bhop_in_combat)
   {
      if (pBot.pBotEnemy != NULL)
         return FALSE;
      if (pBot.f_bot_see_enemy_time > 0 && pBot.f_bot_see_enemy_time + 1.5f > gpGlobals->time)
         return FALSE;
      if (pBot.f_last_time_attacked + 2.0f > gpGlobals->time)
         return FALSE;
      if (AG_IsHunting(pBot))
         return FALSE;
   }

   // short trip: not worth it
   if (pBot.waypoint_goal != -1 && pBot.waypoint_goal < num_waypoints &&
       (waypoints[pBot.waypoint_goal].origin - pBot.pEdict->v.origin).Length() < 400.0f)
      return FALSE;

   if (pBot.curr_waypoint_index != -1)
   {
      int flags = waypoints[pBot.curr_waypoint_index].flags;

      if (flags & (W_FL_CROUCH | W_FL_LADDER | W_FL_DOOR | W_FL_LIFT_START | W_FL_LIFT_END))
         return FALSE;

      // precision needed for picking up the item we came for
      if ((flags & (W_FL_HEALTH | W_FL_ARMOR | W_FL_AMMO | W_FL_WEAPON | W_FL_LONGJUMP)) &&
          pBot.curr_waypoint_index == pBot.waypoint_goal &&
          (pBot.pEdict->v.origin - pBot.waypoint_origin).Length() < 120.0f)
         return FALSE;
   }

   if (!FNullEnt(pBot.pBotPickupItem) &&
       (pBot.pBotPickupItem->v.origin - pBot.pEdict->v.origin).Length() < 120.0f)
      return FALSE;

   return TRUE;
}

// Called on ground frames: start / continue / stop the chain.
static void AGMove_HopDecide(bot_t &pBot, float dx, float dy, float speed, float vx, float vy, unsigned short buttons, float wish_len)
{
   qboolean allowed = AGMove_HopAllowedHere(pBot, buttons) && wish_len >= pBot.f_max_speed * 0.8f;

   float err_deg = 0.0f;
   if (speed > 1.0f)
      err_deg = fabsf(AGM_RAD2DEG(AGM_SignedAngle2D(vx / speed, vy / speed, dx, dy)));

   if (pBot.agm_hopping)
   {
      // continue unless we'd have to turn hard or the landing is unsafe
      if (!allowed || (speed > 150.0f && err_deg > 70.0f) || !AGMove_HopPathSafe(pBot, dx, dy, speed))
         AGMove_EndChain(pBot, allowed ? 0.4f : 0.0f);
      return;
   }

   if (!allowed)
      return;

   // start a chain only when already running roughly where we want to go
   if (speed < pBot.f_max_speed * 0.85f || err_deg > 25.0f)
      return;

   if (pBot.agm_hop_roll_time > gpGlobals->time)
      return;

   pBot.agm_hop_roll_time = gpGlobals->time + 0.5f;

   if (jk_botti_ag_bhop.value < 2.0f &&
       RANDOM_LONG2(1, 100) > skill_settings[pBot.bot_skill].bhop_frequency)
      return;

   if (!AGMove_HopPathSafe(pBot, dx, dy, speed))
      return;

   AGM_HopReset(&pBot.agm_hop);
   pBot.agm_hop.side_hint = RANDOM_LONG2(0, 1) ? 1 : -1;
   pBot.agm_hopping = TRUE;

   BotTrace(pBot, "bhop: start v=%.0f", speed);
}

// Corner cutting: when close to the current waypoint at speed, lean towards
// the one after it (if we can see it), like a player planning the line.
static void AGMove_LookAhead(bot_t &pBot, float &dx, float &dy, float speed)
{
   edict_t *pEdict = pBot.pEdict;

   if (pBot.pBotEnemy != NULL || pBot.curr_waypoint_index == -1 || pBot.waypoint_goal == -1)
      return;

   float dist = (pBot.waypoint_origin - pEdict->v.origin).Make2D().Length();

   if (dist > speed * 0.35f || pBot.curr_waypoint_index == pBot.waypoint_goal)
      return;

   int next = WaypointRouteFromTo(pBot.curr_waypoint_index, pBot.waypoint_goal);

   if (next < 0 || next >= num_waypoints || next == pBot.curr_waypoint_index)
      return;

   if (waypoints[next].flags & (W_FL_LADDER | W_FL_CROUCH | W_FL_LIFT_START | W_FL_LIFT_END | W_FL_DOOR))
      return;

   TraceResult tr;
   UTIL_TraceLine(pEdict->v.origin + pEdict->v.view_ofs, waypoints[next].origin, ignore_monsters, pEdict, &tr);

   if (tr.flFraction < 1.0f)
      return;

   Vector2D to_next = (waypoints[next].origin - pEdict->v.origin).Make2D();
   float l = to_next.Length();

   if (l < 1.0f)
      return;

   to_next = to_next / l;

   float bx = dx + to_next.x;
   float by = dy + to_next.y;
   float bl = sqrtf(bx * bx + by * by);

   if (bl > 0.01f)
   {
      dx = bx / bl;
      dy = by / bl;
   }
}

//
// ---------------------------------------------------------------------------
// Main entry
// ---------------------------------------------------------------------------
//

void BotAGMovement(bot_t &pBot, float yaw_before, float &forwardmove, float &sidemove, unsigned short &buttons)
{
   edict_t *pEdict = pBot.pEdict;

   // consume the one-frame override flag whatever happens below
   qboolean use_override = pBot.agm_override;
   pBot.agm_override = FALSE;

   if (jk_botti_ag_move.value <= 0.0f)
      return;

   AGMove_ReadCvars();

   float frametime = pBot.f_frame_time > 0.0f ? pBot.f_frame_time : bot_think_spf;

   if (pBot.b_on_ladder || pBot.b_in_water)
   {
      if (pBot.agm_hopping)
         AGMove_EndChain(pBot, 0.5f);
      return;
   }

   // 1. intent in world space, using the view the decision was made with
   float yaw = AGM_DEG2RAD(yaw_before);
   float fx = cosf(yaw), fy = sinf(yaw);   // forward
   float rx = sinf(yaw), ry = -cosf(yaw);  // right (HL AngleVectors, no roll)

   float wx = fx * forwardmove + rx * sidemove;
   float wy = fy * forwardmove + ry * sidemove;
   float wish_len = sqrtf(wx * wx + wy * wy);

   float vx = pEdict->v.velocity.x;
   float vy = pEdict->v.velocity.y;
   float speed = sqrtf(vx * vx + vy * vy);

   // objective navigation while fighting (e.g. flag carrier running home)
   if (use_override)
   {
      wx = pBot.agm_override_dx * pBot.f_max_speed;
      wy = pBot.agm_override_dy * pBot.f_max_speed;
      wish_len = sqrtf(wx * wx + wy * wy);
   }

   qboolean have_intent = (wish_len >= 1.0f);

   if (!have_intent)
   {
      if (pBot.agm_hopping && pBot.b_on_ground)
         AGMove_EndChain(pBot, 0.3f);
      return;   // nothing to rotate; engine gets the original zero move
   }

   float dx = wx / wish_len;
   float dy = wy / wish_len;

   // 2. route planning and obstacle steering
   if (pBot.agm_hopping)
      AGMove_LookAhead(pBot, dx, dy, speed);

   AGMove_Steer(pBot, dx, dy, speed, wish_len, frametime, buttons);

   // 3. bunny-hop
   if (pBot.b_on_ground)
      AGMove_HopDecide(pBot, dx, dy, speed, vx, vy, buttons, wish_len);

   if (pBot.agm_hopping)
   {
      const bot_skill_settings_t &sk = skill_settings[pBot.bot_skill];
      qboolean uncapped = AGMove_BhopUncapped(pEdict);
      float cap = uncapped ? 0.0f : AGM_BhopCapSpeed(pBot.f_max_speed) * 0.97f;

      int late = 0;
      if (RANDOM_LONG2(1, 100) <= sk.bhop_late_jump)
         late = RANDOM_LONG2(1, 3);

      // pmove only accepts a jump after a usercmd without IN_JUMP; use the
      // engine's own record of the last command so other code that pressed
      // jump (stuck logic, jump waypoints) can't desync the chain
      pBot.agm_hop.prev_jump_held = (pEdict->v.oldbuttons & IN_JUMP) ? 1 : 0;

      int jump = AGM_HopJumpButton(&pBot.agm_hop, pBot.b_on_ground, 1, speed, cap, late);

      if (jump)
         buttons |= IN_JUMP;
      else
         buttons &= ~IN_JUMP;   // must be released between hops

      if (!pBot.b_on_ground || jump)
      {
         // smooth random walk for the human error on the strafe angle
         float noise_deg = (1.0f - sk.bhop_efficiency) * 3.0f;
         float a = frametime * 4.0f;
         if (a > 1.0f) a = 1.0f;
         pBot.agm_strafe_noise += (AGM_DEG2RAD(RANDOM_FLOAT2(-noise_deg, noise_deg)) - pBot.agm_strafe_noise) * a;

         agm_air_in_t in;
         agm_air_out_t out;

         in.vel_x = vx;
         in.vel_y = vy;
         in.dir_x = dx;
         in.dir_y = dy;
         in.maxspeed = pBot.f_max_speed;
         in.airaccel = s_airaccel;
         in.frametime = frametime;
         in.efficiency = sk.bhop_efficiency;
         in.angle_noise = pBot.agm_strafe_noise;
         in.target_speed = sk.bhop_max_speed * pBot.f_max_speed;
         if (!uncapped && (in.target_speed <= 0.0f || in.target_speed > AGM_BhopCapSpeed(pBot.f_max_speed) * 0.95f))
            in.target_speed = AGM_BhopCapSpeed(pBot.f_max_speed) * 0.95f;
         in.side_hint = pBot.agm_hop.side_hint;
         in.deadband = AGM_DEG2RAD(6.0f);

         AGM_ComputeAirWishDir(&in, &out);

         dx = out.wish_x;
         dy = out.wish_y;
         wish_len = pBot.f_max_speed;

         // can't make the turn in the air: finish this hop and walk
         if (out.reversing)
            AGMove_EndChain(pBot, 0.6f);
      }
   }

   // 4. project onto the view the engine will actually use
   float yaw_now = AGM_DEG2RAD(pEdict->v.v_angle.y);
   float nfx = cosf(yaw_now), nfy = sinf(yaw_now);
   float nrx = sinf(yaw_now), nry = -cosf(yaw_now);

   float ox = dx * wish_len;
   float oy = dy * wish_len;

   forwardmove = ox * nfx + oy * nfy;
   sidemove = ox * nrx + oy * nry;
}
