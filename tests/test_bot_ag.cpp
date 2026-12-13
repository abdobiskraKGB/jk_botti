//
// JK_Botti - unit tests for the Adrenaline Gamer layer
//
// test_bot_ag.cpp
//
// #includes bot_ag.cpp, bot_agmove.cpp and bot_skill.cpp to reach their
// static helpers. Engine calls go to engine_mock.cpp, with a few extra
// hooks (cvar strings, physinfo, player models) installed here.
//

#include <stdlib.h>
#include <math.h>

#include "../bot_skill.cpp"
#include "../bot_ag.cpp"
#include "../bot_agmove.cpp"

#include "engine_mock.h"
#include "test_common.h"

float bot_think_spf = 0.01f;   // dll.cpp (not linked)

// ------------------------------------------------------------
// extra engine hooks
// ------------------------------------------------------------

static const char *t_gametype = "";
static const char *t_gamemode = "ffa";
static float t_match_running = 0.0f;
static float t_teamplay = 0.0f;
static qboolean t_have_ag = TRUE;
static const char *t_bj = "1";
static float t_airaccel = 10.0f;

static cvar_t t_dummy_cvar = { "dummy", "1", 0, 1, NULL };

static const char *t_teamlist = "";
static char t_gamedir[64] = "";

static void t_get_game_dir(char *out)
{
   strcpy(out, t_gamedir);
}

static const char *t_cvar_string(const char *name)
{
   if (!strcmp(name, "mp_teamlist")) return t_teamlist;
   if (!strcmp(name, "sv_ag_gametype")) return t_gametype;
   if (!strcmp(name, "sv_ag_gamemode")) return t_gamemode;
   if (!strcmp(name, "sv_ag_version")) return "6.6";
   return "";
}

static float t_cvar_float(const char *name)
{
   if (!strcmp(name, "sv_ag_match_running")) return t_match_running;
   if (!strcmp(name, "mp_teamplay")) return t_teamplay;
   if (!strcmp(name, "sv_airaccelerate")) return t_airaccel;
   if (!strcmp(name, "sv_gravity")) return 800.0f;
   if (!strcmp(name, "sv_maxspeed")) return 300.0f;
   return 0.0f;
}

static cvar_t *t_cvar_pointer(const char *name)
{
   if (!strcmp(name, "sv_ag_version"))
      return t_have_ag ? &t_dummy_cvar : NULL;
   return NULL;
}

static void t_cvar_set_string(const char *name, const char *value) { (void)name; (void)value; }

static const char *t_physkey(const edict_t *e, const char *key)
{
   (void)e;
   if (!strcmp(key, "bj")) return t_bj;
   return "";
}

// player models (team) by edict
static edict_t *t_model_edict[8];
static const char *t_model_name[8];
static int t_model_count = 0;

static void t_set_model(edict_t *e, const char *model)
{
   t_model_edict[t_model_count] = e;
   t_model_name[t_model_count] = model;
   t_model_count++;
}

static char *t_infobuffer(edict_t *e)
{
   return (char *)e;   // the "buffer" is the edict pointer itself
}

static char *t_infokey(char *infobuffer, char *key)
{
   static char empty[] = "";
   static char out[32];

   if (strcmp(key, "model") != 0)
      return empty;

   for (int i = 0; i < t_model_count; i++)
   {
      if ((char *)t_model_edict[i] == infobuffer)
      {
         safe_strcopy(out, sizeof(out), t_model_name[i]);
         return out;
      }
   }

   return empty;
}

static int t_kicks = 0;
void BotKick(bot_t &pBot)
{
   pBot.is_used = FALSE;
   t_kicks++;
}

