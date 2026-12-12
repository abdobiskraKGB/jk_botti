//
// Offline check of the bunny-hop / air-strafe controller in bot_agmove_math.h
// against a port of the HL1 pmove routines used by AG 6.6 (flat ground, no
// collision): PM_Jump, PM_Friction, PM_Accelerate, PM_AirAccelerate,
// PM_PreventMegaBunnyJumping, gravity.
//
// Build: g++ -O2 -I.. -o sim_agmove sim_agmove.cpp && ./sim_agmove
//
// Exit code is non-zero if any expectation fails.
//

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

typedef int qboolean;
#include "bot_agmove_math.h"

struct PM
{
   float x, y, z;
   float vx, vy, vz;
   int onground;
   int oldjump;
   // cvars
   float maxspeed, accel, airaccel, friction, stopspeed, gravity;
   int bj;            // physinfo "bj" (1 = no bunny-hop cap)
   int capped_events; // how often the cap fired
};

static void pm_accelerate(PM &p, float wx, float wy, float wishspeed, float accel, float ft)
{
   float cur = p.vx * wx + p.vy * wy;
   float add = wishspeed - cur;
   if (add <= 0) return;
   float as = accel * ft * wishspeed;
   if (as > add) as = add;
   p.vx += as * wx;
   p.vy += as * wy;
}

static void pm_airaccelerate(PM &p, float wx, float wy, float wishspeed, float accel, float ft)
{
   float wishspd = wishspeed > 30 ? 30 : wishspeed;
   float cur = p.vx * wx + p.vy * wy;
   float add = wishspd - cur;
   if (add <= 0) return;
   float as = accel * wishspeed * ft;
   if (as > add) as = add;
   p.vx += as * wx;
   p.vy += as * wy;
}

