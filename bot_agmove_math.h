//
// JK_Botti - be more human!
//
// bot_agmove_math.h
//
// Pure math for Adrenaline Gamer (HL1 pmove) style air-strafing and
// bunny-hopping. No engine dependencies, so the same code is used by the
// plugin and by the offline pmove simulator in tests/.
//
// Background (HL1 pm_shared.c, unchanged in AG 6.6):
//
//   PM_AirAccelerate(wishdir, wishspeed, accel):
//      wishspd      = min(wishspeed, 30)
//      currentspeed = dot(velocity, wishdir)
//      addspeed     = wishspd - currentspeed;          if (addspeed <= 0) return
//      accelspeed   = min(accel * wishspeed * frametime, addspeed)
//      velocity    += accelspeed * wishdir
//
//   With A = airaccel * wishspeed * frametime and c = cos(angle(vel, wishdir)):
//      * if c > 30/|v|          -> no change at all
//      * if A >= 30 - |v|*c     -> |v'|^2 = |v|^2 + 900 - |v|^2*c^2
//      * else                   -> |v'|^2 = |v|^2 + 2*A*|v|*c + A^2
//   The maximum is at c* = max(0, (30 - A) / |v|).  At 100 fps with
//   sv_airaccelerate 10 and maxspeed 300, A = 30, so c* = 0 (wishdir is
//   perpendicular to velocity) and every frame adds 900 to |v|^2.
//
//   PM_Jump is executed before friction, and it sets onground = -1, so a jump
//   pressed on the first ground frame loses no speed to friction.  Jump only
//   triggers if IN_JUMP was released on the previous frame.
//
//   PM_PreventMegaBunnyJumping (applied unless physinfo "bj" == 1, which AG
//   sets from sv_ag_oldphysics) scales speed to 0.65 * 1.7 * maxspeed when a
//   jump happens above 1.7 * maxspeed.
//

#ifndef BOT_AGMOVE_MATH_H
#define BOT_AGMOVE_MATH_H

#include <math.h>

#define AGM_AIR_WISHSPEED_CAP          30.0f
#define AGM_BUNNYJUMP_MAX_SPEED_FACTOR 1.7f
#define AGM_PI                         3.14159265358979323846f
#define AGM_DEG2RAD(x)                 ((x) * (AGM_PI / 180.0f))
#define AGM_RAD2DEG(x)                 ((x) * (180.0f / AGM_PI))

// Cosine of the angle between horizontal velocity and wishdir that gives the
// largest speed gain this frame.
static inline float AGM_OptimalStrafeCos(float speed, float airaccel, float wishspeed, float frametime)
{
   if (speed <= AGM_AIR_WISHSPEED_CAP)
      return 1.0f;

   float A = airaccel * wishspeed * frametime;
   float c = (AGM_AIR_WISHSPEED_CAP - A) / speed;

   if (c < 0.0f)
      c = 0.0f;
   if (c > 1.0f)
      c = 1.0f;

   return c;
}

// Cosine above which air acceleration does nothing (addspeed <= 0).
static inline float AGM_ZeroGainCos(float speed)
{
   if (speed <= AGM_AIR_WISHSPEED_CAP)
      return 1.0f;

   return AGM_AIR_WISHSPEED_CAP / speed;
}

// Signed angle (radians) to rotate vector a onto vector b. Positive = counter
// clockwise (to the left when looking down from above, HL yaw convention).
static inline float AGM_SignedAngle2D(float ax, float ay, float bx, float by)
{
   float cross = ax * by - ay * bx;
   float dot = ax * bx + ay * by;

   return atan2f(cross, dot);
}

static inline void AGM_Rotate2D(float x, float y, float rad, float *ox, float *oy)
{
   float c = cosf(rad);
   float s = sinf(rad);

   *ox = x * c - y * s;
   *oy = x * s + y * c;
}

typedef struct
{
   float vel_x, vel_y;      // current horizontal velocity
   float dir_x, dir_y;      // wanted travel direction (unit vector)
   float maxspeed;          // player maxspeed (wishspeed is clamped to this)
   float airaccel;          // sv_airaccelerate
   float frametime;         // seconds simulated by this usercmd
   float efficiency;        // 0..1, 1 = always the optimal strafe angle
   float angle_noise;       // radians, small human error added to the angle
   float target_speed;      // do not gain speed above this (0 = no limit)
   int   side_hint;         // +1 = strafe left, -1 = strafe right when on course
   float deadband;          // radians; inside this, follow side_hint
} agm_air_in_t;

typedef struct
{
   float wish_x, wish_y;    // unit wish direction in world space
   int   side;              // side used (+1 left, -1 right, 0 straight)
   float course_error;      // radians, signed angle from velocity to dir
   int   reversing;         // need to turn more than ~100 degrees
} agm_air_out_t;