static void setup(void)
{
   mock_reset();

   g_engfuncs.pfnCVarGetString = t_cvar_string;
   g_engfuncs.pfnCVarGetFloat = t_cvar_float;
   g_engfuncs.pfnCVarGetPointer = t_cvar_pointer;
   g_engfuncs.pfnCVarSetString = t_cvar_set_string;
   g_engfuncs.pfnGetPhysicsKeyValue = t_physkey;
   g_engfuncs.pfnGetInfoKeyBuffer = t_infobuffer;
   g_engfuncs.pfnInfoKeyValue = t_infokey;
   g_engfuncs.pfnGetGameDir = t_get_game_dir;
   t_teamlist = "";
   t_gamedir[0] = 0;
   UTIL_ClearTeamModelMapping();

   t_gametype = "";
   t_gamemode = "ffa";
   t_match_running = 0.0f;
   t_teamplay = 0.0f;
   t_have_ag = TRUE;
   t_bj = "1";
   t_model_count = 0;
   t_kicks = 0;

   jk_botti_difficulty.value = 0;
   jk_botti_ag_move.value = 1;
   jk_botti_ag_bhop.value = 1;
   jk_botti_ag_humanize.value = 1;
   jk_botti_ag_match.value = 0;
   jk_botti_ag_attackers.value = 60;

   memset(bots, 0, sizeof(bots));
   ResetSkillsToDefault();

   gpGlobals->time = 100.0f;
   gpGlobals->maxClients = 32;

   g_ag_detected = FALSE;
   g_ag_bots_blocked = FALSE;
   g_ag_match_running = FALSE;
   AG_MapInit();
}

static edict_t *make_player(const char *model, float x, float y, float z)
{
   edict_t *e = mock_alloc_edict();
   mock_set_classname(e, "player");
   e->v.flags = FL_CLIENT;
   e->v.health = 100;
   e->v.deadflag = DEAD_NO;
   e->v.takedamage = DAMAGE_AIM;
   e->v.solid = SOLID_SLIDEBOX;
   e->v.origin = Vector(x, y, z);
   e->v.view_ofs = Vector(0, 0, 28);
   if (model)
      t_set_model(e, model);
   return e;
}

static bot_t &make_bot(int index, edict_t *e, int skill_index)
{
   bot_t &b = bots[index];
   memset(&b, 0, sizeof(b));
   b.is_used = TRUE;
   b.pEdict = e;
   b.bot_skill = skill_index;
   b.f_max_speed = 300.0f;
   b.f_frame_time = 0.01f;
   b.curr_waypoint_index = -1;
   b.waypoint_goal = -1;
   BotAGMoveReset(b);
   return b;
}

static edict_t *make_ent(const char *classname, float x, float y, float z)
{
   edict_t *e = mock_alloc_edict();
   mock_set_classname(e, classname);
   e->v.origin = Vector(x, y, z);
   return e;
}

// ------------------------------------------------------------
// game type detection
// ------------------------------------------------------------

static int test_parse_modes(void)
{
   TEST("AG_ParseMode: all AG game types");

   ASSERT_INT(AG_ParseMode("ffa"), AG_MODE_FFA);
   ASSERT_INT(AG_ParseMode("tdm"), AG_MODE_TDM);
   ASSERT_INT(AG_ParseMode("arena"), AG_MODE_ARENA);
   ASSERT_INT(AG_ParseMode("lms"), AG_MODE_LMS);
   ASSERT_INT(AG_ParseMode("LTS"), AG_MODE_LTS);
   ASSERT_INT(AG_ParseMode("ctf"), AG_MODE_CTF);
   ASSERT_INT(AG_ParseMode("dom"), AG_MODE_DOM);
   ASSERT_INT(AG_ParseMode("tournament"), AG_MODE_TOURNAMENT);
   ASSERT_INT(AG_ParseMode("instagib"), AG_MODE_INSTAGIB);
   ASSERT_INT(AG_ParseMode(""), AG_MODE_OTHER);
   ASSERT_INT(AG_ParseMode("weird"), AG_MODE_OTHER);
   PASS();
   return 0;
}

static int test_update_mode_sources(void)
{
   TEST("AG_UpdateMode: gametype, then gamemode, then map");

   setup();
   t_gametype = "ctf";
   t_gamemode = "ffa";
   AG_UpdateMode();
   ASSERT_INT(g_ag_mode, AG_MODE_CTF);

   t_gametype = "";
   t_gamemode = "lts";
   AG_UpdateMode();
   ASSERT_INT(g_ag_mode, AG_MODE_LTS);

   t_gametype = "";
   t_gamemode = "custom";
   s_map_dom_count = 2;
   AG_UpdateMode();
   ASSERT_INT(g_ag_mode, AG_MODE_DOM);
   PASS();
   return 0;
}