static void pm_friction(PM &p, float ft)
{
   float speed = sqrtf(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
   if (speed < 0.1f) return;
   float control = speed < p.stopspeed ? p.stopspeed : speed;
   float drop = control * p.friction * ft;
   float ns = speed - drop;
   if (ns < 0) ns = 0;
   ns /= speed;
   p.vx *= ns; p.vy *= ns; p.vz *= ns;
}

static void pm_prevent_mega(PM &p)
{
   float maxscaled = AGM_BUNNYJUMP_MAX_SPEED_FACTOR * p.maxspeed;
   if (maxscaled <= 0) return;
   float spd = sqrtf(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
   if (spd <= maxscaled) return;
   float fraction = (maxscaled / spd) * 0.65f;
   p.vx *= fraction; p.vy *= fraction; p.vz *= fraction;
   p.capped_events++;
}

// wish: world-space wish vector (already scaled to the move speeds the bot sends)
static void pm_move(PM &p, float wishx, float wishy, int jump, float ft)
{
   // categorize
   p.onground = (p.z <= 0.0f && p.vz <= 180.0f) ? 1 : 0;
   if (p.onground) { p.z = 0; if (p.vz < 0) p.vz = 0; }

   // half gravity
   if (!p.onground) p.vz -= p.gravity * 0.5f * ft;

   if (jump)
   {
      if (!p.onground) p.oldjump = 1;
      else if (!p.oldjump)
      {
         if (!p.bj) pm_prevent_mega(p);
         p.onground = 0;
         p.vz = sqrtf(2 * 800 * 45.0f);
         p.oldjump = 1;
         p.vz -= p.gravity * 0.5f * ft;   // pmove applies first half gravity after jump too
      }
   }
   else
      p.oldjump = 0;

   if (p.onground) { p.vz = 0; pm_friction(p, ft); }

   float wl = sqrtf(wishx * wishx + wishy * wishy);
   float wx = 0, wy = 0, wishspeed = wl;
   if (wl > 0.0001f) { wx = wishx / wl; wy = wishy / wl; }
   if (wishspeed > p.maxspeed) wishspeed = p.maxspeed;

   if (p.onground)
      pm_accelerate(p, wx, wy, wishspeed, p.accel, ft);
   else
      pm_airaccelerate(p, wx, wy, wishspeed, p.airaccel, ft);

   p.x += p.vx * ft; p.y += p.vy * ft; p.z += p.vz * ft;

   if (!p.onground) p.vz -= p.gravity * 0.5f * ft;
   if (p.z < 0) { p.z = 0; }
}

struct SimResult
{
   float speed_at[8];   // speed at t = 1..8 s
   float heading_err_end;
   int hops;
   int capped;
   float max_speed;
};

static unsigned int rng_state = 12345;
static float frand() { rng_state = rng_state * 1103515245u + 12345u; return ((rng_state >> 8) & 0xffff) / 65535.0f; }

// dir_fn: wanted direction as a function of time (degrees)
static SimResult run(float fps, float eff, float noise_deg, int bj, float target_factor,
                     int miss_pct, float (*dir_fn)(float))
{
   PM p = {};
   p.maxspeed = 300; p.accel = 10; p.airaccel = 10; p.friction = 4; p.stopspeed = 100; p.gravity = 800;
   p.bj = bj;
   p.vx = 300; // already running
   agm_hop_state_t st; AGM_HopReset(&st);

   SimResult r = {};
   float ft = 1.0f / fps;
   int frames = (int)(8 * fps);
   float t = 0;
   int next_mark = 1;

   for (int i = 0; i < frames; i++, t += ft)
   {
      float yaw = AGM_DEG2RAD(dir_fn(t));
      float dx = cosf(yaw), dy = sinf(yaw);
      float speed = sqrtf(p.vx * p.vx + p.vy * p.vy);
      int on_ground = (p.z <= 0.0f && p.vz <= 180.0f);

      int late = 0;
      if (frand() * 100 < miss_pct) late = 1 + (int)(frand() * 3);
      float cap = bj ? 0.0f : AGM_BhopCapSpeed(p.maxspeed) * 0.97f;
      int jump = AGM_HopJumpButton(&st, on_ground, 1, speed, cap, late);

      agm_air_in_t in;
      in.vel_x = p.vx; in.vel_y = p.vy; in.dir_x = dx; in.dir_y = dy;
      in.maxspeed = p.maxspeed; in.airaccel = p.airaccel; in.frametime = ft;
      in.efficiency = eff; in.angle_noise = AGM_DEG2RAD(noise_deg) * (frand() * 2 - 1);
      in.target_speed = target_factor > 0 ? target_factor * p.maxspeed : 0;
      if (!bj && (in.target_speed <= 0 || in.target_speed > AGM_BhopCapSpeed(p.maxspeed) * 0.95f))
         in.target_speed = AGM_BhopCapSpeed(p.maxspeed) * 0.95f;   // same as the plugin
      in.side_hint = st.side_hint; in.deadband = AGM_DEG2RAD(6.0f);

      float wx, wy;
      if (on_ground && !jump)
      {
         wx = dx; wy = dy;     // ground frame: run towards target
      }
      else
      {
         agm_air_out_t out;
         AGM_ComputeAirWishDir(&in, &out);
         wx = out.wish_x; wy = out.wish_y;
      }

      pm_move(p, wx * 400, wy * 400, jump, ft);

      float s = sqrtf(p.vx * p.vx + p.vy * p.vy);
      if (s > r.max_speed) r.max_speed = s;
      if (next_mark <= 8 && i + 1 >= (int)(next_mark * fps + 0.5f)) { r.speed_at[next_mark - 1] = s; next_mark++; }
   }

   float yaw = AGM_DEG2RAD(dir_fn(t));
   r.heading_err_end = AGM_RAD2DEG(fabsf(AGM_SignedAngle2D(p.vx, p.vy, cosf(yaw), sinf(yaw))));
   r.hops = st.hops;
   r.capped = p.capped_events;
   return r;
}

static float dir_straight(float) { return 0.0f; }
static float dir_turn90(float t) { return t < 3.0f ? 0.0f : 90.0f; }
static float dir_weave(float t) { return 40.0f * sinf(t * 1.3f); }

static int failures = 0;
static void expect(int cond, const char *what)
{
   printf("  [%s] %s\n", cond ? " OK " : "FAIL", what);
   if (!cond) failures++;
}

static void print(const char *label, const SimResult &r)
{
   printf("%-38s v1=%4.0f v2=%4.0f v4=%4.0f v8=%4.0f max=%4.0f hops=%3d capped=%d herr=%5.1f\n",
          label, r.speed_at[0], r.speed_at[1], r.speed_at[3], r.speed_at[7], r.max_speed, r.hops, r.capped, r.heading_err_end);
}

int main()
{
   printf("AG bhop controller simulation (maxspeed 300, airaccel 10, friction 4, gravity 800)\n\n");

   SimResult a = run(100, 1.0f, 0.0f, 1, 0, 0, dir_straight);  print("100fps perfect, uncapped", a);
   SimResult b = run(60, 1.0f, 0.0f, 1, 0, 0, dir_straight);   print("60fps perfect, uncapped", b);
   SimResult c = run(30, 1.0f, 0.0f, 1, 0, 0, dir_straight);   print("30fps perfect, uncapped", c);
   SimResult d = run(100, 0.6f, 1.0f, 1, 0, 10, dir_straight); print("100fps eff .6 noise 1deg miss 10%", d);
   SimResult e = run(100, 0.3f, 2.0f, 1, 0, 30, dir_straight); print("100fps eff .3 noise 2deg miss 30%", e);
   SimResult f = run(100, 1.0f, 0.0f, 0, 0, 0, dir_straight);  print("100fps perfect, HL cap (bj 0)", f);
   SimResult g = run(100, 1.0f, 0.0f, 1, 1.6f, 0, dir_straight); print("100fps target 1.6*maxspeed", g);
   SimResult h = run(100, 0.9f, 0.5f, 1, 0, 5, dir_turn90);    print("100fps 90deg turn at t=3s", h);
   SimResult k = run(100, 0.9f, 0.5f, 1, 0, 5, dir_weave);     print("100fps weaving path", k);
   SimResult m = run(30, 0.9f, 0.5f, 1, 0, 5, dir_turn90);     print("30fps 90deg turn at t=3s", m);

   printf("\nExpectations:\n");
   expect(a.speed_at[7] > 600, "perfect 100fps hop gains well past 600 ups in 8s");
   expect(a.speed_at[1] > 330, "speed already rising after 2s");
   expect(a.speed_at[7] > b.speed_at[7] && b.speed_at[7] > c.speed_at[7], "gain grows with fps (HL property)");
   expect(c.speed_at[7] > 320, "even 30fps bots gain some speed");
   expect(d.speed_at[7] < a.speed_at[7] && d.speed_at[7] > 330, "mid skill: slower but still gains");
   expect(e.speed_at[7] < d.speed_at[7], "low skill gains least");
   expect(f.capped == 0 && f.max_speed < 1.7f * 300, "with HL cap the bot never triggers the cap and stays under it");
   expect(g.max_speed < 1.6f * 300 + 25, "target speed is respected");
   expect(h.heading_err_end < 12, "90 degree turn is completed in the air");
   expect(k.heading_err_end < 20, "follows a weaving path");
   expect(m.heading_err_end < 15, "30fps bot also completes the turn");
   expect(a.hops >= 11, "bot chains a hop on every landing (~0.67s air time)");

   printf("\n%s (%d failure(s))\n", failures ? "FAILED" : "ALL PASSED", failures);
   return failures ? 1 : 0;
}