// Pick the world-space wish direction for one airborne frame (also used on
// the take-off frame, which pmove runs as an air move).
//
// The angle is never larger than the optimum: a human who is a bit off tends
// to lose gain, and turning past the optimum at high fps costs speed, so
// skill errors are biased towards the "too straight" side.
static inline void AGM_ComputeAirWishDir(const agm_air_in_t *in, agm_air_out_t *out)
{
   float speed = sqrtf(in->vel_x * in->vel_x + in->vel_y * in->vel_y);

   out->side = 0;
   out->reversing = 0;
   out->course_error = 0.0f;

   // almost standing in the air: just push towards where we want to go
   if (speed < AGM_AIR_WISHSPEED_CAP)
   {
      out->wish_x = in->dir_x;
      out->wish_y = in->dir_y;
      return;
   }

   float vx = in->vel_x / speed;
   float vy = in->vel_y / speed;

   float err = AGM_SignedAngle2D(vx, vy, in->dir_x, in->dir_y);
   out->course_error = err;

   // need to go (nearly) the other way: air strafing would take too long,
   // push straight at the target and let the caller stop the chain
   if (fabsf(err) > AGM_DEG2RAD(100.0f))
   {
      out->reversing = 1;
      out->wish_x = in->dir_x;
      out->wish_y = in->dir_y;
      return;
   }

   int side;
   if (fabsf(err) > in->deadband)
      side = (err > 0.0f) ? 1 : -1;
   else
      side = (in->side_hint >= 0) ? 1 : -1;

   float c_opt = AGM_OptimalStrafeCos(speed, in->airaccel, in->maxspeed, in->frametime);
   float c_zero = AGM_ZeroGainCos(speed);

   float theta_opt = acosf(c_opt);
   float theta_zero = acosf(c_zero);   // smaller than theta_opt

   float eff = in->efficiency;
   if (eff < 0.0f) eff = 0.0f;
   if (eff > 1.0f) eff = 1.0f;

   // skill: move from the optimum towards the zero-gain angle
   float theta = theta_opt - (1.0f - eff) * 0.8f * (theta_opt - theta_zero);

   // human noise, biased to the safe (straighter) side
   theta -= fabsf(in->angle_noise);

   // holding speed: stop gaining, only keep enough angle to steer
   if (in->target_speed > 0.0f && speed >= in->target_speed)
   {
      if (fabsf(err) > in->deadband)
         theta = theta_zero + 0.35f * (theta_opt - theta_zero); // still turns, little gain
      else
         theta = theta_zero - AGM_DEG2RAD(1.0f);               // no accel at all
   }

   if (theta < 0.0f)
      theta = 0.0f;

   AGM_Rotate2D(vx, vy, side * theta, &out->wish_x, &out->wish_y);
   out->side = side;
}

// Jump-button state machine for a bunny-hop chain.
typedef struct
{
   int prev_jump_held;   // IN_JUMP was sent on the previous usercmd
   int was_on_ground;    // on ground on the previous usercmd
   int late_frames;      // human error: frames to wait after landing
   int side_hint;        // strafe side used when on course, flips each hop
   int hops;             // hops done in this chain
} agm_hop_state_t;

static inline void AGM_HopReset(agm_hop_state_t *st)
{
   st->prev_jump_held = 0;
   st->was_on_ground = 1;
   st->late_frames = 0;
   st->side_hint = 1;
   st->hops = 0;
}

// Returns 1 when IN_JUMP must be sent with this usercmd.
//   late_roll : frames of delay to apply if this frame is a landing (0 = perfect)
//   cap_speed : speed above which a jump is penalised (0 = no cap)
static inline int AGM_HopJumpButton(agm_hop_state_t *st, int on_ground, int want_hop,
                                    float speed, float cap_speed, int late_roll)
{
   int press = 0;

   if (on_ground && !st->was_on_ground)
      st->late_frames = late_roll;     // just landed

   if (want_hop && on_ground)
   {
      if (st->late_frames > 0)
         st->late_frames--;
      else if (cap_speed > 0.0f && speed > cap_speed)
         press = 0;                    // let friction bleed speed first
      else if (st->prev_jump_held)
         press = 0;                    // must release before pmove accepts a new jump
      else
         press = 1;
   }

   if (press)
   {
      st->side_hint = -st->side_hint;
      st->hops++;
   }

   st->prev_jump_held = press;
   st->was_on_ground = on_ground;

   return press;
}

// Ground speed above which a jump would trigger the HL bunny-hop cap.
static inline float AGM_BhopCapSpeed(float maxspeed)
{
   return AGM_BUNNYJUMP_MAX_SPEED_FACTOR * maxspeed;
}

// Time in the air for a standard jump on flat ground.
static inline float AGM_JumpAirTime(float gravity)
{
   if (gravity <= 1.0f)
      gravity = 800.0f;

   float vz = sqrtf(2.0f * 800.0f * 45.0f);   // PM_Jump uses a fixed 800 here

   return 2.0f * vz / gravity;
}

#endif // BOT_AGMOVE_MATH_H