static int test_not_ag_server(void)
{
   TEST("no sv_ag_version: AG layer stays off");

   setup();
   t_have_ag = FALSE;
   g_ag_detected = FALSE;
   AG_MapInit();
   ASSERT_INT(g_ag_detected, FALSE);
   ASSERT_INT(g_ag_mode, AG_MODE_NONE);

   edict_t *e = make_player(NULL, 0, 0, 0);
   e->v.iuser1 = 3;
   ASSERT_INT(AG_IsSpectator(e), FALSE);
   PASS();
   return 0;
}

static int test_spectator(void)
{
   TEST("AG_IsSpectator: observer, FL_SPECTATOR, noclip-invisible");

   setup();
   edict_t *e = make_player(NULL, 0, 0, 0);
   ASSERT_INT(AG_IsSpectator(e), FALSE);

   e->v.iuser1 = 1;
   ASSERT_INT(AG_IsSpectator(e), TRUE);
   e->v.iuser1 = 0;

   e->v.flags |= FL_SPECTATOR;
   ASSERT_INT(AG_IsSpectator(e), TRUE);
   e->v.flags &= ~FL_SPECTATOR;

   e->v.movetype = MOVETYPE_NOCLIP;
   e->v.solid = SOLID_NOT;
   e->v.effects = EF_NODRAW;
   ASSERT_INT(AG_IsSpectator(e), TRUE);
   PASS();
   return 0;
}

static int test_round_based(void)
{
   TEST("AG_IsRoundBased: arena/lms/lts only");

   setup();
   g_ag_mode = AG_MODE_ARENA; ASSERT_INT(AG_IsRoundBased(), TRUE);
   g_ag_mode = AG_MODE_LMS;   ASSERT_INT(AG_IsRoundBased(), TRUE);
   g_ag_mode = AG_MODE_LTS;   ASSERT_INT(AG_IsRoundBased(), TRUE);
   g_ag_mode = AG_MODE_FFA;   ASSERT_INT(AG_IsRoundBased(), FALSE);
   g_ag_mode = AG_MODE_CTF;   ASSERT_INT(AG_IsRoundBased(), FALSE);
   PASS();
   return 0;
}

// ------------------------------------------------------------
// difficulty and matches
// ------------------------------------------------------------

static int test_difficulty(void)
{
   TEST("jk_botti_difficulty forces skill of all bots");

   setup();
   make_bot(0, make_player(NULL, 0, 0, 0), 2);
   make_bot(1, make_player(NULL, 0, 0, 0), 4);

   jk_botti_difficulty.value = 0;
   AG_ApplyDifficulty();
   ASSERT_INT(bots[0].bot_skill, 2);
   ASSERT_INT(bots[1].bot_skill, 4);

   jk_botti_difficulty.value = 5;   // hardest
   AG_ApplyDifficulty();
   ASSERT_INT(bots[0].bot_skill, 0);
   ASSERT_INT(bots[1].bot_skill, 0);

   jk_botti_difficulty.value = 1;   // easiest
   AG_ApplyDifficulty();
   ASSERT_INT(bots[0].bot_skill, 4);
   ASSERT_INT(bots[0].weapon_skill, 5);
   PASS();
   return 0;
}

static int test_match_blocks_bots(void)
{
   TEST("agstart match: bots removed and not re-added");

   setup();
   make_bot(0, make_player(NULL, 0, 0, 0), 2);
   make_bot(1, make_player(NULL, 0, 0, 0), 2);

   AG_UpdateMatchState();
   ASSERT_INT(g_ag_bots_blocked, FALSE);
   ASSERT_INT(AG_AllowBotAdd(), TRUE);

   t_match_running = 1.0f;
   AG_UpdateMatchState();
   ASSERT_INT(g_ag_bots_blocked, TRUE);
   ASSERT_INT(t_kicks, 2);
   ASSERT_INT(AG_AllowBotAdd(), FALSE);

   // second update does not kick again
   AG_UpdateMatchState();
   ASSERT_INT(t_kicks, 2);

   t_match_running = 0.0f;
   AG_UpdateMatchState();
   ASSERT_INT(AG_AllowBotAdd(), TRUE);
   PASS();
   return 0;
}

static int test_match_allowed(void)
{
   TEST("jk_botti_ag_match 1: bots stay in matches");

   setup();
   make_bot(0, make_player(NULL, 0, 0, 0), 2);
   jk_botti_ag_match.value = 1;
   t_match_running = 1.0f;
   AG_UpdateMatchState();
   ASSERT_INT(g_ag_bots_blocked, FALSE);
   ASSERT_INT(t_kicks, 0);
   ASSERT_INT(bots[0].is_used, TRUE);
   PASS();
   return 0;
}

static int test_tournament_blocks(void)
{
   TEST("tournament mode counts as a match");

   setup();
   g_ag_mode = AG_MODE_TOURNAMENT;
   AG_UpdateMatchState();
   ASSERT_INT(g_ag_bots_blocked, TRUE);
   PASS();
   return 0;
}

// ------------------------------------------------------------
// CTF / DOM objectives
// ------------------------------------------------------------

static int test_team_num(void)
{
   TEST("AG_GetTeamNum: blue=1 red=2 other=0");

   setup();
   ASSERT_INT(AG_GetTeamNum(make_player("blue", 0, 0, 0)), 1);
   ASSERT_INT(AG_GetTeamNum(make_player("Red", 0, 0, 0)), 2);
   ASSERT_INT(AG_GetTeamNum(make_player("gordon", 0, 0, 0)), 0);
   PASS();
   return 0;
}

static void ctf_world(edict_t *&blue_flag, edict_t *&red_flag)
{
   blue_flag = make_ent("item_flag_team1", -1000, 0, 0);
   red_flag = make_ent("item_flag_team2", 1000, 0, 0);
   AG_OnEntitySpawn(blue_flag);
   AG_OnEntitySpawn(red_flag);
   g_ag_mode = AG_MODE_CTF;
   AG_ScanObjectives();
}

static int test_ctf_attacker(void)
{
   TEST("CTF: attacker goes for the enemy flag");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);

   bot_t &b = make_bot(0, make_player("blue", -900, 0, 0), 1);
   jk_botti_ag_attackers.value = 100;

   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(b, goal, ent, urgent), TRUE);
   ASSERT_PTR_EQ(ent, rf);
   ASSERT_TRUE(goal.x > 999.0f);
   PASS();
   return 0;
}

static int test_ctf_carrier_goes_home(void)
{
   TEST("CTF: carrier runs to own flag, urgent");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);

   edict_t *pe = make_player("blue", 800, 0, 0);
   bot_t &b = make_bot(0, pe, 1);

   rf->v.effects |= EF_NODRAW;             // base flag stolen
   edict_t *carried = make_ent("carried_flag_team2", 800, 0, 0);
   carried->v.aiment = pe;
   AG_ScanObjectives();

   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(b, goal, ent, urgent), TRUE);
   ASSERT_INT(urgent, TRUE);
   ASSERT_PTR_EQ(ent, bf);
   ASSERT_TRUE(goal.x < -999.0f);
   PASS();
   return 0;
}

static int test_ctf_return_dropped(void)
{
   TEST("CTF: our dropped flag gets returned");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);

   bf->v.effects |= EF_NODRAW;                        // stolen from base
   edict_t *dropped = make_ent("item_flag_team1", 0, 300, 0); // lying in the middle
   AG_ScanObjectives();

   bot_t &b = make_bot(0, make_player("blue", 100, 300, 0), 1);

   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(b, goal, ent, urgent), TRUE);
   ASSERT_PTR_EQ(ent, dropped);
   ASSERT_INT(urgent, TRUE);
   PASS();
   return 0;
}

static int test_ctf_defender(void)
{
   TEST("CTF: defender returns to base, free when near it");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);
   jk_botti_ag_attackers.value = 0;

   bot_t &far_bot = make_bot(0, make_player("blue", 500, 0, 0), 1);
   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(far_bot, goal, ent, urgent), TRUE);
   ASSERT_TRUE(goal.x < -999.0f);
   ASSERT_INT(urgent, FALSE);

   bot_t &near_bot = make_bot(1, make_player("blue", -900, 50, 0), 1);
   ASSERT_INT(AG_GetObjective(near_bot, goal, ent, urgent), FALSE);
   PASS();
   return 0;
}

static int test_ctf_roles_split(void)
{
   TEST("CTF: 60% attackers on a 5 bot team -> 3 attack, 2 defend");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);

   int attack = 0;
   for (int i = 0; i < 5; i++)
      make_bot(i, make_player("red", 900, i * 10.0f, 0), 1);
   for (int i = 0; i < 5; i++)
      if (AG_BotRole(bots[i], 2) == AG_ROLE_ATTACK)
         attack++;

   ASSERT_INT(attack, 3);
   PASS();
   return 0;
}

static int test_dom_nearest_unowned(void)
{
   TEST("DOM: go for the nearest point not owned by us");

   setup();
   edict_t *p1 = make_ent("item_dom_controlpoint", 100, 0, 0);
   edict_t *p2 = make_ent("item_dom_controlpoint", 400, 0, 0);
   edict_t *p3 = make_ent("item_dom_controlpoint", 2000, 0, 0);
   p1->v.skin = 1;   // ours
   p2->v.skin = 3;   // neutral
   p3->v.skin = 2;   // theirs
   g_ag_mode = AG_MODE_DOM;
   AG_ScanObjectives();
   ASSERT_INT(s_num_dom_points, 3);

   jk_botti_ag_attackers.value = 100;
   bot_t &b = make_bot(0, make_player("blue", 0, 0, 0), 1);

   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(b, goal, ent, urgent), TRUE);
   ASSERT_PTR_EQ(ent, p2);
   PASS();
   return 0;
}

static int test_objective_classnames(void)
{
   TEST("AG_IsObjectiveClassname");

   ASSERT_INT(AG_IsObjectiveClassname("item_flag_team1"), TRUE);
   ASSERT_INT(AG_IsObjectiveClassname("ctf_redflag"), TRUE);
   ASSERT_INT(AG_IsObjectiveClassname("item_dom_controlpoint"), TRUE);
   ASSERT_INT(AG_IsObjectiveClassname("weapon_crossbow"), FALSE);
   PASS();
   return 0;
}

// ------------------------------------------------------------
// movement layer
// ------------------------------------------------------------

static float t_wall_x = 1e9f;   // a wall plane at x = t_wall_x (normal -x)

static void t_trace_wall(const float *v1, const float *v2, int nomon, int hull, edict_t *skip, TraceResult *tr)
{
   (void)nomon; (void)hull; (void)skip;
   tr->flFraction = 1.0f;
   tr->vecEndPos[0] = v2[0]; tr->vecEndPos[1] = v2[1]; tr->vecEndPos[2] = v2[2];

   // floor at z = -36 (hull origin stands at z = 0)
   if (v2[2] < -36.0f && v1[2] >= -36.0f)
   {
      float f = (v1[2] - (-36.0f)) / (v1[2] - v2[2]);
      tr->flFraction = f;
      tr->vecPlaneNormal[2] = 1.0f;
      for (int i = 0; i < 3; i++) tr->vecEndPos[i] = v1[i] + (v2[i] - v1[i]) * f;
      return;
   }

   // wall
   if (v2[0] > t_wall_x - 16.0f && v1[0] <= t_wall_x - 16.0f)
   {
      float f = ((t_wall_x - 16.0f) - v1[0]) / (v2[0] - v1[0]);
      tr->flFraction = f;
      tr->vecPlaneNormal[0] = -1.0f;
      for (int i = 0; i < 3; i++) tr->vecEndPos[i] = v1[i] + (v2[i] - v1[i]) * f;
   }
}

static bot_t &move_bot(void)
{
   edict_t *e = make_player(NULL, 0, 0, 0);
   e->v.flags |= FL_ONGROUND;
   bot_t &b = make_bot(0, e, 0);
   b.b_on_ground = TRUE;
   b.f_move_speed = 300.0f;
   return b;
}

static int test_move_world_space(void)
{
   TEST("move: aim flick does not drag the bot sideways");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   // decided with yaw 0 (walk +x), then the aim turned 90 degrees left
   b.pEdict->v.v_angle = Vector(0, 90, 0);

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);

   // world +x seen from yaw 90: forward = 0, right = +x -> sidemove +300
   ASSERT_TRUE(fabsf(fm) < 1.0f);
   ASSERT_TRUE(sm > 299.0f);
   PASS();
   return 0;
}

static int test_move_steer_around_wall(void)
{
   TEST("move: wall ahead -> bot steers instead of grinding");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(250, 0, 0);
   b.pEdict->v.v_angle = Vector(0, 0, 0);

   // a wall straight ahead, too tall to hop over (our trace ignores height)
   t_wall_x = 60.0f;

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;

   for (int i = 0; i < 20; i++)
   {
      fm = 300.0f; sm = 0.0f; buttons = 0;
      gpGlobals->time += 0.01f;
      BotAGMovement(b, 0.0f, fm, sm, buttons);
   }

   // heading turned away from the wall: clear sideways component
   ASSERT_TRUE(fabsf(sm) > 100.0f);
   ASSERT_TRUE(fabsf(b.agm_avoid_offset) > 20.0f);
   PASS();
   return 0;
}

static int test_move_target_before_wall(void)
{
   TEST("move: target in front of a wall -> no steering away");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(250, 0, 0);
   t_wall_x = 60.0f;                       // wall right behind ...
   b.curr_waypoint_index = 0;              // ... the waypoint we walk to
   b.waypoint_origin = Vector(30, 0, 0);

   for (int i = 0; i < 20; i++)
   {
      float fm = 300.0f, sm = 0.0f;
      unsigned short buttons = 0;
      gpGlobals->time += 0.01f;
      BotAGMovement(b, 0.0f, fm, sm, buttons);
   }

   ASSERT_TRUE(fabsf(b.agm_avoid_offset) < 1.0f);
   PASS();
   return 0;
}

static int test_move_open_field_unchanged(void)
{
   TEST("move: open field, no wall -> direction unchanged");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pEdict->v.v_angle = Vector(0, 30, 0);

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 30.0f, fm, sm, buttons);

   ASSERT_TRUE(fabsf(fm - 300.0f) < 1.0f);
   ASSERT_TRUE(fabsf(sm) < 1.0f);
   ASSERT_INT(buttons & IN_JUMP, 0);
   PASS();
   return 0;
}

static int test_bhop_chain(void)
{
   TEST("bhop: running on open ground -> jump, then air-strafe");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 2;   // always when the path allows

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(300, 0, 0);
   b.pEdict->v.v_angle = Vector(0, 0, 0);

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);

   ASSERT_INT(b.agm_hopping, TRUE);
   ASSERT_TRUE((buttons & IN_JUMP) != 0);

   // next frame: in the air
   b.b_on_ground = FALSE;
   b.pEdict->v.flags &= ~FL_ONGROUND;
   b.pEdict->v.velocity = Vector(320, 0, 200);
   gpGlobals->time += 0.01f;
   fm = 300.0f; sm = 0.0f; buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);

   ASSERT_INT(buttons & IN_JUMP, 0);        // released in the air
   ASSERT_TRUE(fabsf(sm) > fabsf(fm));      // mostly sideways = air strafe
   PASS();
   return 0;
}

static int test_bhop_not_into_wall(void)
{
   TEST("bhop: no chain when a wall blocks the landing");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 150.0f;
   jk_botti_ag_bhop.value = 2;

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(300, 0, 0);

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);

   ASSERT_INT(b.agm_hopping, FALSE);
   PASS();
   return 0;
}

static int test_bhop_disabled(void)
{
   TEST("bhop: jk_botti_ag_bhop 0 -> never");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(300, 0, 0);

   float fm = 300.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);
   ASSERT_INT(b.agm_hopping, FALSE);
   ASSERT_INT(buttons & IN_JUMP, 0);
   PASS();
   return 0;
}

static int test_bhop_worst_skill_never(void)
{
   TEST("bhop: worst skill (frequency 0) never starts a chain");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 1;

   bot_t &b = move_bot();
   b.bot_skill = 4;
   b.pEdict->v.velocity = Vector(300, 0, 0);

   for (int i = 0; i < 50; i++)
   {
      float fm = 300.0f, sm = 0.0f;
      unsigned short buttons = 0;
      gpGlobals->time += 0.6f;
      BotAGMovement(b, 0.0f, fm, sm, buttons);
      ASSERT_INT(b.agm_hopping, FALSE);
   }
   PASS();
   return 0;
}

static int test_bhop_not_in_combat(void)
{
   TEST("bhop: no chain with an enemy, after being shot, or while hunting");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 2;

   bot_t &b = move_bot();
   b.pEdict->v.velocity = Vector(300, 0, 0);
   unsigned short buttons = 0;
   float fm, sm;

   // enemy in sight
   b.pBotEnemy = make_player(NULL, 500, 0, 0);
   fm = 300.0f; sm = 0.0f;
   BotAGMovement(b, 0.0f, fm, sm, buttons);
   ASSERT_INT(b.agm_hopping, FALSE);

   // just got shot
   b.pBotEnemy = NULL;
   b.f_last_time_attacked = gpGlobals->time - 0.5f;
   gpGlobals->time += 0.6f;
   fm = 300.0f; sm = 0.0f;
   BotAGMovement(b, 0.0f, fm, sm, buttons);
   ASSERT_INT(b.agm_hopping, FALSE);

   // hunting a lost enemy
   b.f_last_time_attacked = 0.0f;
   b.f_hunt_time = gpGlobals->time + 3.0f;
   gpGlobals->time += 0.6f;
   fm = 300.0f; sm = 0.0f;
   BotAGMovement(b, 0.0f, fm, sm, buttons);
   ASSERT_INT(b.agm_hopping, FALSE);

   // free travel again: hops
   b.f_hunt_time = 0.0f;
   gpGlobals->time += 0.6f;
   fm = 300.0f; sm = 0.0f;
   BotAGMovement(b, 0.0f, fm, sm, buttons);
   ASSERT_INT(b.agm_hopping, TRUE);
   PASS();
   return 0;
}

static int test_combat_wall_bounce(void)
{
   TEST("combat: dodging into a wall reverses the dodge");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pBotEnemy = make_player(NULL, 0, 600, 0);   // enemy to the left (+y)
   b.pEdict->v.v_angle = Vector(0, 90, 0);        // looking at him
   b.f_strafe_direction = 1.0f;                   // dodging right = +x
   t_wall_x = 50.0f;                              // wall on the right

   // intent: pure strafe right relative to yaw 90 -> world +x
   float fm = 0.0f, sm = 300.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 90.0f, fm, sm, buttons);

   ASSERT_TRUE(b.f_strafe_direction < 0.0f);      // dodge reversed
   ASSERT_TRUE(sm < -200.0f);                     // and moving away from the wall now
   ASSERT_TRUE(fabsf(b.agm_avoid_offset) < 1.0f); // no sliding along it
   PASS();
   return 0;
}

static int test_hunt_last_seen(void)
{
   TEST("hunt: lost enemy -> remember spot ahead of him, by skill");

   setup();
   bot_t &b = make_bot(0, make_player(NULL, 0, 0, 0), 0);
   AG_StartHunt(b, Vector(1000, 0, 0), Vector(200, 0, 0));
   ASSERT_TRUE(AG_IsHunting(b));
   ASSERT_TRUE(fabsf(b.v_hunt_origin.x - 1060.0f) < 1.0f);
   ASSERT_TRUE(b.f_hunt_time - gpGlobals->time > 3.9f);

   jk_botti_ag_humanize.value = 0;
   bot_t &c = make_bot(1, make_player(NULL, 0, 0, 0), 4);
   AG_StartHunt(c, Vector(1000, 0, 0), Vector(0, 0, 0));
   ASSERT_INT(AG_IsHunting(c), FALSE);           // humanize off: classic behaviour
   PASS();
   return 0;
}

static int test_team_from_teamlist(void)
{
   TEST("team number from mp_teamlist when not blue/red");

   setup();
   t_teamlist = "HUMANS;ZOMBIES";
   ASSERT_INT(AG_GetTeamNum(make_player("humans", 0, 0, 0)), 1);
   ASSERT_INT(AG_GetTeamNum(make_player("ZOMBIES", 0, 0, 0)), 2);
   ASSERT_INT(AG_GetTeamNum(make_player("other", 0, 0, 0)), 0);
   PASS();
   return 0;
}

static int test_amxx_team_models(void)
{
   TEST("hl_models.ini pools: all zombie models are one team");

   setup();
   system("mkdir -p jkt_game/addons/amxmodx/configs");
   FILE *fp = fopen("jkt_game/addons/amxmodx/configs/hl_models.ini", "w");
   ASSERT_TRUE(fp != NULL);
   fprintf(fp, "; comment\nprecache_only\n\n[HUMANS]\nsas\ngsg9\n\n[ZOMBIES]\nzm_cso_host\r\ninfected_woman\n");
   fclose(fp);
   strcpy(t_gamedir, "jkt_game");

   ASSERT_INT(UTIL_LoadAmxxTeamModels(), 4);

   char a[32], b[32], c[32];
   UTIL_GetTeam(make_player("zm_cso_host", 0, 0, 0), a, sizeof(a));
   UTIL_GetTeam(make_player("infected_woman", 0, 0, 0), b, sizeof(b));
   UTIL_GetTeam(make_player("gsg9", 0, 0, 0), c, sizeof(c));
   ASSERT_STR(a, "ZOMBIES");
   ASSERT_STR(b, "ZOMBIES");
   ASSERT_STR(c, "HUMANS");

   UTIL_GetTeam(make_player("precache_only", 0, 0, 0), a, sizeof(a));
   ASSERT_STR(a, "precache_only");   // not in a pool: model name as before
   system("rm -rf jkt_game");
   PASS();
   return 0;
}

static int test_ctf_inferred_carrier(void)
{
   TEST("CTF: carrier found even without a carried_flag entity");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);          // both flags at home (scan done)

   edict_t *pe = make_player("blue", 990, 10, 0);   // blue bot at red base
   bot_t &b = make_bot(0, pe, 1);

   rf->v.effects |= EF_NODRAW; // red flag taken, no carried entity exists
   AG_ScanObjectives();

   ASSERT_PTR_EQ(s_flag[2].carrier, pe);

   Vector goal; edict_t *ent; qboolean urgent;
   ASSERT_INT(AG_GetObjective(b, goal, ent, urgent), TRUE);
   ASSERT_INT(urgent, TRUE);
   ASSERT_PTR_EQ(ent, bf);      // run home to capture

   // he dies: no carrier any more
   pe->v.health = 0;
   pe->v.deadflag = DEAD_DEAD;
   AG_ScanObjectives();
   ASSERT_TRUE(s_flag[2].carrier == NULL);
   PASS();
   return 0;
}

static int test_ctf_flag_entity_on_carrier(void)
{
   TEST("CTF: flag entity following the carrier (aiment) = carrier");

   setup();
   edict_t *bf, *rf;
   ctf_world(bf, rf);

   edict_t *pe = make_player("red", -500, 0, 0);
   rf->v.effects = 0;
   bf->v.aiment = pe;           // blue flag follows a red player
   AG_ScanObjectives();

   ASSERT_PTR_EQ(s_flag[1].carrier, pe);
   PASS();
   return 0;
}

static int test_override_direction(void)
{
   TEST("move: objective override sets world direction for one frame");

   setup();
   mock_trace_hull_fn = t_trace_wall;
   mock_trace_line_fn = t_trace_wall;
   t_wall_x = 1e9f;
   jk_botti_ag_bhop.value = 0;

   bot_t &b = move_bot();
   b.pEdict->v.v_angle = Vector(0, 0, 0);   // aiming at +x
   b.agm_override = TRUE;
   b.agm_override_dx = 0.0f;                 // but run to +y
   b.agm_override_dy = 1.0f;

   float fm = 0.0f, sm = 0.0f;
   unsigned short buttons = 0;
   BotAGMovement(b, 0.0f, fm, sm, buttons);

   // +y from yaw 0 is to the left: sidemove negative
   ASSERT_TRUE(sm < -299.0f);
   ASSERT_INT(b.agm_override, FALSE);
   PASS();
   return 0;
}

int main(void)
{
   int failures = 0;

   printf("bot_ag / bot_agmove tests:\n");

   failures += test_parse_modes();
   failures += test_update_mode_sources();
   failures += test_not_ag_server();
   failures += test_spectator();
   failures += test_round_based();
   failures += test_difficulty();
   failures += test_match_blocks_bots();
   failures += test_match_allowed();
   failures += test_tournament_blocks();
   failures += test_team_num();
   failures += test_ctf_attacker();
   failures += test_ctf_carrier_goes_home();
   failures += test_ctf_return_dropped();
   failures += test_ctf_defender();
   failures += test_ctf_roles_split();
   failures += test_dom_nearest_unowned();
   failures += test_objective_classnames();
   failures += test_move_world_space();
   failures += test_move_steer_around_wall();
   failures += test_move_target_before_wall();
   failures += test_move_open_field_unchanged();
   failures += test_bhop_chain();
   failures += test_bhop_not_into_wall();
   failures += test_bhop_disabled();
   failures += test_bhop_worst_skill_never();
   failures += test_bhop_not_in_combat();
   failures += test_combat_wall_bounce();
   failures += test_hunt_last_seen();
   failures += test_team_from_teamlist();
   failures += test_amxx_team_models();
   failures += test_ctf_inferred_carrier();
   failures += test_ctf_flag_entity_on_carrier();
   failures += test_override_direction();

   printf("\n%d/%d tests passed\n", tests_passed, tests_run);

   return failures ? 1 : 0;
}
